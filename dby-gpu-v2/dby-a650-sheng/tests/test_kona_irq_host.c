/* Simulate callback ownership and the DBYG0332 probe / arm / disarm protocol. */
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <wchar.h>
#include <ntddk.h>
typedef long LONG;
typedef uintptr_t ULONG_PTR;
typedef const wchar_t *UNICODE_STRING;
typedef struct { UNICODE_STRING *name; } OBJECT_ATTRIBUTES;
typedef void (*PCALLBACK_FUNCTION)(void*,void*,void*);
typedef struct { PCALLBACK_FUNCTION fn; void *ctx; int refs; } Callback, *PCALLBACK_OBJECT;
#define NT_SUCCESS(v) ((v)>=0)
#define UNREFERENCED_PARAMETER(x) ((void)x)
#define RtlInitUnicodeString(p,n) (*(p)=(n))
#define InitializeObjectAttributes(o,n,f,r,s) ((o)->name=(n))
#define InterlockedExchange(p,v) (*(p)=(v))
#define InterlockedCompareExchange(p,a,b) (*(p))
static Callback notify,ctrl;
static int failAt, armed, ticks;
static int ExCreateCallback(Callback **out,OBJECT_ATTRIBUTES *oa,int create,int multi){
    assert(!create && multi);
    Callback *cb=wcscmp(*oa->name,L"\\Callback\\DbyGpuIrqNotify")==0 ? &notify : &ctrl;
    if(cb==&ctrl) assert(!wcscmp(*oa->name,L"\\Callback\\DbyGpuIrqCtrl"));
    if(failAt==(cb==&notify?1:2))return -1;
    cb->refs++; *out=cb; return 0;
}
static void *ExRegisterCallback(Callback *cb,PCALLBACK_FUNCTION fn,void *ctx){
    assert(!cb->fn);
    if(failAt==(cb==&notify?3:4))return NULL;
    cb->fn=fn;cb->ctx=ctx;return cb;
}
static void ExUnregisterCallback(Callback *cb){assert(cb->fn);cb->fn=NULL;}
static void ObDereferenceObject(Callback *cb){assert(!cb->fn && cb->refs==1);cb->refs--;}
static void ExNotifyCallback(Callback *cb,void *cmd,void *unused){
    assert(cb==&ctrl);
    if((uintptr_t)cmd==3){
        if(failAt!=5)cb->fn(cb->ctx,(void*)(uintptr_t)2,unused);
    }else if((uintptr_t)cmd==1){
        assert(!armed && notify.fn);armed=1;
    }else{assert(cmd==NULL && armed);armed=0;}
}
#include "kona_irq.h"
static void receive(void *ctx,void *count,void *unused){assert(ctx && count && !unused);ticks++;}
int main(void){
    KONA_IRQ irq={0};
    for(int round=0;round<100;round++){
        for(failAt=0;failAt<6;failAt++){
            int ok=KonaBridgeConnect(&irq,receive);
            assert(ok==(failAt==0) && armed==ok);
            if(ok)notify.fn(notify.ctx,(void*)(uintptr_t)11,NULL);
            else assert(!notify.fn && !ctrl.fn && !notify.refs && !ctrl.refs);
            KonaBridgeRelease(&irq);
            KonaBridgeRelease(&irq);
            assert(!armed && !notify.refs && !ctrl.refs && !notify.fn && !ctrl.fn);
        }
    }
    assert(ticks==100);
    puts("GSIV 332 callback lifetime, 5 failure paths, 100 cycles OK");
    return 0;
}
