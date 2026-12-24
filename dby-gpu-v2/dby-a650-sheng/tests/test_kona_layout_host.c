#include <assert.h>
#include <stdio.h>
#include <string.h>
typedef unsigned char BOOLEAN, UCHAR;
typedef unsigned long ULONG;
typedef unsigned long long ULONGLONG;
#define RtlCopyMemory memcpy
#include "kona_layout.h"

int main(int argc, char **argv)
{
    static UCHAR fw[131072];
    FILE *file = NULL;
    assert(argc == 2 && fopen_s(&file, argv[1], "rb") == 0);
    ULONG n = (ULONG)fread(fw, 1, sizeof(fw), file);
    fclose(file);
    assert(n == 41548 && KonaValidImage(fw, n));
    for (ULONG i = 0; i < n; ++i) assert(!KonaValidImage(fw, i));
    assert(!KonaValidImage(fw, n+1) && !KonaValidImage(NULL, n));
    fw[15] ^= 1; /* descriptor length */
    assert(!KonaValidImage(fw, n));
    fw[15] ^= 1;
    fw[9*16+3] = 0x60; /* payload pointing into shared buffers */
    assert(!KonaValidImage(fw, n));
    fw[9*16+3] = 0;
    memset(fw+9*16+4, 0xff, 4);
    assert(!KonaValidImage(fw, n));

    assert(KonaGeometry(0x20000005) && !KonaGeometry(0xa0000005));
    assert(!KonaGeometry(0x20000002) && !KonaGeometry(0x30000005));
    assert(KonaOverlaps(0x84010000, 0x401, 0));
    assert(KonaOverlaps(0x80000405, 5, 0x400));
    assert(!KonaOverlaps(0x84010000, 5, 0x400));
    assert(!KonaOverlaps(0x04000005, 5, 0x400));
    assert(KonaCanonicalVa(0x1ff8000000000ULL) == 0xffffff8000000000ULL);
    assert(KonaCanonicalVa(0x60005000) == 0x60005000);
    assert(KonaParMatches(0xff00000123456080ULL, 0x123456000ULL));
    assert(!KonaParMatches(0x12345001, 0x12345000));
    assert(!KonaParMatches(0x12345000, 0x112345000ULL));
    assert(!KonaParMatches(~0ULL, 0));
    assert(KonaGmuVa(0) == 0x4000 && KonaGmuVa(0x153000) == 0x157000);
    assert(KonaGmuVa(KONA_EXT_SIZE-1) == 0x15ffff);
    assert(KonaGmuVa(KONA_EXT_SIZE) == 0x60000000);
    assert(KonaGmuVa(KONA_EXT_SIZE+4096) == 0x60001000);
    assert(KonaGmuVa(KONA_HFI_OFF) == 0x60005000);
    assert(KonaGmuVa(KONA_DATA_BYTES-1) == 0x60008fff);
    assert(!KonaGmuVa(KONA_DATA_BYTES) && !KonaGmuVa(~0u));
    for (ULONG off=4096; off<KONA_DATA_BYTES; off+=4096) {
        assert(!(KonaGmuVa(off) & 4095) && KonaGmuVa(off)>KonaGmuVa(off-4096));
    }
    puts("DBY firmware, GMU layout, stream matches and ATS OK");
    return 0;
}
