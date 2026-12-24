/* Local ARM64 ICD smoke test. No system driver registration or swapchain. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(call) do {VkResult r=(call); if (r!=VK_SUCCESS) {printf("FAIL %s result=%d\n",#call,r);return 2;}} while(0)
#define PROC(fn) PFN_##fn fn=(PFN_##fn)gipa(instance,#fn); if(!fn){puts("missing " #fn);return 3;}
static HMODULE load(const char *file, const char *symbol){
    char path[MAX_PATH],actual[MAX_PATH];
    DWORD len=GetFullPathNameA(file,MAX_PATH,path,NULL);
    if(!len || len>=MAX_PATH) return NULL;
    HMODULE h=LoadLibraryExA(path,NULL,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!h || !GetModuleFileNameA(h,actual,MAX_PATH) || _stricmp(path,actual) || !GetProcAddress(h,symbol)){
        printf("load/export failure %s winerr=%lu\n",path,GetLastError());return NULL;
    }
    printf("loaded=%s export=%s\n",actual,symbol);
    return h;
}
int main(int argc,char **argv){
    setvbuf(stdout,NULL,_IONBF,0);
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    int loops=argc>1 ? atoi(argv[1]) : 0;
    if(loops<0 || loops>256)return 1;
    HMODULE dll=load("vulkan_freedreno.dll","vk_icdGetInstanceProcAddr");
    if(!dll)return 3;
    if(argc>2 && !strcmp(argv[2],"dlls")){
        if(!load("dby_d3d11umd.dll","OpenAdapter10_2") || !load("dby_d3d12umd.dll","OpenAdapter12"))return 3;
        puts("PASS DLL loading only");return 0;
    }
    PFN_vkGetInstanceProcAddr gipa=(PFN_vkGetInstanceProcAddr)GetProcAddress(dll,"vk_icdGetInstanceProcAddr");
    typedef VkResult (VKAPI_PTR *Negotiate)(uint32_t *);
    Negotiate negotiate=(Negotiate)GetProcAddress(dll,"vk_icdNegotiateLoaderICDInterfaceVersion");
    uint32_t version=5;
    if(negotiate)CHECK(negotiate(&version));
    printf("ICD interface=%u\n",version);
    VkInstance instance=NULL;
    PROC(vkCreateInstance)
    VkApplicationInfo app={.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO,.pApplicationName="DBY ARM64 readback",.apiVersion=VK_API_VERSION_1_1};
    VkInstanceCreateInfo ci={.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,.pApplicationInfo=&app};
    CHECK(vkCreateInstance(&ci,NULL,&instance));
    PROC(vkDestroyInstance) PROC(vkEnumeratePhysicalDevices) PROC(vkGetPhysicalDeviceProperties)
    PROC(vkGetPhysicalDeviceMemoryProperties) PROC(vkGetPhysicalDeviceQueueFamilyProperties)
    uint32_t n=0;
    CHECK(vkEnumeratePhysicalDevices(instance,&n,NULL));printf("devices=%u\n",n);
    if(!n || n>8)return 4;
    VkPhysicalDevice phys[8]; CHECK(vkEnumeratePhysicalDevices(instance,&n,phys));
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(phys[0],&props);
    printf("device=%s vendor=%04x deviceID=%x api=%u.%u.%u driver=%x\n",props.deviceName,props.vendorID,props.deviceID,
        VK_VERSION_MAJOR(props.apiVersion),VK_VERSION_MINOR(props.apiVersion),VK_VERSION_PATCH(props.apiVersion),props.driverVersion);
    if(!strstr(props.deviceName,"650"))return 4;
    if(!loops){vkDestroyInstance(instance,NULL);puts("PASS enumeration");return 0;}
    uint32_t qcount=0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys[0],&qcount,NULL);
    if(qcount>32)return 5;
    VkQueueFamilyProperties families[32];
    vkGetPhysicalDeviceQueueFamilyProperties(phys[0],&qcount,families);
    uint32_t family=0;
    while(family<qcount && !(families[family].queueFlags&VK_QUEUE_GRAPHICS_BIT))family++;
    if(family==qcount)return 5;
    float priority=1.f;
    VkDeviceQueueCreateInfo qi={.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,.queueFamilyIndex=family,.queueCount=1,.pQueuePriorities=&priority};
    VkDeviceCreateInfo di={.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,.queueCreateInfoCount=1,.pQueueCreateInfos=&qi};
    PROC(vkCreateDevice) PROC(vkDestroyDevice) PROC(vkGetDeviceQueue)
    VkDevice dev;CHECK(vkCreateDevice(phys[0],&di,NULL,&dev));
    VkQueue q;vkGetDeviceQueue(dev,family,0,&q);
    PROC(vkCreateBuffer) PROC(vkGetBufferMemoryRequirements) PROC(vkAllocateMemory)
    PROC(vkBindBufferMemory) PROC(vkMapMemory) PROC(vkUnmapMemory) PROC(vkDestroyBuffer) PROC(vkFreeMemory)
    PROC(vkCreateCommandPool) PROC(vkDestroyCommandPool) PROC(vkAllocateCommandBuffers)
    PROC(vkBeginCommandBuffer) PROC(vkEndCommandBuffer) PROC(vkCmdFillBuffer) PROC(vkCmdPipelineBarrier)
    PROC(vkCreateFence) PROC(vkResetFences) PROC(vkQueueSubmit) PROC(vkWaitForFences) PROC(vkDestroyFence)
    const uint32_t bytes=65536;
    VkBufferCreateInfo bi={.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,.size=bytes,.usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buf; CHECK(vkCreateBuffer(dev,&bi,NULL,&buf));
    VkMemoryRequirements req;vkGetBufferMemoryRequirements(dev,buf,&req);
    VkPhysicalDeviceMemoryProperties mem;vkGetPhysicalDeviceMemoryProperties(phys[0],&mem);
    uint32_t i=0,flags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for(;i<mem.memoryTypeCount;i++)if((req.memoryTypeBits&(1u<<i)) && (flags&mem.memoryTypes[i].propertyFlags)==flags)break;
    if(i==mem.memoryTypeCount){puts("no coherent type");return 6;}
    VkMemoryAllocateInfo ai={.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,.allocationSize=req.size,.memoryTypeIndex=i};
    VkDeviceMemory allocation; CHECK(vkAllocateMemory(dev,&ai,NULL,&allocation));
    CHECK(vkBindBufferMemory(dev,buf,allocation,0));
    void *mapped;CHECK(vkMapMemory(dev,allocation,0,bytes,0,&mapped));
    memset(mapped,0,bytes);
    VkCommandPoolCreateInfo pc={.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,.queueFamilyIndex=family,.flags=VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool;CHECK(vkCreateCommandPool(dev,&pc,NULL,&pool));
    VkCommandBufferAllocateInfo ca={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,.commandPool=pool,.commandBufferCount=1};
    VkCommandBuffer cmd;CHECK(vkAllocateCommandBuffers(dev,&ca,&cmd));
    VkFenceCreateInfo fc={.sType=VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;CHECK(vkCreateFence(dev,&fc,NULL,&fence));
    printf("queue=%u memoryType=%u submitting=%d\n",family,i,loops);
    for(int j=0;j<loops;j++){
        uint32_t expected=0xa6500001u+j;
        VkCommandBufferBeginInfo begin={.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,.flags=VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        CHECK(vkBeginCommandBuffer(cmd,&begin));
        vkCmdFillBuffer(cmd,buf,0,bytes,expected);
        VkMemoryBarrier bar={.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER,.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT,.dstAccessMask=VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_HOST_BIT,0,1,&bar,0,NULL,0,NULL);
        CHECK(vkEndCommandBuffer(cmd));
        VkSubmitInfo batch={.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO,.commandBufferCount=1,.pCommandBuffers=&cmd};
        CHECK(vkResetFences(dev,1,&fence));
        CHECK(vkQueueSubmit(q,1,&batch,fence));
        CHECK(vkWaitForFences(dev,1,&fence,VK_TRUE,2000000000ull));
        for(i=0;i<bytes/4;i++)if(((volatile uint32_t*)mapped)[i]!=expected){
            printf("mismatch iteration=%d word=%u got=%08x expected=%08x\n",j,i,((volatile uint32_t*)mapped)[i],expected);return 7;
        }
    }
    vkDestroyFence(dev,fence,NULL);vkDestroyCommandPool(dev,pool,NULL);
    vkUnmapMemory(dev,allocation);vkDestroyBuffer(dev,buf,NULL);vkFreeMemory(dev,allocation,NULL);
    vkDestroyDevice(dev,NULL);vkDestroyInstance(instance,NULL);
    printf("PASS %d submissions, %u bytes verified per submission\n",loops,bytes);
    return 0;
}
