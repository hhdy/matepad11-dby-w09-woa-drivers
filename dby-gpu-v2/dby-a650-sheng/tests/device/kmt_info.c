/* Query the installed DBY escape contract without submitting GPU work. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "adreno740_escape.h"

static int query(D3DKMT_HANDLE adapter, D3DKMT_HANDLE device, unsigned nr, void *p, unsigned length) {
    struct topazgpu_escape esc = {.magic=TOPAZGPU_ESC_MAGIC,.nr=nr,.size=length,.ret=-1};
    if (length>sizeof(esc.data)) return -1;
    memcpy(esc.data,p,length);
    D3DKMT_ESCAPE arg={.hAdapter=adapter,.hDevice=device,.Type=D3DKMT_ESCAPE_DRIVERPRIVATE,
        .pPrivateDriverData=&esc,.PrivateDriverDataSize=sizeof(esc)};
    NTSTATUS status=D3DKMTEscape(&arg);
    if (status || esc.ret) return status ? (int)status : esc.ret;
    memcpy(p,esc.data,length);
    return 0;
}
int main(void) {
    D3DKMT_ADAPTERINFO adapters[16]={0};
    D3DKMT_ENUMADAPTERS2 ea={.NumAdapters=16,.pAdapters=adapters};
    NTSTATUS st=D3DKMTEnumAdapters2(&ea);
    printf("enum status=%lx count=%lu\n",st,ea.NumAdapters);
    if(st) return 1;
    int found=0;
    for(UINT i=0;i<ea.NumAdapters;i++){
        D3DKMT_HANDLE a=adapters[i].hAdapter;
        D3DKMT_CREATEDEVICE create={.hAdapter=a};
        st=D3DKMTCreateDevice(&create);
        if(!st){
            struct topazgpu_version ver={0};
            int ret=query(a,create.hDevice,TOPAZGPU_NR_VERSION,&ver,sizeof(ver));
            printf("adapter=%u query=%x version=%d.%d.%d name=%.16s\n",i,ret,ver.major,ver.minor,ver.patch,ver.name);
            if(!ret && (!strncmp(ver.name,"dbygpu-a650",12) || !strncmp(ver.name,"msm",4))){
                found++;
                const unsigned ids[]={1,3,2,6,7,9,0x15};
                const char *names[]={"gpu","chip","gmem","gmem_base","priorities","faults_param","vm_bind"};
                for(unsigned j=0;j<sizeof(ids)/sizeof(ids[0]);j++){
                    struct {unsigned pipe,param; uint64_t value;unsigned len,pad;} p={.pipe=0x10,.param=ids[j]};
                    int code=query(a,create.hDevice,0x40,&p,sizeof(p));
                    printf("%s rc=%d value=0x%llx\n",names[j],code,(unsigned long long)p.value);
                }
            }
            D3DKMT_DESTROYDEVICE destroy={.hDevice=create.hDevice};if(D3DKMTDestroyDevice(&destroy))return 3;
        }
        D3DKMT_CLOSEADAPTER close={.hAdapter=a};if(D3DKMTCloseAdapter(&close))return 4;
    }
    return found==1?0:2;
}
