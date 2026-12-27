// SPDX-FileCopyrightText: Copyright 2026 CTR-NitroFueled-MacOS
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native Apple MetalFX Frame Generation (MTLFXFrameInterpolator, macOS 26+) backend
// for Apple Silicon Macs (Objective-C++ with ARC).

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

#include "video_core/renderer_vulkan/vk_metalfx_framegen.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>

#include <vulkan/vulkan_metal.h>

#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

namespace {

constexpr u64 AlignUp(u64 value, u64 alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

MTLPixelFormat ToMetalColorFormat(vk::Format fmt) {
    switch (fmt) {
    case vk::Format::eB8G8R8A8Unorm:
    case vk::Format::eB8G8R8A8Srgb:
        return MTLPixelFormatBGRA8Unorm;
    case vk::Format::eR8G8B8A8Unorm:
    case vk::Format::eR8G8B8A8Srgb:
    default:
        return MTLPixelFormatRGBA8Unorm;
    }
}

/// Ref-counted shared Vulkan <-> Metal buffer. Held by shared_ptr inside Impl and inside
/// Scheduler::DeferOperation closures so live resizes or FrameGen toggles can never destroy
/// the VkBuffer/MTLBuffer while draw_scheduler or present_scheduler still reference it.
struct SharedBuffer {
    VkDevice vk_dev = VK_NULL_HANDLE;
    id<MTLHeap> shared_heap = nil;
    id<MTLBuffer> mtl_buf = nil;
    VkBuffer vk_buf = VK_NULL_HANDLE;
    VkDeviceMemory vk_mem = VK_NULL_HANDLE;
    void* mapped_ptr = nullptr;
    bool using_metal_heap = false;
    bool using_nocopy_host = false;

    ~SharedBuffer() {
        @autoreleasepool {
            mtl_buf = nil;
            shared_heap = nil;
            if (mapped_ptr && vk_dev && vk_mem) {
                VULKAN_HPP_DEFAULT_DISPATCHER.vkUnmapMemory(vk_dev, vk_mem);
                mapped_ptr = nullptr;
            }
            if (vk_dev && vk_buf) {
                VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroyBuffer(vk_dev, vk_buf, nullptr);
                vk_buf = VK_NULL_HANDLE;
            }
            if (vk_dev && vk_mem) {
                VULKAN_HPP_DEFAULT_DISPATCHER.vkFreeMemory(vk_dev, vk_mem, nullptr);
                vk_mem = VK_NULL_HANDLE;
            }
        }
    }
};

struct PendingSlot {
    bool valid = false;
    u64 generation = 0;
    u32 width = 0;
    u32 height = 0;
    float jitter_x = 0.0f;
    float jitter_y = 0.0f;
    float delta_time_s = 1.0f / 60.0f;
    float near_plane = 16.0f;
    float far_plane = 150000.0f;
    float fov_degrees = 73.74f;
    float aspect_ratio = 16.0f / 9.0f;
    bool has_hudless = false;
    bool has_vectors = false;
    bool depth_reversed = true;
    bool reset = false;
};

} // namespace

struct MetalFxFrameGen::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    bool supported = false;

    // Guards Configure(), Reset(), ExecuteOnPresent(), RecordUploadOutput(), DiscardSlot().
    // Steady-state RecordInputs() does NOT lock state_mutex; it validates immutable config fields
    // (only mutated by the draw thread itself while holding state_mutex).
    std::mutex state_mutex;

    u32 width = 0;
    u32 height = 0;
    u32 slot_count = 0;
    vk::Format vk_format = vk::Format::eUndefined;
    bool configured = false;
    bool has_vector_slots = false;
    bool using_linear_inputs = false;
    u64 generation = 0;

    // Stored as id so this compiles cleanly on any deployment target with @available guards.
    id interpolator = nil;

    // Per-slot input textures (linear views over shared->mtl_buf, or private fallback).
    std::array<id<MTLTexture>, kMaxSlots> color_tex{};
    std::array<id<MTLTexture>, kMaxSlots> ui_tex{};
    std::array<id<MTLTexture>, kMaxSlots> depth_tex{};
    std::array<id<MTLTexture>, kMaxSlots> motion_tex{};

    // Shared flat zeroed depth/motion textures for optical-flow-only frames.
    id<MTLTexture> flat_depth_tex = nil;
    id<MTLTexture> flat_motion_tex = nil;

    // PresentThread-exclusive private textures: previous frame color history & interpolated output.
    id<MTLTexture> prev_color_tex = nil;
    id<MTLTexture> output_tex = nil;
    bool has_prev_color = false;
    bool flat_textures_uploaded = false;

    // Ref-counted shared transfer buffer (Vulkan <-> Metal).
    std::shared_ptr<SharedBuffer> shared;

    // Buffer layout (all planes are 4 bytes/pixel: BGRA8/RGBA8, R32F, RG16F).
    u32 row_bytes = 0;
    u64 plane_bytes = 0;
    std::array<u64, kMaxSlots> color_offset{};
    std::array<u64, kMaxSlots> ui_offset{};
    std::array<u64, kMaxSlots> depth_offset{};
    std::array<u64, kMaxSlots> motion_offset{};
    u64 flat_depth_offset = 0;
    u64 flat_motion_offset = 0;
    u64 output_offset = 0;
    u64 total_bytes = 0;

    // Per-slot metadata handoff (owned by Liverpool while slot is out of free_queue, read by
    // PresentThread when presenting that Frame).
    std::array<PendingSlot, kMaxSlots> pending{};

    // Latest completed output snapshot for RecordUploadOutput() (PresentThread-only).
    std::shared_ptr<SharedBuffer> output_ready_buf;
    u64 output_ready_offset = 0;
    u32 output_ready_row_bytes = 0;
    u32 output_ready_width = 0;
    u32 output_ready_height = 0;

    // Optional GPU-to-GPU handoff (BB_METALFX_GPU_SYNC=1 and VK_EXT_metal_objects): one
    // MTLSharedEvent imported as a Vulkan timeline semaphore. Metal signals it when an
    // interpolated frame is in the shared buffer; the generated present's Vulkan submission
    // waits on that and signals it again once its copy has read the frame, and the next Metal
    // command buffer waits on that before overwriting the output. The PresentThread no longer
    // blocks on MetalFX with waitUntilCompleted.
    id<MTLSharedEvent> event = nil;
    VkSemaphore event_sema = VK_NULL_HANDLE;
    u64 event_value = 0;                // last value handed out (PresentThread)
    u64 last_metal_value = 0;           // last value a Metal command buffer signals
    u64 last_upload_value = 0;          // Vulkan's signal after the last upload, 0 when none
    u64 output_ready_metal_value = 0;   // Metal's signal for output_ready_buf, 0 when synced
    bool upload_sync_pending = false;   // RecordUploadOutput used GPU sync; TakeUploadSync owes
    u64 upload_sync_wait = 0;
    u64 upload_sync_signal = 0;
    // Metal value after which each slot's input planes are no longer read (Liverpool reads).
    std::array<std::atomic<u64>, kMaxSlots> slot_metal_value{};
    std::shared_ptr<std::atomic<bool>> gpu_sync_failed =
        std::make_shared<std::atomic<bool>>(false);

    bool CanGpuSync(const SharedBuffer& sb) const {
        return event && event_sema && !gpu_sync_failed->load(std::memory_order_acquire) &&
               (sb.using_metal_heap || sb.using_nocopy_host);
    }

    void CreateGpuSync(const Instance& instance) {
        const char* env = std::getenv("BB_METALFX_GPU_SYNC");
        if (!env || env[0] != '1' || !instance.IsMetalObjectsSupported() || !device) {
            return;
        }
        id<MTLSharedEvent> ev = [device newSharedEvent];
        if (!ev) {
            return;
        }
        VkSemaphoreTypeCreateInfo type_ci{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
        type_ci.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
        type_ci.initialValue = 0;
        VkImportMetalSharedEventInfoEXT import_ci{
            VK_STRUCTURE_TYPE_IMPORT_METAL_SHARED_EVENT_INFO_EXT};
        import_ci.pNext = &type_ci;
        import_ci.mtlSharedEvent = ev;
        VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        sci.pNext = &import_ci;
        VkSemaphore sema = VK_NULL_HANDLE;
        if (VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateSemaphore(instance.GetDevice(), &sci, nullptr,
                                                            &sema) != VK_SUCCESS) {
            return;
        }
        event = ev;
        event_sema = sema;
        std::printf("MetalFX FrameGen: GPU-to-GPU sync enabled (MTLSharedEvent timeline "
                    "semaphore)\n");
        std::fflush(stdout);
    }

    // Blocks until the event reaches `value` (2 s cap: a lost signal must not hang the game).
    void WaitEvent(u64 value) const {
        if (event && value && event.signaledValue < value) {
            if (![event waitUntilSignaledValue:value timeoutMS:2000]) {
                std::printf("MetalFX FrameGen: timed out waiting for GPU sync value %llu\n",
                            static_cast<unsigned long long>(value));
                std::fflush(stdout);
            }
        }
    }

    void ReleaseResourcesLocked() {
        // Metal may still be reading or writing the shared buffer from a GPU-synced frame.
        // Wait only for Metal's own signal: callers hold Scheduler::submit_mutex, and a value
        // a Vulkan submission signals could be stuck behind that lock.
        WaitEvent(last_metal_value);
        last_upload_value = 0;
        output_ready_metal_value = 0;
        upload_sync_pending = false;
        ++generation;
        interpolator = nil;
        for (u32 i = 0; i < kMaxSlots; ++i) {
            color_tex[i] = nil;
            ui_tex[i] = nil;
            depth_tex[i] = nil;
            motion_tex[i] = nil;
            pending[i].valid = false;
        }
        flat_depth_tex = nil;
        flat_motion_tex = nil;
        prev_color_tex = nil;
        output_tex = nil;
        has_prev_color = false;
        flat_textures_uploaded = false;
        shared.reset();
        output_ready_buf.reset();
        output_ready_width = 0;
        output_ready_height = 0;
        configured = false;
        has_vector_slots = false;
        using_linear_inputs = false;
        width = 0;
        height = 0;
        slot_count = 0;
        vk_format = vk::Format::eUndefined;
    }

    std::shared_ptr<SharedBuffer> AllocateSharedBuffer(const Instance& instance, std::string& err) {
        const VkDevice vk_dev = instance.GetDevice();
        const auto& d = VULKAN_HPP_DEFAULT_DISPATCHER;

        auto sb = std::make_shared<SharedBuffer>();
        sb->vk_dev = vk_dev;

        // Path 1: Zero-copy MTLHeap import via VK_EXT_external_memory_metal (KosmicKrisp)
        if (instance.IsExternalMemoryMetalSupported()) {
            auto getProps = reinterpret_cast<PFN_vkGetMemoryMetalHandlePropertiesEXT>(
                d.vkGetDeviceProcAddr(vk_dev, "vkGetMemoryMetalHandlePropertiesEXT"));
            if (getProps) {
                MTLHeapDescriptor* hd = [[MTLHeapDescriptor alloc] init];
                hd.size = total_bytes;
                hd.storageMode = MTLStorageModeShared;
                hd.type = MTLHeapTypePlacement;
                id<MTLHeap> heap = [device newHeapWithDescriptor:hd];
                id<MTLBuffer> buf =
                    heap ? [heap newBufferWithLength:total_bytes
                                             options:MTLResourceStorageModeShared
                                              offset:0]
                         : nil;
                if (heap && buf) {
                    VkExternalMemoryBufferCreateInfo embci{
                        VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
                    embci.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_MTLHEAP_BIT_EXT;

                    VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
                    bci.pNext = &embci;
                    bci.size = total_bytes;
                    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

                    VkBuffer tmp_buf = VK_NULL_HANDLE;
                    if (d.vkCreateBuffer(vk_dev, &bci, nullptr, &tmp_buf) == VK_SUCCESS) {
                        VkMemoryRequirements mreq{};
                        d.vkGetBufferMemoryRequirements(vk_dev, tmp_buf, &mreq);

                        VkMemoryMetalHandlePropertiesEXT hp{
                            VK_STRUCTURE_TYPE_MEMORY_METAL_HANDLE_PROPERTIES_EXT};
                        if (getProps(vk_dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_MTLHEAP_BIT_EXT,
                                     (__bridge void*)heap, &hp) == VK_SUCCESS) {
                            const u32 valid_bits = mreq.memoryTypeBits & hp.memoryTypeBits;
                            if (valid_bits != 0) {
                                VkImportMemoryMetalHandleInfoEXT imp{
                                    VK_STRUCTURE_TYPE_IMPORT_MEMORY_METAL_HANDLE_INFO_EXT};
                                imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_MTLHEAP_BIT_EXT;
                                imp.handle = (__bridge void*)heap;

                                VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
                                mai.pNext = &imp;
                                mai.allocationSize = total_bytes;
                                mai.memoryTypeIndex = static_cast<u32>(__builtin_ctz(valid_bits));

                                VkDeviceMemory tmp_mem = VK_NULL_HANDLE;
                                if (d.vkAllocateMemory(vk_dev, &mai, nullptr, &tmp_mem) ==
                                    VK_SUCCESS) {
                                    if (d.vkBindBufferMemory(vk_dev, tmp_buf, tmp_mem, 0) ==
                                        VK_SUCCESS) {
                                        sb->shared_heap = heap;
                                        sb->mtl_buf = buf;
                                        sb->vk_buf = tmp_buf;
                                        sb->vk_mem = tmp_mem;
                                        sb->using_metal_heap = true;
                                        return sb;
                                    }
                                    d.vkFreeMemory(vk_dev, tmp_mem, nullptr);
                                }
                            }
                        }
                        d.vkDestroyBuffer(vk_dev, tmp_buf, nullptr);
                    }
                }
            }
        }

        // Path 2: Host-visible coherent VkBuffer + unified memory Metal buffer fallback
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = total_bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (d.vkCreateBuffer(vk_dev, &bci, nullptr, &sb->vk_buf) != VK_SUCCESS) {
            err = "vkCreateBuffer failed for MetalFX FrameGen staging buffer";
            return nullptr;
        }

        VkMemoryRequirements mreq{};
        d.vkGetBufferMemoryRequirements(vk_dev, sb->vk_buf, &mreq);
        const auto& mem_props = instance.GetMemoryProperties();
        const vk::MemoryPropertyFlags wanted = vk::MemoryPropertyFlagBits::eHostVisible |
                                               vk::MemoryPropertyFlagBits::eHostCoherent;
        u32 type_index = ~0u;
        for (u32 i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((mreq.memoryTypeBits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & wanted) == wanted) {
                type_index = i;
                break;
            }
        }
        if (type_index == ~0u) {
            err = "no host-visible coherent memory type for MetalFX FrameGen";
            return nullptr;
        }

        const u64 alloc_size = AlignUp(std::max<u64>(mreq.size, total_bytes), 4096ull);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = alloc_size;
        mai.memoryTypeIndex = type_index;
        if (d.vkAllocateMemory(vk_dev, &mai, nullptr, &sb->vk_mem) != VK_SUCCESS ||
            d.vkBindBufferMemory(vk_dev, sb->vk_buf, sb->vk_mem, 0) != VK_SUCCESS ||
            d.vkMapMemory(vk_dev, sb->vk_mem, 0, alloc_size, 0, &sb->mapped_ptr) != VK_SUCCESS) {
            err = "failed to allocate/map MetalFX FrameGen staging memory";
            return nullptr;
        }

        if ((reinterpret_cast<uintptr_t>(sb->mapped_ptr) & 4095u) == 0) {
            sb->mtl_buf = [device newBufferWithBytesNoCopy:sb->mapped_ptr
                                                   length:alloc_size
                                                  options:MTLResourceStorageModeShared
                                              deallocator:nil];
            if (sb->mtl_buf) {
                sb->using_nocopy_host = true;
                return sb;
            }
        }
        sb->mtl_buf = [device newBufferWithLength:alloc_size options:MTLResourceStorageModeShared];
        if (!sb->mtl_buf) {
            err = "MTLDevice newBufferWithLength failed for MetalFX FrameGen";
            return nullptr;
        }
        return sb;
    }

    bool ConfigureLocked(const Instance& instance, u32 w, u32 h, vk::Format fmt, u32 slots_needed,
                         bool need_vectors, std::string& err) {
        if (!supported) {
            err = "MetalFX Frame Generation requires macOS 26+ on Apple Silicon";
            return false;
        }

        if (@available(macOS 26.0, *)) {
            ReleaseResourcesLocked();

            const u32 alloc_slots = std::clamp(std::max(slots_needed, 4u), 1u, kMaxSlots);
            const MTLPixelFormat color_fmt = ToMetalColorFormat(fmt);

            MTLFXFrameInterpolatorDescriptor* desc = [[MTLFXFrameInterpolatorDescriptor alloc] init];
            desc.colorTextureFormat = color_fmt;
            desc.outputTextureFormat = color_fmt;
            desc.depthTextureFormat = MTLPixelFormatR32Float;
            desc.motionTextureFormat = MTLPixelFormatRG16Float;
            desc.uiTextureFormat = color_fmt;
            desc.inputWidth = w;
            desc.inputHeight = h;
            desc.outputWidth = w;
            desc.outputHeight = h;

            id<MTLFXFrameInterpolator> interp = [desc newFrameInterpolatorWithDevice:device];
            if (!interp) {
                err = "newFrameInterpolatorWithDevice returned nil";
                return false;
            }
            interpolator = interp;

            const u64 color_align = std::max<u64>(
                256ull, [device minimumLinearTextureAlignmentForPixelFormat:color_fmt]);
            const u64 depth_align = std::max<u64>(
                256ull, [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatR32Float]);
            const u64 motion_align = std::max<u64>(
                256ull,
                [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatRG16Float]);
            const u64 row_align = std::max({color_align, depth_align, motion_align});

            row_bytes = static_cast<u32>(AlignUp(u64(w) * 4ull, row_align));
            plane_bytes = AlignUp(u64(row_bytes) * u64(h), 4096ull);

            u64 offset = 0;
            for (u32 i = 0; i < alloc_slots; ++i) {
                color_offset[i] = offset;
                offset += plane_bytes;
            }
            for (u32 i = 0; i < alloc_slots; ++i) {
                ui_offset[i] = offset;
                offset += plane_bytes;
            }
            flat_depth_offset = offset;
            offset += plane_bytes;
            flat_motion_offset = offset;
            offset += plane_bytes;
            if (need_vectors) {
                for (u32 i = 0; i < alloc_slots; ++i) {
                    depth_offset[i] = offset;
                    offset += plane_bytes;
                    motion_offset[i] = offset;
                    offset += plane_bytes;
                }
            }
            output_offset = offset;
            offset += plane_bytes;
            total_bytes = AlignUp(offset, 4096ull);

            shared = AllocateSharedBuffer(instance, err);
            if (!shared) {
                ReleaseResourcesLocked();
                return false;
            }

            // Zero the shared buffer once so flat depth (0.0 = far under reverse-Z) and
            // flat motion (0, 0) stay cleanly initialized for optical-flow-only frames.
            if (shared->mtl_buf.contents) {
                std::memset(shared->mtl_buf.contents, 0, static_cast<size_t>(total_bytes));
            }
            if (shared->mapped_ptr && !shared->using_nocopy_host && !shared->using_metal_heap) {
                std::memset(shared->mapped_ptr, 0, static_cast<size_t>(total_bytes));
            }

            // Private output and previous-color history textures (PresentThread-exclusive).
            MTLTextureDescriptor* out_td =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:color_fmt
                                                                   width:w
                                                                  height:h
                                                               mipmapped:NO];
            out_td.storageMode = MTLStorageModePrivate;
            out_td.usage = interp.outputTextureUsage | MTLTextureUsageShaderRead |
                           MTLTextureUsageRenderTarget;
            output_tex = [device newTextureWithDescriptor:out_td];

            MTLTextureDescriptor* prev_td =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:color_fmt
                                                                   width:w
                                                                  height:h
                                                               mipmapped:NO];
            prev_td.storageMode = MTLStorageModePrivate;
            prev_td.usage = interp.colorTextureUsage | MTLTextureUsageShaderRead;
            prev_color_tex = [device newTextureWithDescriptor:prev_td];

            if (!output_tex || !prev_color_tex) {
                err = "failed to allocate private MetalFX FrameGen output/history textures";
                ReleaseResourcesLocked();
                return false;
            }

            const bool can_linear =
                ((interp.colorTextureUsage & ~MTLTextureUsageShaderRead) == 0) &&
                ((interp.depthTextureUsage & ~MTLTextureUsageShaderRead) == 0) &&
                ((interp.motionTextureUsage & ~MTLTextureUsageShaderRead) == 0) &&
                ((interp.uiTextureUsage & ~MTLTextureUsageShaderRead) == 0);

            auto make_linear_tex = [&](MTLPixelFormat pf, u64 off) -> id<MTLTexture> {
                MTLTextureDescriptor* td =
                    [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                       width:w
                                                                      height:h
                                                                   mipmapped:NO];
                td.storageMode = MTLStorageModeShared;
                td.usage = MTLTextureUsageShaderRead;
                return [shared->mtl_buf newTextureWithDescriptor:td offset:off bytesPerRow:row_bytes];
            };

            if (can_linear) {
                bool ok = true;
                for (u32 i = 0; i < alloc_slots; ++i) {
                    color_tex[i] = make_linear_tex(color_fmt, color_offset[i]);
                    ui_tex[i] = make_linear_tex(color_fmt, ui_offset[i]);
                    ok = ok && color_tex[i] && ui_tex[i];
                    if (need_vectors) {
                        depth_tex[i] = make_linear_tex(MTLPixelFormatR32Float, depth_offset[i]);
                        motion_tex[i] = make_linear_tex(MTLPixelFormatRG16Float, motion_offset[i]);
                        ok = ok && depth_tex[i] && motion_tex[i];
                    }
                }
                flat_depth_tex = make_linear_tex(MTLPixelFormatR32Float, flat_depth_offset);
                flat_motion_tex = make_linear_tex(MTLPixelFormatRG16Float, flat_motion_offset);
                ok = ok && flat_depth_tex && flat_motion_tex;
                if (ok) {
                    using_linear_inputs = true;
                } else {
                    for (u32 i = 0; i < alloc_slots; ++i) {
                        color_tex[i] = ui_tex[i] = depth_tex[i] = motion_tex[i] = nil;
                    }
                    flat_depth_tex = flat_motion_tex = nil;
                }
            }

            if (!using_linear_inputs) {
                auto make_private_tex = [&](MTLPixelFormat pf, MTLTextureUsage usage) {
                    MTLTextureDescriptor* td =
                        [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                           width:w
                                                                          height:h
                                                                       mipmapped:NO];
                    td.storageMode = MTLStorageModePrivate;
                    td.usage = usage | MTLTextureUsageShaderRead;
                    return [device newTextureWithDescriptor:td];
                };
                bool ok = true;
                for (u32 i = 0; i < alloc_slots; ++i) {
                    color_tex[i] = make_private_tex(color_fmt, interp.colorTextureUsage);
                    ui_tex[i] = make_private_tex(color_fmt, interp.uiTextureUsage);
                    ok = ok && color_tex[i] && ui_tex[i];
                    if (need_vectors) {
                        depth_tex[i] = make_private_tex(MTLPixelFormatR32Float,
                                                        interp.depthTextureUsage);
                        motion_tex[i] = make_private_tex(MTLPixelFormatRG16Float,
                                                         interp.motionTextureUsage);
                        ok = ok && depth_tex[i] && motion_tex[i];
                    }
                }
                flat_depth_tex = make_private_tex(MTLPixelFormatR32Float, interp.depthTextureUsage);
                flat_motion_tex =
                    make_private_tex(MTLPixelFormatRG16Float, interp.motionTextureUsage);
                ok = ok && flat_depth_tex && flat_motion_tex;
                if (!ok) {
                    err = "failed to allocate private MetalFX FrameGen input textures";
                    ReleaseResourcesLocked();
                    return false;
                }
            }

            width = w;
            height = h;
            slot_count = alloc_slots;
            vk_format = fmt;
            has_vector_slots = need_vectors;
            configured = true;
            has_prev_color = false;

            std::printf("FrameGen: Apple MetalFX %ux%u async (%u slots, %s, %s, %.1f MB)\n", w, h,
                        alloc_slots,
                        shared->using_metal_heap    ? "zero-copy MTLHeap"
                        : shared->using_nocopy_host ? "zero-copy unified host"
                                                    : "staged fallback",
                        using_linear_inputs ? "direct linear inputs" : "blitted inputs",
                        double(total_bytes) / (1024.0 * 1024.0));
            std::fflush(stdout);
            return true;
        }
        err = "MetalFX Frame Generation requires macOS 26+";
        return false;
    }
};

MetalFxFrameGen::MetalFxFrameGen(const Instance& instance_)
    : instance{instance_}, impl{std::make_unique<Impl>()} {
    @autoreleasepool {
        impl->device = MTLCreateSystemDefaultDevice();
        if (impl->device) {
            impl->queue = [impl->device newCommandQueue];
            if (@available(macOS 26.0, *)) {
                impl->supported =
                    [MTLFXFrameInterpolatorDescriptor supportsDevice:impl->device] != NO;
            }
            if (impl->supported && impl->queue) {
                impl->CreateGpuSync(instance);
            }
        }
    }
}

MetalFxFrameGen::~MetalFxFrameGen() {
    @autoreleasepool {
        if (impl) {
            std::scoped_lock metal_lock{Scheduler::submit_mutex};
            std::scoped_lock lk{impl->state_mutex};
            impl->ReleaseResourcesLocked();
            if (impl->event_sema) {
                VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroySemaphore(instance.GetDevice(),
                                                                 impl->event_sema, nullptr);
                impl->event_sema = VK_NULL_HANDLE;
            }
            impl->event = nil;
        }
    }
}

bool MetalFxFrameGen::IsSupported() const {
    return impl && impl->supported && impl->queue != nil;
}

void MetalFxFrameGen::Reset() {
    @autoreleasepool {
        if (impl) {
            std::scoped_lock metal_lock{Scheduler::submit_mutex};
            std::scoped_lock lk{impl->state_mutex};
            impl->ReleaseResourcesLocked();
        }
    }
}

void MetalFxFrameGen::DiscardSlot(u32 slot) {
    if (!impl || slot >= kMaxSlots) {
        return;
    }
    std::scoped_lock lk{impl->state_mutex};
    impl->pending[slot].valid = false;
    impl->has_prev_color = false;
}

bool MetalFxFrameGen::RecordInputs(Scheduler& draw_scheduler, u32 slot, const Params& params,
                                   std::string& problem) {
    @autoreleasepool {
        if (!IsSupported()) {
            problem = "Apple MetalFX Frame Generation is not supported on this macOS / GPU";
            return false;
        }
        if (!params.color_image || params.width == 0 || params.height == 0 || slot >= kMaxSlots) {
            problem = "invalid MetalFX FrameGen inputs";
            return false;
        }

        const bool has_hudless = bool(params.hudless_image);
        const bool has_vectors =
            params.has_vectors && bool(params.depth_image) && bool(params.motion_image);

        // Fast check without locking state_mutex on steady-state frames: only Liverpool mutates
        // configured/width/height/vk_format/slot_count/has_vector_slots (under state_mutex).
        const bool need_config =
            !impl->configured || impl->width != params.width || impl->height != params.height ||
            impl->vk_format != params.color_format || slot >= impl->slot_count ||
            (has_vectors && !impl->has_vector_slots);
        if (need_config) {
            draw_scheduler.Finish();
            {
                std::scoped_lock metal_lock{Scheduler::submit_mutex};
                std::scoped_lock lk{impl->state_mutex};
                if (!impl->ConfigureLocked(instance, params.width, params.height,
                                           params.color_format, slot + 1,
                                           has_vectors || impl->has_vector_slots, problem)) {
                    return false;
                }
            }
            // Begin a fresh command buffer AFTER ConfigureLocked() imports the external MTLHeap
            // so Metal 4's command buffer residency snapshot includes dst_vk_buf.
            draw_scheduler.Flush();
        }

        // With GPU sync, Metal may still be reading this slot's planes from the last time it
        // was used. With a few slots in rotation it has long finished, so this rarely waits.
        impl->WaitEvent(impl->slot_metal_value[slot].load(std::memory_order_acquire));

        const std::shared_ptr<SharedBuffer> buf = impl->shared;
        const VkBuffer dst_vk_buf = buf->vk_buf;
        const u32 row_texels = impl->row_bytes / 4u;
        const u32 w = params.width;
        const u32 h = params.height;
        const u64 c_off = impl->color_offset[slot];
        const u64 u_off = impl->ui_offset[slot];
        const u64 d_off = has_vectors ? impl->depth_offset[slot] : 0;
        const u64 m_off = has_vectors ? impl->motion_offset[slot] : 0;
        const vk::Image scene_src = has_hudless ? params.hudless_image : params.color_image;
        const vk::Image ui_src = has_hudless ? params.color_image : vk::Image{};
        const vk::Image depth_src = has_vectors ? params.depth_image : vk::Image{};
        const vk::Image motion_src = has_vectors ? params.motion_image : vk::Image{};

        // Stage 1: Queue non-blocking GPU copies onto draw_scheduler's recording stream.
        // Zero SyncRecording(), zero draw_scheduler.Finish(), zero Metal waits!
        draw_scheduler.EndRendering();
        draw_scheduler.Record([dst_vk_buf, row_texels, w, h, c_off, u_off, d_off, m_off, scene_src,
                               ui_src, depth_src, motion_src](vk::CommandBuffer cmdbuf) {
            auto make_barrier = [](vk::Image img, vk::ImageLayout old_l, vk::ImageLayout new_l,
                                   vk::PipelineStageFlags2 src_s, vk::AccessFlags2 src_a,
                                   vk::PipelineStageFlags2 dst_s, vk::AccessFlags2 dst_a) {
                return vk::ImageMemoryBarrier2{
                    .srcStageMask = src_s,
                    .srcAccessMask = src_a,
                    .dstStageMask = dst_s,
                    .dstAccessMask = dst_a,
                    .oldLayout = old_l,
                    .newLayout = new_l,
                    .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                    .image = img,
                    .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
                };
            };

            std::array<vk::ImageMemoryBarrier2, 4> pre{};
            std::array<vk::ImageMemoryBarrier2, 4> post{};
            u32 count = 0;

            auto add_src = [&](vk::Image img) {
                pre[count] = make_barrier(img, vk::ImageLayout::eGeneral,
                                          vk::ImageLayout::eTransferSrcOptimal,
                                          vk::PipelineStageFlagBits2::eAllCommands,
                                          vk::AccessFlagBits2::eMemoryWrite,
                                          vk::PipelineStageFlagBits2::eTransfer,
                                          vk::AccessFlagBits2::eTransferRead);
                post[count] = make_barrier(img, vk::ImageLayout::eTransferSrcOptimal,
                                           vk::ImageLayout::eGeneral,
                                           vk::PipelineStageFlagBits2::eTransfer,
                                           vk::AccessFlagBits2::eTransferRead,
                                           vk::PipelineStageFlagBits2::eAllCommands,
                                           vk::AccessFlagBits2::eMemoryRead |
                                               vk::AccessFlagBits2::eMemoryWrite);
                ++count;
            };

            add_src(scene_src);
            if (ui_src) {
                add_src(ui_src);
            }
            if (depth_src) {
                add_src(depth_src);
            }
            if (motion_src) {
                add_src(motion_src);
            }

            cmdbuf.pipelineBarrier2(
                {.imageMemoryBarrierCount = count, .pImageMemoryBarriers = pre.data()});

            auto copy_plane = [&](vk::Image img, u64 off) {
                const vk::BufferImageCopy region{
                    .bufferOffset = off,
                    .bufferRowLength = row_texels,
                    .bufferImageHeight = h,
                    .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {w, h, 1},
                };
                cmdbuf.copyImageToBuffer(img, vk::ImageLayout::eTransferSrcOptimal,
                                         vk::Buffer(dst_vk_buf), region);
            };

            copy_plane(scene_src, c_off);
            if (ui_src) {
                copy_plane(ui_src, u_off);
            }
            if (depth_src) {
                copy_plane(depth_src, d_off);
            }
            if (motion_src) {
                copy_plane(motion_src, m_off);
            }

            cmdbuf.pipelineBarrier2(
                {.imageMemoryBarrierCount = count, .pImageMemoryBarriers = post.data()});
        });

        // Keep SharedBuffer alive until this draw_scheduler tick finishes on GPU (+ Metal 4 cooldown).
        draw_scheduler.DeferOperation([buf] {});

        PendingSlot& ps = impl->pending[slot];
        ps.valid = true;
        ps.generation = impl->generation;
        ps.width = params.width;
        ps.height = params.height;
        ps.jitter_x = params.jitter_x;
        ps.jitter_y = params.jitter_y;
        ps.delta_time_s = params.delta_time_s;
        ps.near_plane = params.near_plane;
        ps.far_plane = params.far_plane;
        ps.fov_degrees = params.fov_degrees;
        ps.aspect_ratio = params.aspect_ratio;
        ps.has_hudless = has_hudless;
        ps.has_vectors = has_vectors;
        ps.depth_reversed = params.depth_reversed;
        ps.reset = params.reset;
        return true;
    }
}

bool MetalFxFrameGen::ExecuteOnPresent(u32 slot, bool produce_output, std::string& problem) {
    @autoreleasepool {
        if (!impl || slot >= kMaxSlots) {
            return false;
        }
        // Global lock order: Scheduler::submit_mutex -> impl->state_mutex (matching
        // PresentGenerated / DiscardSlot). Holding submit_mutex across Metal command encoding
        // and commit prevents Apple AGX/IOGPU from racing on IOGPUResourceListReset with
        // KosmicKrisp's RecorderThread/Liverpool, while releasing it before [mcb waitUntilCompleted]
        // keeps Vulkan recording running in parallel on CPU.
        std::unique_lock state_lk{impl->state_mutex, std::defer_lock};
        PendingSlot p{};
        std::shared_ptr<SharedBuffer> sb;
        bool will_emit = false;
        id<MTLCommandBuffer> mcb = nil;
        bool gpu_sync = false;
        u64 metal_done_value = 0;

        {
            std::scoped_lock metal_encode_lock{Scheduler::submit_mutex};
            state_lk.lock();

            p = impl->pending[slot];
            impl->pending[slot].valid = false;
            impl->output_ready_buf.reset();
            impl->output_ready_width = 0;
            impl->output_ready_height = 0;
            impl->output_ready_metal_value = 0;

            if (!impl->configured || !impl->shared || !p.valid ||
                p.generation != impl->generation) {
                return false;
            }

            const bool effective_reset = p.reset || !impl->has_prev_color;
            // If the overlay menu is open (produce_output == false) and this wasn't already a
            // reset, skip MetalFX GPU work and mark history stale so resuming cleanly resets.
            if (!produce_output && !effective_reset) {
                impl->has_prev_color = false;
                return false;
            }

            sb = impl->shared;
            if (!sb->using_metal_heap && !sb->using_nocopy_host && sb->mapped_ptr) {
                auto* dst = static_cast<u8*>(sb->mtl_buf.contents);
                const auto* src = static_cast<const u8*>(sb->mapped_ptr);
                const size_t bytes = static_cast<size_t>(impl->plane_bytes);
                std::memcpy(dst + impl->color_offset[slot], src + impl->color_offset[slot], bytes);
                if (p.has_hudless) {
                    std::memcpy(dst + impl->ui_offset[slot], src + impl->ui_offset[slot], bytes);
                }
                if (p.has_vectors) {
                    std::memcpy(dst + impl->depth_offset[slot], src + impl->depth_offset[slot],
                                bytes);
                    std::memcpy(dst + impl->motion_offset[slot], src + impl->motion_offset[slot],
                                bytes);
                }
            }

            will_emit = produce_output && !effective_reset;
            gpu_sync = impl->CanGpuSync(*sb);

            if (@available(macOS 26.0, *)) {
                mcb = [impl->queue commandBuffer];
                if (!mcb) {
                    problem = "failed to create Metal command buffer for FrameGen";
                    return false;
                }
                if (gpu_sync && impl->last_upload_value) {
                    // The output slice must not be overwritten before the last generated
                    // present has copied it out.
                    [mcb encodeWaitForEvent:impl->event value:impl->last_upload_value];
                    impl->last_upload_value = 0;
                }

            if (!impl->using_linear_inputs) {
                id<MTLBlitCommandEncoder> blit = [mcb blitCommandEncoder];
                auto upload = [&](u64 off, id<MTLTexture> dst) {
                    [blit copyFromBuffer:sb->mtl_buf
                               sourceOffset:off
                          sourceBytesPerRow:impl->row_bytes
                        sourceBytesPerImage:impl->plane_bytes
                                 sourceSize:MTLSizeMake(p.width, p.height, 1)
                                  toTexture:dst
                           destinationSlice:0
                           destinationLevel:0
                          destinationOrigin:MTLOriginMake(0, 0, 0)];
                };
                upload(impl->color_offset[slot], impl->color_tex[slot]);
                if (p.has_hudless) {
                    upload(impl->ui_offset[slot], impl->ui_tex[slot]);
                }
                if (p.has_vectors) {
                    upload(impl->depth_offset[slot], impl->depth_tex[slot]);
                    upload(impl->motion_offset[slot], impl->motion_tex[slot]);
                } else if (!impl->flat_textures_uploaded) {
                    upload(impl->flat_depth_offset, impl->flat_depth_tex);
                    upload(impl->flat_motion_offset, impl->flat_motion_tex);
                    impl->flat_textures_uploaded = true;
                }
                [blit endEncoding];
            }

            id<MTLFXFrameInterpolator> interp =
                static_cast<id<MTLFXFrameInterpolator>>(impl->interpolator);
            interp.colorTexture = impl->color_tex[slot];
            interp.prevColorTexture =
                effective_reset ? impl->color_tex[slot] : impl->prev_color_tex;
            interp.depthTexture = p.has_vectors ? impl->depth_tex[slot] : impl->flat_depth_tex;
            interp.motionTexture = p.has_vectors ? impl->motion_tex[slot] : impl->flat_motion_tex;
            interp.uiTexture = p.has_hudless ? impl->ui_tex[slot] : nil;
            interp.uiTextureComposited = p.has_hudless ? YES : NO;
            interp.outputTexture = impl->output_tex;
            interp.deltaTime = std::clamp(p.delta_time_s, 0.001f, 0.1f);
            interp.nearPlane = p.near_plane;
            interp.farPlane = p.far_plane;
            interp.fieldOfView = p.fov_degrees;
            interp.aspectRatio = p.aspect_ratio;
            interp.motionVectorScaleX = 1.0f;
            interp.motionVectorScaleY = 1.0f;
            interp.jitterOffsetX = p.has_vectors ? p.jitter_x : 0.0f;
            interp.jitterOffsetY = p.has_vectors ? p.jitter_y : 0.0f;
            interp.depthReversed = p.depth_reversed ? YES : NO;
            interp.shouldResetHistory = effective_reset ? YES : NO;
            [interp encodeToCommandBuffer:mcb];

            // Copy interpolated output into the shared Vulkan buffer (if emitting) and save
            // this slot's color plane into private prev_color_tex for the next frame.
            {
                id<MTLBlitCommandEncoder> blit = [mcb blitCommandEncoder];
                if (will_emit) {
                    [blit copyFromTexture:impl->output_tex
                                     sourceSlice:0
                                     sourceLevel:0
                                    sourceOrigin:MTLOriginMake(0, 0, 0)
                                      sourceSize:MTLSizeMake(p.width, p.height, 1)
                                        toBuffer:sb->mtl_buf
                               destinationOffset:impl->output_offset
                          destinationBytesPerRow:impl->row_bytes
                        destinationBytesPerImage:impl->plane_bytes];
                }
                if (!impl->using_linear_inputs) {
                    [blit copyFromTexture:impl->color_tex[slot]
                              sourceSlice:0
                              sourceLevel:0
                             sourceOrigin:MTLOriginMake(0, 0, 0)
                               sourceSize:MTLSizeMake(p.width, p.height, 1)
                                toTexture:impl->prev_color_tex
                         destinationSlice:0
                         destinationLevel:0
                        destinationOrigin:MTLOriginMake(0, 0, 0)];
                } else {
                    [blit copyFromBuffer:sb->mtl_buf
                               sourceOffset:impl->color_offset[slot]
                          sourceBytesPerRow:impl->row_bytes
                        sourceBytesPerImage:impl->plane_bytes
                                 sourceSize:MTLSizeMake(p.width, p.height, 1)
                                  toTexture:impl->prev_color_tex
                           destinationSlice:0
                           destinationLevel:0
                          destinationOrigin:MTLOriginMake(0, 0, 0)];
                }
                [blit endEncoding];
            }

                if (gpu_sync) {
                    metal_done_value = ++impl->event_value;
                    impl->last_metal_value = metal_done_value;
                    [mcb encodeSignalEvent:impl->event value:metal_done_value];
                    // A failed command buffer may never signal: signal from the CPU so no
                    // Vulkan submission waits forever, and use CPU waits from then on.
                    id<MTLSharedEvent> ev = impl->event;
                    std::shared_ptr<std::atomic<bool>> failed = impl->gpu_sync_failed;
                    const u64 done = metal_done_value;
                    [mcb addCompletedHandler:^(id<MTLCommandBuffer> cb) {
                      if (cb.status != MTLCommandBufferStatusCompleted) {
                          failed->store(true, std::memory_order_release);
                          if (ev.signaledValue < done) {
                              ev.signaledValue = done;
                          }
                      }
                    }];
                }
                [mcb commit];
                if (gpu_sync) {
                    impl->slot_metal_value[slot].store(metal_done_value,
                                                       std::memory_order_release);
                }
            }
        } // Release Scheduler::submit_mutex before waiting on the GPU.

        // With GPU sync the generated present's Vulkan submission waits for this command
        // buffer on the GPU, so the PresentThread does not block here.
        if (mcb && !gpu_sync) {
            [mcb waitUntilCompleted];
            if (mcb.status != MTLCommandBufferStatusCompleted) {
                problem = mcb.error ? mcb.error.localizedDescription.UTF8String
                                    : "MetalFX FrameGen command buffer failed";
                impl->has_prev_color = false;
                return false;
            }
        }

        impl->has_prev_color = true;
        if (!will_emit) {
            return false;
        }

        if (!sb->using_metal_heap && !sb->using_nocopy_host && sb->mapped_ptr) {
            std::memcpy(static_cast<u8*>(sb->mapped_ptr) + impl->output_offset,
                        static_cast<const u8*>(sb->mtl_buf.contents) + impl->output_offset,
                        static_cast<size_t>(impl->plane_bytes));
        }

        impl->output_ready_buf = sb;
        impl->output_ready_metal_value = metal_done_value;
        impl->output_ready_offset = impl->output_offset;
        impl->output_ready_row_bytes = impl->row_bytes;
        impl->output_ready_width = p.width;
        impl->output_ready_height = p.height;
        return true;
    }
}

bool MetalFxFrameGen::RecordUploadOutput(Scheduler& present_scheduler, vk::CommandBuffer cmdbuf,
                                         vk::Image dst_image, u32 width, u32 height) {
    if (!impl || !dst_image) {
        return false;
    }
    std::shared_ptr<SharedBuffer> buf;
    u64 offset = 0;
    u32 row_bytes = 0;
    {
        std::scoped_lock lk{impl->state_mutex};
        if (!impl->output_ready_buf || impl->output_ready_width != width ||
            impl->output_ready_height != height) {
            return false;
        }
        if (impl->output_ready_metal_value) {
            // GPU sync: the caller's submission waits for Metal, then signals the upload done.
            impl->upload_sync_pending = true;
            impl->upload_sync_wait = impl->output_ready_metal_value;
            impl->upload_sync_signal = ++impl->event_value;
            impl->last_upload_value = impl->upload_sync_signal;
            impl->output_ready_metal_value = 0;
        }
        buf = std::move(impl->output_ready_buf);
        offset = impl->output_ready_offset;
        row_bytes = impl->output_ready_row_bytes;
        impl->output_ready_width = 0;
        impl->output_ready_height = 0;
    }

    const vk::BufferImageCopy out_copy{
        .bufferOffset = offset,
        .bufferRowLength = row_bytes / 4u,
        .bufferImageHeight = height,
        .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
        .imageOffset = {0, 0, 0},
        .imageExtent = {width, height, 1},
    };
    cmdbuf.copyBufferToImage(vk::Buffer(buf->vk_buf), dst_image,
                             vk::ImageLayout::eTransferDstOptimal, out_copy);
    present_scheduler.DeferOperation([buf] {});
    return true;
}

bool MetalFxFrameGen::TakeUploadSync(vk::Semaphore& semaphore, u64& wait_value,
                                     u64& signal_value) {
    if (!impl) {
        return false;
    }
    std::scoped_lock lk{impl->state_mutex};
    if (!impl->upload_sync_pending) {
        return false;
    }
    impl->upload_sync_pending = false;
    semaphore = vk::Semaphore(impl->event_sema);
    wait_value = impl->upload_sync_wait;
    signal_value = impl->upload_sync_signal;
    return true;
}

} // namespace Vulkan
