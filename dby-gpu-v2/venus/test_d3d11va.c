#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")

typedef struct {
    uint8_t *buf;
    size_t   cap;
    size_t   bytePos;
    int      bitPos;
} BitWriter;

static void bw_put_bit(BitWriter *bw, int b)
{
    if (bw->bytePos >= bw->cap) return;
    if (bw->bitPos == 0) bw->buf[bw->bytePos] = 0;
    if (b) bw->buf[bw->bytePos] |= (uint8_t)(1u << (7 - bw->bitPos));
    bw->bitPos++;
    if (bw->bitPos == 8) { bw->bitPos = 0; bw->bytePos++; }
}
static void bw_put_bits(BitWriter *bw, uint32_t val, int n)
{
    for (int i = n - 1; i >= 0; i--) bw_put_bit(bw, (int)((val >> i) & 1u));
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

static size_t build_test_h264_128x128(uint8_t *out, size_t cap, uint8_t yVal, uint8_t uVal, uint8_t vVal)
{
    static const uint8_t sps_pps[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xE0, 0x1E, 0xDA, 0x08, 0x11, 0x90,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x38, 0x80,
        0x00, 0x00, 0x00, 0x01, 0x65
    };
    if (cap < sizeof(sps_pps) + 32768) return 0;
    memcpy(out, sps_pps, sizeof(sps_pps));
    BitWriter bw = { out + sizeof(sps_pps), cap - sizeof(sps_pps), 0, 0 };
    bw_put_ue(&bw, 0);
    bw_put_ue(&bw, 7);
    bw_put_ue(&bw, 0);
    bw_put_bits(&bw, 0, 4);
    bw_put_ue(&bw, 0);
    bw_put_bit(&bw, 0);
    bw_put_bit(&bw, 0);
    bw_put_ue(&bw, 0);
    for (int mb = 0; mb < 64; mb++) {
        bw_put_ue(&bw, 25);
        bw_align_zero(&bw);
        memset(bw.buf + bw.bytePos, yVal, 256); bw.bytePos += 256;
        memset(bw.buf + bw.bytePos, uVal, 64);  bw.bytePos += 64;
        memset(bw.buf + bw.bytePos, vVal, 64);  bw.bytePos += 64;
    }
    bw_put_bit(&bw, 1);
    bw_align_zero(&bw);
    return sizeof(sps_pps) + bw.bytePos;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    ID3D11VideoDevice *vdev = NULL;
    ID3D11VideoContext *vctx = NULL;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HRESULT hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL,
                                   D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
                                   NULL, 0, D3D11_SDK_VERSION,
                                   &dev, &fl, &ctx);
    if (FAILED(hr)) {
        printf("D3D11CreateDevice(VIDEO_SUPPORT) failed hr=0x%08lX\n", (unsigned long)hr);
        return 1;
    }

    IDXGIDevice *dxgiDev = NULL;
    if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgiDev))) {
        IDXGIAdapter *adp = NULL;
        if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgiDev, &adp))) {
            DXGI_ADAPTER_DESC desc;
            if (SUCCEEDED(IDXGIAdapter_GetDesc(adp, &desc))) {
                printf("Adapter: %ls (VID=0x%04X DID=0x%04X FL=0x%X)\n",
                       desc.Description, desc.VendorId, desc.DeviceId, (unsigned)fl);
            }
            IDXGIAdapter_Release(adp);
        }
        IDXGIDevice_Release(dxgiDev);
    }

    hr = ID3D11Device_QueryInterface(dev, &IID_ID3D11VideoDevice, (void **)&vdev);
    if (FAILED(hr)) {
        printf("QI(ID3D11VideoDevice) failed hr=0x%08lX\n", (unsigned long)hr);
        return 2;
    }
    hr = ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11VideoContext, (void **)&vctx);
    if (FAILED(hr)) {
        printf("QI(ID3D11VideoContext) failed hr=0x%08lX\n", (unsigned long)hr);
        return 3;
    }

    UINT pcnt = ID3D11VideoDevice_GetVideoDecoderProfileCount(vdev);
    printf("D3D11VA Decoder Profile Count = %u\n", pcnt);
    int hasH264 = 0, hasHevc = 0, hasVp9 = 0;
    for (UINT i = 0; i < pcnt; i++) {
        GUID g;
        if (SUCCEEDED(ID3D11VideoDevice_GetVideoDecoderProfile(vdev, i, &g))) {
            if (IsEqualGUID(&g, &D3D11_DECODER_PROFILE_H264_VLD_NOFGT)) hasH264 = 1;
            if (IsEqualGUID(&g, &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN))  hasHevc = 1;
            if (IsEqualGUID(&g, &D3D11_DECODER_PROFILE_VP9_VLD_PROFILE0)) hasVp9 = 1;
        }
    }
    printf("Supported: H264=%d HEVC=%d VP9=%d\n", hasH264, hasHevc, hasVp9);
    if (!hasH264) {
        printf("H264_VLD_NOFGT not reported!\n");
        return 4;
    }

    D3D11_VIDEO_DECODER_DESC vdesc;
    memset(&vdesc, 0, sizeof(vdesc));
    vdesc.Guid = D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
    vdesc.SampleWidth = 128;
    vdesc.SampleHeight = 128;
    vdesc.OutputFormat = DXGI_FORMAT_NV12;

    UINT cfgCnt = 0;
    hr = ID3D11VideoDevice_GetVideoDecoderConfigCount(vdev, &vdesc, &cfgCnt);
    if (FAILED(hr) || cfgCnt == 0) {
        printf("GetVideoDecoderConfigCount failed hr=0x%08lX cnt=%u\n", (unsigned long)hr, cfgCnt);
        return 5;
    }
    D3D11_VIDEO_DECODER_CONFIG cfg;
    hr = ID3D11VideoDevice_GetVideoDecoderConfig(vdev, &vdesc, 0, &cfg);
    if (FAILED(hr)) {
        printf("GetVideoDecoderConfig failed hr=0x%08lX\n", (unsigned long)hr);
        return 6;
    }

    ID3D11VideoDecoder *vdec = NULL;
    hr = ID3D11VideoDevice_CreateVideoDecoder(vdev, &vdesc, &cfg, &vdec);
    if (FAILED(hr)) {
        printf("CreateVideoDecoder failed hr=0x%08lX\n", (unsigned long)hr);
        return 7;
    }
    printf("CreateVideoDecoder(H264 128x128 NV12) OK!\n");

    D3D11_TEXTURE2D_DESC tdesc;
    memset(&tdesc, 0, sizeof(tdesc));
    tdesc.Width = 128;
    tdesc.Height = 128;
    tdesc.MipLevels = 1;
    tdesc.ArraySize = 1;
    tdesc.Format = DXGI_FORMAT_NV12;
    tdesc.SampleDesc.Count = 1;
    tdesc.Usage = D3D11_USAGE_DEFAULT;
    tdesc.BindFlags = D3D11_BIND_DECODER;

    ID3D11Texture2D *nv12Tex = NULL;
    hr = ID3D11Device_CreateTexture2D(dev, &tdesc, NULL, &nv12Tex);
    if (FAILED(hr)) {
        printf("CreateTexture2D(NV12) failed hr=0x%08lX\n", (unsigned long)hr);
        return 8;
    }

    D3D11_VIDEO_DECODER_OUTPUT_VIEW_DESC ovd;
    memset(&ovd, 0, sizeof(ovd));
    ovd.DecodeProfile = D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
    ovd.ViewDimension = D3D11_VDOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.ArraySlice = 0;

    ID3D11VideoDecoderOutputView *outView = NULL;
    hr = ID3D11VideoDevice_CreateVideoDecoderOutputView(vdev, (ID3D11Resource *)nv12Tex, &ovd, &outView);
    if (FAILED(hr)) {
        printf("CreateVideoDecoderOutputView failed hr=0x%08lX\n", (unsigned long)hr);
        return 9;
    }

    uint8_t bs[65536];
    size_t bsLen = build_test_h264_128x128(bs, sizeof(bs), 0x80, 0x60, 0xA0);

    hr = ID3D11VideoContext_DecoderBeginFrame(vctx, vdec, outView, 0, NULL);
    if (FAILED(hr)) {
        printf("DecoderBeginFrame failed hr=0x%08lX\n", (unsigned long)hr);
        return 10;
    }

    void *bsPtr = NULL;
    UINT bsCap = 0;
    hr = ID3D11VideoContext_GetDecoderBuffer(vctx, vdec, D3D11_VIDEO_DECODER_BUFFER_BITSTREAM, &bsCap, &bsPtr);
    if (FAILED(hr) || !bsPtr || bsCap < bsLen) {
        printf("GetDecoderBuffer(BITSTREAM) failed hr=0x%08lX cap=%u\n", (unsigned long)hr, bsCap);
        return 11;
    }
    memcpy(bsPtr, bs, bsLen);
    ID3D11VideoContext_ReleaseDecoderBuffer(vctx, vdec, D3D11_VIDEO_DECODER_BUFFER_BITSTREAM);

    D3D11_VIDEO_DECODER_BUFFER_DESC bdesc;
    memset(&bdesc, 0, sizeof(bdesc));
    bdesc.BufferType = D3D11_VIDEO_DECODER_BUFFER_BITSTREAM;
    bdesc.DataOffset = 0;
    bdesc.DataSize = (UINT)bsLen;

    hr = ID3D11VideoContext_SubmitDecoderBuffers(vctx, vdec, 1, &bdesc);
    if (FAILED(hr)) {
        printf("SubmitDecoderBuffers failed hr=0x%08lX\n", (unsigned long)hr);
        return 12;
    }

    hr = ID3D11VideoContext_DecoderEndFrame(vctx, vdec);
    if (FAILED(hr)) {
        printf("DecoderEndFrame failed hr=0x%08lX\n", (unsigned long)hr);
        return 13;
    }
    printf("D3D11VA DecoderEndFrame OK!\n");

    /* Copy to staging NV12 and read back pixels */
    tdesc.Usage = D3D11_USAGE_STAGING;
    tdesc.BindFlags = 0;
    tdesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *stg = NULL;
    hr = ID3D11Device_CreateTexture2D(dev, &tdesc, NULL, &stg);
    if (FAILED(hr)) {
        printf("CreateTexture2D(STAGING) failed hr=0x%08lX\n", (unsigned long)hr);
        return 14;
    }
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stg, (ID3D11Resource *)nv12Tex);

    D3D11_MAPPED_SUBRESOURCE map;
    hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stg, 0, D3D11_MAP_READ, 0, &map);
    if (FAILED(hr)) {
        printf("Map(STAGING) failed hr=0x%08lX\n", (unsigned long)hr);
        return 15;
    }
    const uint8_t *yRow = (const uint8_t *)map.pData;
    const uint8_t *uvRow = yRow + map.RowPitch * 128;
    printf("STAGING NV12 RowPitch=%u:\n", map.RowPitch);
    printf("  Y[0..7]  = %02X %02X %02X %02X %02X %02X %02X %02X\n",
           yRow[0], yRow[1], yRow[2], yRow[3], yRow[4], yRow[5], yRow[6], yRow[7]);
    printf("  UV[0..7] = %02X %02X %02X %02X %02X %02X %02X %02X\n",
           uvRow[0], uvRow[1], uvRow[2], uvRow[3], uvRow[4], uvRow[5], uvRow[6], uvRow[7]);
    int pass = (yRow[0] == 0x80 && yRow[7] == 0x80 && uvRow[0] == 0x60 && uvRow[1] == 0xA0);
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stg, 0);

    ID3D11Texture2D_Release(stg);
    ID3D11VideoDecoderOutputView_Release(outView);
    ID3D11Texture2D_Release(nv12Tex);
    ID3D11VideoDecoder_Release(vdec);
    ID3D11VideoContext_Release(vctx);
    ID3D11VideoDevice_Release(vdev);
    ID3D11DeviceContext_Release(ctx);
    ID3D11Device_Release(dev);

    printf("D3D11VA_E2E=%s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 16;
}
