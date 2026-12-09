/* Minimal Windows probe: does winevulkan expose the Vulkan fd extensions? */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

typedef VkResult (VKAPI_PTR *PFN_vkEnumerateInstanceExtensionProperties)(const char*, uint32_t*, VkExtensionProperties*);
typedef VkResult (VKAPI_PTR *PFN_vkEnumerateDeviceExtensionProperties)(VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);

static void check_ext(VkExtensionProperties *props, uint32_t n, const char *name)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (!strcmp(props[i].extensionName, name))
        {
            printf("EXT PRESENT: %s (rev %u)\n", name, props[i].specVersion);
            return;
        }
    printf("EXT MISSING: %s\n", name);
}

int main(void)
{
    HMODULE mod = LoadLibraryA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkEnumerateInstanceExtensionProperties eiep;
    PFN_vkEnumerateDeviceExtensionProperties edep;
    VkInstanceCreateInfo ici = {0};
    VkInstance inst = VK_NULL_HANDLE;
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    uint32_t n = 0;
    VkExtensionProperties props[512];
    const char *want[] = {
        VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
        VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        "VK_KHR_external_memory_win32",
        "VK_KHR_external_semaphore_win32",
        VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME,
    };
    unsigned int i;
    VkResult vr;

    if (!mod) { printf("FAIL: cannot load vulkan-1.dll (err %lu)\n", (unsigned long)GetLastError()); return 1; }
    printf("Loaded vulkan-1.dll at %p\n", (void*)mod);
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(mod, "vkGetInstanceProcAddr");
    if (!gipa) { printf("FAIL: no vkGetInstanceProcAddr\n"); return 1; }
    eiep = (PFN_vkEnumerateInstanceExtensionProperties) gipa(NULL, "vkEnumerateInstanceExtensionProperties");
    printf("eiep=%p\n", (void*)eiep);
    if (!eiep) return 1;

    vr = eiep(NULL, &n, NULL);
    printf("instance ext count = %u (vr=%d)\n", n, vr);
    if (n > 512) n = 512;
    vr = eiep(NULL, &n, props);
    printf("instance ext enumerated = %u (vr=%d)\n", n, vr);
    check_ext(props, n, VK_KHR_SURFACE_EXTENSION_NAME);
    check_ext(props, n, "VK_KHR_win32_surface");
    check_ext(props, n, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);

    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    vr = ((PFN_vkCreateInstance)gipa(NULL,"vkCreateInstance"))(&ici, NULL, &inst);
    printf("vkCreateInstance vr=%d inst=%p\n", vr, (void*)inst);
    if (vr != VK_SUCCESS || !inst) return 1;
    edep = (PFN_vkEnumerateDeviceExtensionProperties) gipa(inst, "vkEnumerateDeviceExtensionProperties");
    printf("edep=%p\n", (void*)edep);
    if (!edep) return 1;

    n = 1;
    vr = ((PFN_vkEnumeratePhysicalDevices)gipa(inst,"vkEnumeratePhysicalDevices"))(inst, &n, &phys);
    printf("vkEnumeratePhysicalDevices vr=%d n=%u\n", vr, n);
    if (vr != VK_SUCCESS || n < 1) return 1;

    n = 0;
    vr = edep(phys, NULL, &n, NULL);
    printf("device ext count = %u (vr=%d)\n", n, vr);
    if (n > 512) n = 512;
    vr = edep(phys, NULL, &n, props);
    printf("device ext enumerated = %u (vr=%d)\n", n, vr);
    for (i = 0; i < sizeof(want)/sizeof(want[0]); i++)
        check_ext(props, n, want[i]);

    /* Try creating a device with fd extensions; report proc availability. */
    {
        VkDeviceCreateInfo dci = {0};
        VkDeviceQueueCreateInfo qci = {0};
        float prio = 1.0f;
        VkDevice dev = VK_NULL_HANDLE;
        const char *exts[] = {
            VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
            VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
        };
        PFN_vkGetDeviceProcAddr gdpa;
        const char *pnames[] = { "vkGetMemoryFdKHR", "vkGetSemaphoreFdKHR",
                                 "vkImportMemoryFdKHR", "vkImportSemaphoreFdKHR",
                                 "vkGetMemoryWin32HandleKHR" };
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = 2;
        dci.ppEnabledExtensionNames = exts;
        vr = ((PFN_vkCreateDevice)gipa(inst,"vkCreateDevice"))(phys, &dci, NULL, &dev);
        printf("vkCreateDevice(with fd exts) vr=%d dev=%p\n", vr, (void*)dev);
        if (vr == VK_SUCCESS && dev)
        {
            gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
            for (i = 0; i < sizeof(pnames)/sizeof(pnames[0]); i++)
                printf("PROC %-32s = %p\n", pnames[i], (void*)gdpa(dev, pnames[i]));
        }
        else
        {
            /* Retry with memory-fd only. */
            const char *memext[] = { VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME };
            dci.enabledExtensionCount = 1;
            dci.ppEnabledExtensionNames = memext;
            vr = ((PFN_vkCreateDevice)gipa(inst,"vkCreateDevice"))(phys, &dci, NULL, &dev);
            printf("vkCreateDevice(memory-fd only) vr=%d dev=%p\n", vr, (void*)dev);
            if (vr == VK_SUCCESS && dev)
            {
                gdpa = (PFN_vkGetDeviceProcAddr)gipa(inst, "vkGetDeviceProcAddr");
                for (i = 0; i < sizeof(pnames)/sizeof(pnames[0]); i++)
                    printf("PROC %-32s = %p\n", pnames[i], (void*)gdpa(dev, pnames[i]));
            }
        }
    }
    printf("PROBE DONE\n");
    return 0;
}
