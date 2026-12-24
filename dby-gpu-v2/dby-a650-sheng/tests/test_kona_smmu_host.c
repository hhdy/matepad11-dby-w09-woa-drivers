#include <ntddk.h>
#include <assert.h>
#include <stdio.h>
#include "hw_a650/gpu_smmu.h"
#include "hw_a650/gmu_fw.h"
#include "kona_layout.h"

static ULONG regs[GPU_SMMU_SIZE/4];
static ULONGLONG tables[0x20000/8];
#define REG(off) regs[(off)/4]
#define PT_BASE 0x10000000u
#define DATA_BASE 0x20000000u

static void Log(void *ctx, const char *msg, ULONG v) { (void)ctx; (void)msg; (void)v; }
static ULONGLONG Walk(ULONG va)
{
    ULONGLONG *t = tables;
    for (int shift=30; shift>=12; shift-=9) {
        ULONGLONG e = t[(va >> shift) & 511];
        if (!(e & 1)) return 0;
        ULONGLONG pa = e & 0x0000fffffffff000ULL;
        if (shift==12) return pa;
        assert(pa >= PT_BASE && pa < PT_BASE + sizeof(tables));
        t = tables + (pa-PT_BASE)/8;
    }
    return 0;
}
static void Block(void *ctx, const GMU_FW_BLOCK *b)
{
    ++((ULONG *)ctx)[b->Where];
    if (b->Where == GmuFwMemory) {
        assert(Walk(b->Address) && Walk(b->Address+b->Size-1));
        assert(b->Offset >= KONA_EXT_BASE && b->Offset+b->Size <= KONA_EXT_BASE+KONA_EXT_SIZE);
    } else assert(b->Offset+b->Size <= 0x4000);
}
int main(int argc,char **argv)
{
    GPU_SMMU_CONTEXT s={0};
    s.Mmio=(UCHAR *)regs; s.ContextBank=1; s.Log=Log;
    s.TableVirtual=tables; s.TableSize=sizeof(tables); s.TablePhysical.QuadPart=PT_BASE;
    REG(0x20)=6; REG(0x24)=0x20000005;
    REG(0x800)=0x84010000; REG(0xc04)=0x20000;
    assert(GpuSmmuBegin(&s));
    for (ULONG off=0;off<KONA_DATA_BYTES;off+=4096) {
        PHYSICAL_ADDRESS pa={DATA_BASE+2*off};
        assert(GpuSmmuMap(&s,KonaGmuVa(off),pa,4096));
    }
    for (ULONG off=0;off<KONA_DATA_BYTES;off+=4096)
        assert(Walk(KonaGmuVa(off))==DATA_BASE+2*off);
    assert(!Walk(0) && !Walk(0x160000) && !Walk(0x60009000));
    FILE *file=NULL;
    static UCHAR fw[131072];
    ULONG count[3]={0};
    assert(argc==2 && !fopen_s(&file,argv[1],"rb"));
    ULONG len=(ULONG)fread(fw,1,sizeof(fw),file);
    fclose(file);
    assert(KonaValidImage(fw,len) && GmuFwWalk(fw,len,Block,count));
    assert(count[GmuFwItcm]==3 && count[GmuFwDtcm]==2 && count[GmuFwMemory]==2);
    assert(!GpuSmmuCommitAt(&s,5,0x400,0,0)); /* occupied */
    assert(!GpuSmmuCommitAt(&s,5,0x400,1,0)); /* route changed */
    REG(0x97f4)=1;
    assert(!GpuSmmuCommitAt(&s,5,0x400,1,0x20000)); /* stalled TLB */
    assert(!REG(0x9000) && !REG(0x804) && REG(0xc04)==0x20000);
    REG(0x97f4)=0;
    assert(GpuSmmuCommitAt(&s,5,0x400,1,0x20000));
    assert(REG(0x9000)&1);
    assert(REG(0x9020)==PT_BASE && REG(0x804)==0x84000005 && REG(0xc04)==1);
    REG(0x98f0)=1;
    assert(GpuSmmuTranslate(&s,0x4000)==~0ULL);
    GpuSmmuTeardown(&s);
    assert(!REG(0x9000) && !REG(0x804) && REG(0xc04)==0x20000);
    REG(0x804)=0x80000009;
    GpuSmmuTeardown(&s);
    assert(REG(0x804)==0x80000009 && REG(0x800)==0x84010000);
    puts("GMU firmware walker, CB1 tables, stream ownership and teardown OK");
    return 0;
}
