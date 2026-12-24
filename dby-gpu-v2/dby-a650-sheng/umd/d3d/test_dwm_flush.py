"""Exercise the actual patched flush branches with mock COM calls on a WSL host."""
from pathlib import Path
import sys, subprocess, tempfile, json
here=Path(__file__).resolve().parent
sys.path.insert(0,str(here.parent))
from verify_stack import inspect, OUT
src=Path(sys.argv[1])/'Adreno740-D3D11-DXVK'
def section(file,start,stop):
    c=(src/file).read_text()
    a=c.index(start)
    return c[a:c.index(stop,a)]
flush=section('a740_device.c','static void a740_flush_context_impl','static VOID APIENTRY a740_release_resource')
role=section('a740_dxgi.c','static BOOL dby_dwm_process','static UINT a740_dxgi_mpo_compute_run_ahead')
bridge=section('a740_dxvk.cpp','HRESULT DXVK_IDXGIVkInteropDevice1_FlushRenderingCommands','void DXVK_TrimMemory')
assert 'return DBY_DxvkFlush(device, TRUE);' in bridge
assert 'ExecuteFlush(dxvk::GpuFlushType::ExplicitFlush, nullptr, waitForSubmit)' in bridge
for name in ['a740_resource.c','a740_dxgi.c','a740_d11_video.cpp']:
    assert 'DBY_DxvkFlush(' not in (src/name).read_text()
mock=r'''
#include <wchar.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
typedef int BOOL, HRESULT;
typedef unsigned int DWORD,UINT;
typedef wchar_t WCHAR;
#define APIENTRY
#define MAX_PATH 260
#define VOID void
#define FAILED(x) ((x)<0)
#define TRUE 1
#define FALSE 0
#define D3D11_1DDI_FLUSH_UNLESS_NO_COMMANDS 1u
static const wchar_t *image;
static unsigned GetModuleFileNameW(void *h,wchar_t *s,unsigned n){
  wcsncpy(s,image,n);return wcslen(image);
}
#define lstrcmpiW wcscasecmp
typedef struct {void *pDrvPrivate;} D3D10DDI_HDEVICE;
typedef struct {struct {int pCtx1,pDev1,presentFenceReady,presentFenceDisabled,presentInFlight;} base;
  int has_shared_resources,dbyDwmMpo,retired_count;} A740D11Device;
static int syncCalls,asyncCalls,normal,removed,fail;
#define InterlockedCompareExchange(p,a,b) (*(p))
#define ID3D11Device1_GetDeviceRemovedReason(d) removed
#define tritonSetError(b,e) ((void)0)
#define a740_reap_retired_vk(d,f) ((void)0)
#define tritonPerformAmortizedProcessing(d) ((void)0)
#define ID3D11DeviceContext1_Flush(c) (++normal)
static int DBY_DxvkFlush(int d,int wait){if(wait)++syncCalls;else ++asyncCalls;return fail;}
'''
main=r'''
int main(void){
 image=L"C:\\Windows\\System32\\DWM.EXE";assert(dby_dwm_process());
 image=L"C:\\Apps\\notdwm.exe";assert(!dby_dwm_process());
 image=L"";assert(!dby_dwm_process());
 A740D11Device d={{1,1,1,0,0},1,1,0};D3D10DDI_HDEVICE h={&d};
 int cases=0;
 for(int role=-1;role<=1;role++)for(unsigned fl=0;fl<8;fl++)for(int v=0;v<16;v++){
    d.dbyDwmMpo=role;d.base.presentFenceReady=v&1;d.base.presentFenceDisabled=v&2;
    d.base.presentInFlight=v&4;d.has_shared_resources=v&8;
    syncCalls=asyncCalls=normal=0;
    assert(a740_flush_wddm2_0(h,0,fl));
    assert(asyncCalls==(role==1 && fl<2 && v==9));
    assert(normal==!(v&8));assert(syncCalls+asyncCalls+normal==1);cases++;
 }
 d.base.presentInFlight=d.base.presentFenceDisabled=0;
 syncCalls=asyncCalls=normal=0;
 a740_flush(h);assert(syncCalls==1 && !asyncCalls);
 fail=-1; a740_flush11_1(h,0);assert(normal==1 && asyncCalls==1);
 removed=-1; a740_flush11_1(h,0);assert(d.base.presentFenceDisabled && asyncCalls==1);
 printf("PASS %d flag/state combinations + process, legacy, failure and device removal\n",cases);
}
'''
with tempfile.TemporaryDirectory() as d:
    exe=Path(d)/'test'
    subprocess.run(['cc','-std=gnu11','-Werror','-x','c','-','-o',str(exe)],input=mock+role+flush+main,text=True,check=True)
    subprocess.run([str(exe)],check=True)
trial=OUT/'trial-dwm-flush'
records=[]
for a,s in [('arm64',''),('x64','_x64'),('x86','_x86')]:
    dll=trial/'d3d/dxvk'/a/('dby_d3d11umd'+s+'.dll')
    records.append(inspect(dll,a,'d3d11','vulkan_freedreno'+s+'.dll'))
(trial/'verified.json').write_text(json.dumps(records,indent=2)+'\n')
print('PASS D3D11 ARM64, x64 and x86 PE checks')
