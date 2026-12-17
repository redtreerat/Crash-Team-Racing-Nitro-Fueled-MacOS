/* What this phone's Vulkan driver and memory layout offer, against what the renderer requires
 * (vk_instance.cpp). One line per item: "ok|missing|note<TAB>text". */
#include <errno.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

typedef struct { char text[8192]; size_t used; } Report;
static void add(Report *r, const char *state, const char *format, const char *value) {
    if (r->used >= sizeof(r->text)) return;
    char line[512];
    snprintf(line, sizeof(line), format, value ? value : "");
    const int n = snprintf(r->text + r->used, sizeof(r->text) - r->used, "%s\t%s\n", state, line);
    if (n > 0) r->used += (size_t)n;
}
static void need(Report *r, int ok, const char *name) { add(r, ok ? "ok" : "missing", "%s", name); }

static void check_vulkan(Report *r) {
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance;
    if (vkCreateInstance(&info, NULL, &instance) != VK_SUCCESS) { add(r, "missing", "Vulkan driver%s", NULL); return; }
    uint32_t count = 1;
    VkPhysicalDevice device = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(instance, &count, &device);
    if (!count || !device) { add(r, "missing", "Vulkan GPU%s", NULL); vkDestroyInstance(instance, NULL); return; }
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(device, &p);
    char text[400];
    snprintf(text, sizeof(text), "%s, Vulkan %u.%u.%u", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion),
             VK_API_VERSION_MINOR(p.apiVersion), VK_API_VERSION_PATCH(p.apiVersion));
    add(r, "note", "GPU: %s", text);
    const int v13 = p.apiVersion >= VK_API_VERSION_1_3;
    need(r, v13, "Vulkan 1.3");
    vkEnumerateDeviceExtensionProperties(device, NULL, &count, NULL);
    VkExtensionProperties *ext = calloc(count ? count : 1, sizeof(*ext));
    if (ext) vkEnumerateDeviceExtensionProperties(device, NULL, &count, ext);
    static const char *const required[] = {"VK_KHR_swapchain", "VK_KHR_push_descriptor",
                                           "VK_EXT_vertex_attribute_divisor", "VK_EXT_robustness2"};
    int robustness = 0;
    for (size_t i = 0; i < sizeof(required) / sizeof(*required); ++i) {
        int found = 0;
        for (uint32_t e = 0; ext && e < count; ++e) found |= !strcmp(ext[e].extensionName, required[i]);
        need(r, found, required[i]);
        if (i == 3) robustness = found;
    }
    free(ext);
    if (v13) {
        VkPhysicalDeviceRobustness2FeaturesEXT rb = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT};
        VkPhysicalDeviceVulkan13Features f13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                .pNext = robustness ? &rb : NULL};
        VkPhysicalDeviceFeatures2 f = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &f13};
        vkGetPhysicalDeviceFeatures2(device, &f);
        need(r, rb.robustBufferAccess2, "Robust buffer access");
        need(r, rb.robustImageAccess2, "Robust image access");
        need(r, rb.nullDescriptor, "Null descriptors");
        need(r, f13.dynamicRendering && f13.synchronization2, "Dynamic rendering");
        need(r, f.features.textureCompressionBC, "BC compressed textures (the game's format)");
        if (!f.features.geometryShader) add(r, "note", "No geometry shaders: fur will not be drawn%s", NULL);
        if (!f.features.shaderInt64) add(r, "note", "No 64-bit shader integers: some effects may fail%s", NULL);
    }
    vkDestroyInstance(instance, NULL);
}

static void check_memory(Report *r) {
    /* The guest's address range (runtime_memory.c) and executable memory for the translator. */
    void *want = (void *)(uintptr_t)UINT64_C(0x4f00000000);
    void *p = mmap(want, 65536, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | 0x100000 /* FIXED_NOREPLACE */, -1, 0);
    need(r, p == want, "Address space for the PS4 memory map");
    if (p != MAP_FAILED) munmap(p, 65536);
    p = mmap(NULL, 65536, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    need(r, p != MAP_FAILED, "Memory for translated code");
    if (p != MAP_FAILED) munmap(p, 65536);
    const double gib = (double)sysconf(_SC_PHYS_PAGES) * (double)sysconf(_SC_PAGESIZE) / (1024.0 * 1024 * 1024);
    char text[32];
    snprintf(text, sizeof(text), "%.1f", gib);
    if (gib < 7.0) add(r, "note", "%s GB of RAM: the game needs more than most phones this size can spare", text);
    else add(r, "ok", "%s GB of RAM", text);
}

JNIEXPORT jstring JNICALL Java_io_github_redtreerat_ctrnf_DeviceCheck_nativeRun(JNIEnv *env, jclass cls) {
    (void)cls;
    Report *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    check_vulkan(r);
    check_memory(r);
    jstring text = (*env)->NewStringUTF(env, r->text);
    free(r);
    return text;
}
