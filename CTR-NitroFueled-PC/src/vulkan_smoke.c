/* Independent backend smoke test: command submission and readback, no game graphics. */
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __APPLE__
#include <unistd.h>
#endif
#define CHECK(call) do { VkResult r = (call); if (r != VK_SUCCESS) { \
    fprintf(stderr, "Vulkan: %s returned %d\n", #call, r); exit(1); } } while (0)

int vulkan_smoke(void) {
#ifdef __APPLE__
    if (!getenv("VK_DRIVER_FILES") && !getenv("VK_ICD_FILENAMES")) {
        static const char *const icd_candidates[] = {
#if defined(__aarch64__) || defined(__arm64__)
            "out/arm64/icd/kosmickrisp_mesa_icd.json",
            "out/icd/kosmickrisp_mesa_icd.aarch64.json",
            "/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json",
            "/opt/homebrew/share/vulkan/icd.d/kosmickrisp_mesa_icd.json",
            "/opt/homebrew/etc/vulkan/icd.d/kosmickrisp_mesa_icd.aarch64.json",
            "/opt/homebrew/share/vulkan/icd.d/MoltenVK_icd.json",
            "/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json",
#else
            "out/icd/kosmickrisp_mesa_icd.json",
            "icd/kosmickrisp_mesa_icd.json",
            "/usr/local/share/vulkan/icd.d/kosmickrisp_mesa_icd.json",
            "/usr/local/share/vulkan/icd.d/kosmickrisp_mesa_icd.x86_64.json",
            "/usr/local/etc/vulkan/icd.d/kosmickrisp_mesa_icd.json",
            "/usr/local/etc/vulkan/icd.d/kosmickrisp_mesa_icd.x86_64.json",
            "/usr/local/share/vulkan/icd.d/MoltenVK_icd.json",
            "/usr/local/etc/vulkan/icd.d/MoltenVK_icd.json",
#endif
        };
        for (size_t i = 0; i < sizeof(icd_candidates) / sizeof(icd_candidates[0]); ++i) {
            if (access(icd_candidates[i], R_OK) == 0) {
                setenv("VK_DRIVER_FILES", icd_candidates[i], 0);
                setenv("VK_ICD_FILENAMES", icd_candidates[i], 0);
                break;
            }
        }
    }
#endif
    VkApplicationInfo app = {.sType=VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName="SacredFire native probe", .apiVersion=VK_API_VERSION_1_0};
#ifdef __APPLE__
    const char *inst_exts[] = { VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME, "VK_KHR_get_physical_device_properties2" };
    VkInstanceCreateInfo ici = {
        .sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .flags=VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR,
        .pApplicationInfo=&app,
        .enabledExtensionCount=2,
        .ppEnabledExtensionNames=inst_exts,
    };
#else
    VkInstanceCreateInfo ici = {.sType=VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo=&app};
#endif
    VkInstance instance; CHECK(vkCreateInstance(&ici, NULL, &instance));
    uint32_t count = 0; CHECK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    if (!count) { fprintf(stderr, "Vulkan: no physical devices\n"); vkDestroyInstance(instance, NULL); return 1; }
    VkPhysicalDevice *devices = calloc(count, sizeof(*devices));
    if (!devices) exit(1);
    CHECK(vkEnumeratePhysicalDevices(instance, &count, devices));
    VkPhysicalDevice physical = devices[0]; free(devices);
    VkPhysicalDeviceProperties properties; vkGetPhysicalDeviceProperties(physical, &properties);
    uint32_t nq = 0; vkGetPhysicalDeviceQueueFamilyProperties(physical, &nq, NULL);
    VkQueueFamilyProperties *families = calloc(nq, sizeof(*families));
    if (!families) exit(1);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &nq, families);
    uint32_t family = 0;
    while (family < nq && !(families[family].queueCount && (families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))) ++family;
    free(families);
    if (family == nq) { fprintf(stderr, "Vulkan: no graphics queue\n"); vkDestroyInstance(instance, NULL); return 1; }
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {.sType=VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex=family, .queueCount=1, .pQueuePriorities=&priority};
#ifdef __APPLE__
    /* Enable VK_KHR_portability_subset only if the ICD advertises it (MoltenVK does; KosmicKrisp does not). */
    int has_portability_subset = 0;
    uint32_t ext_count = 0;
    if (vkEnumerateDeviceExtensionProperties(physical, NULL, &ext_count, NULL) == VK_SUCCESS && ext_count > 0) {
        VkExtensionProperties *exts = calloc(ext_count, sizeof(*exts));
        if (exts && vkEnumerateDeviceExtensionProperties(physical, NULL, &ext_count, exts) == VK_SUCCESS) {
            for (uint32_t i = 0; i < ext_count; ++i) {
                if (!strcmp(exts[i].extensionName, "VK_KHR_portability_subset")) {
                    has_portability_subset = 1;
                    break;
                }
            }
        }
        free(exts);
    }
    const char *dev_exts[] = { "VK_KHR_portability_subset" };
    VkDeviceCreateInfo dci = {
        .sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount=1,
        .pQueueCreateInfos=&qci,
        .enabledExtensionCount=has_portability_subset ? 1u : 0u,
        .ppEnabledExtensionNames=has_portability_subset ? dev_exts : NULL,
    };
#else
    VkDeviceCreateInfo dci = {.sType=VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount=1, .pQueueCreateInfos=&qci};
#endif
    VkDevice device; CHECK(vkCreateDevice(physical, &dci, NULL, &device));
    VkQueue queue; vkGetDeviceQueue(device, family, 0, &queue);
    VkBufferCreateInfo bci = {.sType=VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size=4096, .usage=VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode=VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer buffer; CHECK(vkCreateBuffer(device, &bci, NULL, &buffer));
    VkMemoryRequirements requirements; vkGetBufferMemoryRequirements(device, buffer, &requirements);
    VkPhysicalDeviceMemoryProperties memory; vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    uint32_t type = 0, wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (type < memory.memoryTypeCount && !((requirements.memoryTypeBits & (1u << type)) && (memory.memoryTypes[type].propertyFlags & wanted) == wanted)) ++type;
    if (type == memory.memoryTypeCount) { fprintf(stderr, "Vulkan: no coherent host memory\n"); exit(1); }
    VkMemoryAllocateInfo mai = {.sType=VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize=requirements.size, .memoryTypeIndex=type};
    VkDeviceMemory allocation; CHECK(vkAllocateMemory(device, &mai, NULL, &allocation));
    CHECK(vkBindBufferMemory(device, buffer, allocation, 0));
    VkCommandPoolCreateInfo pci = {.sType=VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex=family};
    VkCommandPool pool; CHECK(vkCreateCommandPool(device, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool=pool, .level=VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount=1};
    VkCommandBuffer command; CHECK(vkAllocateCommandBuffers(device, &cai, &command));
    VkCommandBufferBeginInfo begin = {.sType=VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(command, &begin));
    vkCmdFillBuffer(command, buffer, 0, 4096, 0xb100db0e);
    VkMemoryBarrier barrier = {.sType=VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask=VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
    CHECK(vkEndCommandBuffer(command));
    VkSubmitInfo submit = {.sType=VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount=1, .pCommandBuffers=&command};
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE)); CHECK(vkQueueWaitIdle(queue));
    uint32_t *pixels; CHECK(vkMapMemory(device, allocation, 0, 4096, 0, (void **)&pixels));
    int ok = 1; for (int i=0; i<1024; ++i) if (pixels[i] != 0xb100db0e) ok = 0;
    vkUnmapMemory(device, allocation);
    printf("Vulkan: %s; command submission + 4096-byte readback %s\n", properties.deviceName, ok ? "PASS" : "FAIL");
    vkDestroyCommandPool(device, pool, NULL); vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, allocation, NULL); vkDestroyDevice(device, NULL); vkDestroyInstance(instance, NULL);
    return ok ? 0 : 1;
}
