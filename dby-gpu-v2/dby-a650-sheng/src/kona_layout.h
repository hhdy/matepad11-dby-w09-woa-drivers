#pragma once

/* DBY-W09 MMU1, 4 KiB pages. Pack the low firmware window and the
 * high shared buffers into ONE MDL without mapping the IOVA gap. */
#define KONA_EXT_BASE   0x4000u
#define KONA_EXT_SIZE   (0x160000u - KONA_EXT_BASE)
#define KONA_HFI_OFF    (KONA_EXT_SIZE + 0x5000u) /* dummy, then 4 log pages */
#define KONA_DATA_BYTES (KONA_HFI_OFF + 0x4000u)
#define KONA_TEST_RINGS 0u

static __inline ULONG KonaGmuVa(ULONG offset)
{
    if (offset >= KONA_DATA_BYTES) return 0u;
    return offset < KONA_EXT_SIZE ? KONA_EXT_BASE + offset :
           0x60000000u + (offset - KONA_EXT_SIZE);
}

static __inline BOOLEAN KonaGeometry(ULONG idr1)
{
    /* PAGESIZE=0, NUMPAGENDXB=2, five banks (DBY IDR1 0x20000005). */
    return (idr1 & 0xf00000ffu) == 0x20000005u;
}

static __inline BOOLEAN KonaOverlaps(ULONG smr, ULONG sid, ULONG mask)
{
    /* Only bits compared by BOTH matchers can distinguish the streams. */
    ULONG fixed = 0xffffu & ~(((smr >> 16) & 0x7fffu) | mask);
    return (smr & 0x80000000u) != 0 && ((smr ^ sid) & fixed) == 0;
}

static __inline ULONGLONG KonaCanonicalVa(ULONGLONG va)
{
    /* The GPU carries 49 bits. ATS1PR needs the sign-extended TTBR1 VA. */
    return (va & (1ULL << 48)) ? va | 0xfffe000000000000ULL : va;
}

static __inline BOOLEAN KonaParMatches(ULONGLONG par, ULONGLONG pagePa)
{
    return !(par & 1ULL) && (par & 0x0000fffffffff000ULL) == pagePa;
}

static __inline BOOLEAN KonaValidImage(const UCHAR *image, ULONG length)
{
    /* Pin the block layout of the DBY a650_gmu.bin before GmuFwWalk can
     * issue any TCM writes. Zero-size descriptors reserve memory. Payload
     * headers have unused type/value words. This checks structure only. */
    static const ULONG blocks[][4] = {
        {0,          0, 1, 0x200},   {0x200,      0, 1, 0x200},
        {0x400,      0, 1, 0x3c00},  {0x4000,     0, 1, 0x8000},
        {0x10004000, 0, 1, 0x3fe0},  {0x10007fdc, 0, 1, 0x24},
        {0x144000,   0, 1, 0x13000}, {0x157000,   0, 1, 0x9000},
        {0x60000000, 0, 7, 0x1000},
        {0, 0xc0}, {0x200, 0x140}, {0x400, 0x370c},
        {0x4000, 0x55d0}, {0x157000, 0x398},
        {0x10004000, 0xec0}, {0x10007fdc, 0x18}
    };
    if (!image) return 0;
    for (ULONG i = 0; i < sizeof(blocks) / sizeof(blocks[0]); ++i) {
        ULONG h[4];
        if (length < sizeof(h)) return 0;
        RtlCopyMemory(h, image, sizeof(h));
        image += sizeof(h);
        length -= sizeof(h);
        if (h[0] != blocks[i][0] || h[1] != blocks[i][1] || h[1] > length)
            return 0;
        if (!h[1] && (h[2] != blocks[i][2] || h[3] != blocks[i][3]))
            return 0;
        image += h[1];
        length -= h[1];
    }
    return length == 0;
}
