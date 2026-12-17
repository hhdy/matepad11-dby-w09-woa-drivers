#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "win_iris_ioctl.h"

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   bytePos;
    int      bitPos; /* 0..7 MSB first */
} BitWriter;

static void bw_put_bit(BitWriter *bw, int b)
{
    if (bw->bytePos >= bw->cap) return;
    if (bw->bitPos == 0) bw->buf[bw->bytePos] = 0;
    if (b) bw->buf[bw->bytePos] |= (uint8_t)(1u << (7 - bw->bitPos));
    bw->bitPos++;
    if (bw->bitPos == 8) {
        bw->bitPos = 0;
        bw->bytePos++;
    }
}

static void bw_put_bits(BitWriter *bw, uint32_t val, int n)
{
    for (int i = n - 1; i >= 0; i--) {
        bw_put_bit(bw, (int)((val >> i) & 1u));
    }
}

static void bw_put_ue(BitWriter *bw, uint32_t v)
{
    uint32_t code = v + 1u;
    int bits = 0;
    for (uint32_t t = code; t > 0; t >>= 1) bits++;
    for (int i = 0; i < bits - 1; i++) bw_put_bit(bw, 0);
    bw_put_bits(bw, code, bits);
}

static void bw_align_zero(BitWriter *bw)
{
    while (bw->bitPos != 0) bw_put_bit(bw, 0);
}

/* Build a 100% spec-compliant 128x128 H.264 Baseline Annex-B SPS + PPS + IDR (I_PCM) */
static size_t build_test_h264_128x128(uint8_t *out, size_t cap, uint8_t yVal, uint8_t uVal, uint8_t vVal)
{
    static const uint8_t sps_pps[] = {
        /* SPS: Baseline 66, Level 3.0, POC type 2, 128x128 (8x8 MBs) */
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xE0, 0x1E, 0xDA, 0x08, 0x11, 0x90,
        /* PPS: CAVLC, single slice, QP 26 */
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x38, 0x80,
        /* IDR slice NAL start code + header byte */
        0x00, 0x00, 0x00, 0x01, 0x65
    };
    if (cap < sizeof(sps_pps) + 32768) return 0;
    memcpy(out, sps_pps, sizeof(sps_pps));

    BitWriter bw = { out + sizeof(sps_pps), cap - sizeof(sps_pps), 0, 0 };
    /* Slice header */
    bw_put_ue(&bw, 0);        /* first_mb_in_slice = 0 */
    bw_put_ue(&bw, 7);        /* slice_type = 7 (I) */
    bw_put_ue(&bw, 0);        /* pic_parameter_set_id = 0 */
    bw_put_bits(&bw, 0, 4);   /* frame_num = 0 (4 bits) */
    bw_put_ue(&bw, 0);        /* idr_pic_id = 0 */
    bw_put_bit(&bw, 0);       /* no_output_of_prior_pics_flag = 0 */
    bw_put_bit(&bw, 0);       /* long_term_reference_flag = 0 */
    bw_put_ue(&bw, 0);        /* slice_qp_delta = se(0) -> 0 */

    /* 8x8 = 64 I_PCM macroblocks */
    for (int mb = 0; mb < 64; mb++) {
        bw_put_ue(&bw, 25);   /* I_PCM */
        bw_align_zero(&bw);
        if (bw.bytePos + 384 > bw.cap) return 0;
        memset(bw.buf + bw.bytePos, yVal, 256); bw.bytePos += 256;
        memset(bw.buf + bw.bytePos, uVal, 64);  bw.bytePos += 64;
        memset(bw.buf + bw.bytePos, vVal, 64);  bw.bytePos += 64;
    }

    /* RBSP trailing stop bit */
    bw_put_bit(&bw, 1);
    bw_align_zero(&bw);
    return sizeof(sps_pps) + bw.bytePos;
}

int main(int argc, char **argv)
{
    HANDLE h = CreateFileA("\\\\.\\QcomIris", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        printf("CreateFile(\\\\.\\QcomIris) failed: %lu\n", GetLastError());
        return 1;
    }

    WIN_IRIS_INFO info;
    DWORD br = 0;
    memset(&info, 0, sizeof(info));
    if (!DeviceIoControl(h, IOCTL_IRIS_GET_INFO, NULL, 0, &info, sizeof(info), &br, NULL)) {
        printf("GET_INFO failed: %lu\n", GetLastError());
        CloseHandle(h);
        return 2;
    }
    printf("GET_INFO: core_state=%u codec_mask=0x%X smmu_bank=%u irq=%u fw=\"%s\"\n",
           info.core_state, info.codec_mask, info.smmu_bank, info.irq_count, info.fw_version);

    uint8_t *bs = (uint8_t *)malloc(2 * 1024 * 1024);
    size_t bsLen = 0;
    uint32_t width = 128, height = 128;

    if (argc >= 2) {
        FILE *f = fopen(argv[1], "rb");
        if (!f) {
            printf("Cannot open %s\n", argv[1]);
            free(bs);
            CloseHandle(h);
            return 3;
        }
        bsLen = fread(bs, 1, 2 * 1024 * 1024, f);
        fclose(f);
        if (argc >= 4) {
            width = (uint32_t)atoi(argv[2]);
            height = (uint32_t)atoi(argv[3]);
        }
        printf("Loaded %zu bytes from %s (%ux%u)\n", bsLen, argv[1], width, height);
    } else {
        bsLen = build_test_h264_128x128(bs, 2 * 1024 * 1024, 0x80, 0x60, 0xA0);
        printf("Built synthetic 128x128 H.264 I_PCM Annex-B frame (%zu bytes, expect Y=0x80 U=0x60 V=0xA0)\n", bsLen);
    }

    WIN_IRIS_OPEN_REQ oreq = { WIN_IRIS_CODEC_H264, width, height, WIN_IRIS_OPEN_FLAG_DECODE_ORDER };
    WIN_IRIS_OPEN_RESP oresp;
    memset(&oresp, 0, sizeof(oresp));
    if (!DeviceIoControl(h, IOCTL_IRIS_OPEN_SESSION, &oreq, sizeof(oreq), &oresp, sizeof(oresp), &br, NULL)) {
        printf("OPEN_SESSION failed: %lu\n", GetLastError());
        free(bs);
        CloseHandle(h);
        return 4;
    }
    printf("OPEN_SESSION OK: status=%d handle=0x%08X out=%ux%u size=%u\n",
           oresp.status, oresp.session_handle, oresp.output_width, oresp.output_height, oresp.output_size);

    size_t inBufSz = sizeof(WIN_IRIS_DECODE_REQ) + bsLen;
    size_t outBufSz = sizeof(WIN_IRIS_DECODE_RESP) + (oresp.output_size > 0 ? oresp.output_size : 4 * 1024 * 1024);
    uint8_t *inBuf = (uint8_t *)calloc(1, inBufSz);
    uint8_t *outBuf = (uint8_t *)calloc(1, outBufSz);

    WIN_IRIS_DECODE_REQ *dreq = (WIN_IRIS_DECODE_REQ *)inBuf;
    dreq->session_handle = oresp.session_handle;
    dreq->flags = IRIS_DECODE_FLAG_DRAIN;
    dreq->timestamp_us = 1000;
    dreq->in_bytes = (uint32_t)bsLen;
    memcpy(inBuf + sizeof(WIN_IRIS_DECODE_REQ), bs, bsLen);

    int gotFrame = 0;
    for (int attempt = 0; attempt < 5; attempt++) {
        DWORD reqLen = (attempt == 0) ? (DWORD)inBufSz : (DWORD)sizeof(WIN_IRIS_DECODE_REQ);
        if (attempt > 0) {
            dreq->in_bytes = 0;
            dreq->flags = IRIS_DECODE_FLAG_NONBLOCK;
        }
        br = 0;
        if (!DeviceIoControl(h, IOCTL_IRIS_DECODE_FRAME, inBuf, reqLen, outBuf, (DWORD)outBufSz, &br, NULL)) {
            printf("DECODE_FRAME[%d] ioctl failed: %lu\n", attempt, GetLastError());
            break;
        }
        WIN_IRIS_DECODE_RESP *dresp = (WIN_IRIS_DECODE_RESP *)outBuf;
        printf("DECODE_FRAME[%d]: status=%d out=%ux%u crop=%ux%u out_bytes=%u pts=%llu frames=%u irq=%u\n",
               attempt, dresp->status, dresp->out_width, dresp->out_height,
               dresp->crop_width, dresp->crop_height, dresp->out_bytes,
               (unsigned long long)dresp->timestamp_us, dresp->frames_decoded, dresp->irq_count);
        if (dresp->status == IRIS_DECODE_STATUS_OK && dresp->out_bytes > 0) {
            const uint8_t *nv12 = outBuf + sizeof(WIN_IRIS_DECODE_RESP);
            size_t uvOff = (size_t)dresp->out_width * dresp->out_height;
            printf("  Y[0..7]  = %02X %02X %02X %02X %02X %02X %02X %02X\n",
                   nv12[0], nv12[1], nv12[2], nv12[3], nv12[4], nv12[5], nv12[6], nv12[7]);
            if (uvOff + 8 <= dresp->out_bytes) {
                printf("  UV[0..7] = %02X %02X %02X %02X %02X %02X %02X %02X\n",
                       nv12[uvOff+0], nv12[uvOff+1], nv12[uvOff+2], nv12[uvOff+3],
                       nv12[uvOff+4], nv12[uvOff+5], nv12[uvOff+6], nv12[uvOff+7]);
            }
            gotFrame = 1;
            break;
        }
        Sleep(20);
    }

    WIN_IRIS_CLOSE_REQ creq = { oresp.session_handle, 0 };
    DeviceIoControl(h, IOCTL_IRIS_CLOSE_SESSION, &creq, sizeof(creq), NULL, 0, &br, NULL);
    printf("CLOSE_SESSION done (gotFrame=%d)\n", gotFrame);

    free(inBuf);
    free(outBuf);
    free(bs);
    CloseHandle(h);
    return gotFrame ? 0 : 5;
}
