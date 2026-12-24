// SPDX-License-Identifier: GPL-2.0-or-later
// Apple MetalFX upscaling backend (Objective-C++ with ARC) for native Apple Silicon macOS.

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>

#include "video_core/renderer_vulkan/vk_metalfx.h"

#include <algorithm>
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

} // namespace

struct MetalFxUpscaler::Impl {
    id<MTLDevice> device = nil;
    id<MTLCommandQueue> queue = nil;
    bool temporal_supported = false;
    bool spatial_supported = false;

    // Active configuration
    Mode active_mode = Mode::Temporal;
    u32 render_w = 0, render_h = 0;
    u32 output_w = 0, output_h = 0;
    vk::Format vk_format = vk::Format::eUndefined;
    bool configured = false;
    bool using_metal_heap = false;
    bool using_nocopy_host = false;
    bool using_linear_inputs = false;

    // Optional GPU-to-GPU handoff (VK_EXT_metal_objects): one MTLSharedEvent imported as a
    // Vulkan timeline semaphore. Vulkan signals it when the input copies land, Metal waits on
    // it, then signals it again when the output is ready for Vulkan to copy back. No CPU waits.
    id<MTLSharedEvent> event = nil;
    VkSemaphore event_sema = VK_NULL_HANDLE;
    u64 event_value = 0;
    // Set from a Metal completion handler if a command buffer fails; falls back to CPU waits.
    std::shared_ptr<std::atomic<bool>> gpu_sync_failed =
        std::make_shared<std::atomic<bool>>(false);

    bool CanGpuSync() const {
        return event && event_sema && !gpu_sync_failed->load(std::memory_order_acquire) &&
               (using_metal_heap || using_nocopy_host);
    }

    void CreateGpuSync(const Instance& instance) {
        const char* env = std::getenv("BB_METALFX_GPU_SYNC");
        if (!env || env[0] != '1' || !instance.IsMetalObjectsSupported()) {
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
        event_value = 0;
        std::printf("MetalFX: GPU-to-GPU sync enabled (MTLSharedEvent timeline semaphore)\n");
        std::fflush(stdout);
    }

    // Blocks until every Metal command buffer this upscaler committed has finished.
    void WaitMetalIdle() {
        if (event && event.signaledValue < event_value) {
            [event waitUntilSignaledValue:event_value timeoutMS:2000];
        }
    }

    void DestroyGpuSync(VkDevice vk_dev) {
        WaitMetalIdle();
        if (vk_dev && event_sema) {
            VULKAN_HPP_DEFAULT_DISPATCHER.vkDestroySemaphore(vk_dev, event_sema, nullptr);
        }
        event_sema = VK_NULL_HANDLE;
        event = nil;
    }

    // MetalFX scalers
    id<MTLFXTemporalScaler> temporal_scaler = nil;
    id<MTLFXSpatialScaler> spatial_scaler = nil;

    // Private Metal textures required by MetalFX
    id<MTLTexture> color_tex = nil;
    id<MTLTexture> depth_tex = nil;
    id<MTLTexture> motion_tex = nil;
    id<MTLTexture> output_tex = nil;

    // Shared transfer buffer (Vulkan <-> Metal)
    id<MTLHeap> shared_heap = nil;
    id<MTLBuffer> mtl_buf = nil;
    VkBuffer vk_buf = VK_NULL_HANDLE;
    VkDeviceMemory vk_mem = VK_NULL_HANDLE;
    void* mapped_ptr = nullptr;

    // Plane layout inside shared transfer buffer (all 4 bytes/pixel)
    u32 render_row_bytes = 0;
    u32 output_row_bytes = 0;
    u64 color_offset = 0;
    u64 color_bytes = 0;
    u64 depth_offset = 0;
    u64 depth_bytes = 0;
    u64 motion_offset = 0;
    u64 motion_bytes = 0;
    u64 output_offset = 0;
    u64 output_bytes = 0;
    u64 total_bytes = 0;

    void ReleaseScalerAndBuffers(VkDevice vk_dev) {
        // Metal may still be reading the shared buffer from the last GPU-synced frame.
        WaitMetalIdle();
        temporal_scaler = nil;
        spatial_scaler = nil;
        color_tex = nil;
        depth_tex = nil;
        motion_tex = nil;
        output_tex = nil;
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
        configured = false;
        using_metal_heap = false;
        using_nocopy_host = false;
        using_linear_inputs = false;
    }

    bool AllocateSharedBuffer(const Instance& instance, std::string& err) {
        const VkDevice vk_dev = instance.GetDevice();
        const auto& d = VULKAN_HPP_DEFAULT_DISPATCHER;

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
                                        shared_heap = heap;
                                        mtl_buf = buf;
                                        vk_buf = tmp_buf;
                                        vk_mem = tmp_mem;
                                        using_metal_heap = true;
                                        return true;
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

        // Path 2: Host-visible coherent VkBuffer + unified memory Metal buffer (MoltenVK fallback)
        VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bci.size = total_bytes;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (d.vkCreateBuffer(vk_dev, &bci, nullptr, &vk_buf) != VK_SUCCESS) {
            err = "vkCreateBuffer failed for MetalFX staging buffer";
            return false;
        }

        VkMemoryRequirements mreq{};
        d.vkGetBufferMemoryRequirements(vk_dev, vk_buf, &mreq);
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
            err = "no host-visible coherent memory type for MetalFX fallback";
            return false;
        }

        const u64 alloc_size = AlignUp(std::max<u64>(mreq.size, total_bytes), 4096ull);
        VkMemoryAllocateInfo mai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        mai.allocationSize = alloc_size;
        mai.memoryTypeIndex = type_index;
        if (d.vkAllocateMemory(vk_dev, &mai, nullptr, &vk_mem) != VK_SUCCESS ||
            d.vkBindBufferMemory(vk_dev, vk_buf, vk_mem, 0) != VK_SUCCESS ||
            d.vkMapMemory(vk_dev, vk_mem, 0, alloc_size, 0, &mapped_ptr) != VK_SUCCESS) {
            err = "failed to allocate/map MetalFX staging memory";
            return false;
        }

        if ((reinterpret_cast<uintptr_t>(mapped_ptr) & 4095u) == 0) {
            mtl_buf = [device newBufferWithBytesNoCopy:mapped_ptr
                                               length:alloc_size
                                              options:MTLResourceStorageModeShared
                                          deallocator:nil];
            if (mtl_buf) {
                using_nocopy_host = true;
                return true;
            }
        }
        mtl_buf = [device newBufferWithLength:alloc_size options:MTLResourceStorageModeShared];
        if (!mtl_buf) {
            err = "MTLDevice newBufferWithLength failed";
            return false;
        }
        return true;
    }

    bool Configure(const Instance& instance, Mode mode, u32 w, u32 h, u32 ow, u32 oh,
                   vk::Format fmt, std::string& err) {
        if (configured && active_mode == mode && render_w == w && render_h == h &&
            output_w == ow && output_h == oh && vk_format == fmt) {
            return true;
        }

        ReleaseScalerAndBuffers(instance.GetDevice());

        const MTLPixelFormat color_fmt = ToMetalColorFormat(fmt);
        auto make_private_tex = [&](MTLPixelFormat pfmt, u32 tw, u32 th,
                                    MTLTextureUsage usage) -> id<MTLTexture> {
            MTLTextureDescriptor* desc =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pfmt
                                                                   width:tw
                                                                  height:th
                                                               mipmapped:NO];
            desc.storageMode = MTLStorageModePrivate;
            desc.usage = usage;
            return [device newTextureWithDescriptor:desc];
        };

        if (mode == Mode::Temporal) {
            if (!temporal_supported) {
                err = "MTLFXTemporalScaler is not supported on this GPU";
                return false;
            }
            MTLFXTemporalScalerDescriptor* desc = [[MTLFXTemporalScalerDescriptor alloc] init];
            desc.colorTextureFormat = color_fmt;
            desc.depthTextureFormat = MTLPixelFormatR32Float;
            desc.motionTextureFormat = MTLPixelFormatRG16Float;
            desc.outputTextureFormat = color_fmt;
            desc.inputWidth = w;
            desc.inputHeight = h;
            desc.outputWidth = ow;
            desc.outputHeight = oh;
            desc.autoExposureEnabled = NO;
            desc.inputContentPropertiesEnabled = NO;

            temporal_scaler = [desc newTemporalScalerWithDevice:device];
            if (!temporal_scaler) {
                err = "newTemporalScalerWithDevice returned nil";
                return false;
            }
            output_tex = make_private_tex(color_fmt, ow, oh, temporal_scaler.outputTextureUsage);
        } else {
            if (!spatial_supported) {
                err = "MTLFXSpatialScaler is not supported on this GPU";
                return false;
            }
            MTLFXSpatialScalerDescriptor* desc = [[MTLFXSpatialScalerDescriptor alloc] init];
            desc.colorTextureFormat = color_fmt;
            desc.outputTextureFormat = color_fmt;
            desc.inputWidth = w;
            desc.inputHeight = h;
            desc.outputWidth = ow;
            desc.outputHeight = oh;
            desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;

            spatial_scaler = [desc newSpatialScalerWithDevice:device];
            if (!spatial_scaler) {
                err = "newSpatialScalerWithDevice returned nil";
                return false;
            }
            output_tex = make_private_tex(color_fmt, ow, oh, spatial_scaler.outputTextureUsage);
        }
        if (!output_tex) {
            err = "failed to allocate private MetalFX output texture";
            ReleaseScalerAndBuffers(instance.GetDevice());
            return false;
        }

        // Compute row alignment satisfying both Vulkan (256B) and linear MTLBuffer textures.
        u64 linear_align = 256ull;
        linear_align = std::max<u64>(
            linear_align, [device minimumLinearTextureAlignmentForPixelFormat:color_fmt]);
        if (mode == Mode::Temporal) {
            linear_align = std::max<u64>(
                linear_align,
                [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatR32Float]);
            linear_align = std::max<u64>(
                linear_align,
                [device minimumLinearTextureAlignmentForPixelFormat:MTLPixelFormatRG16Float]);
        }
        render_row_bytes = static_cast<u32>(AlignUp(u64(w) * 4ull, linear_align));
        output_row_bytes = static_cast<u32>(AlignUp(u64(ow) * 4ull, 256ull));
        color_offset = 0;
        color_bytes = u64(render_row_bytes) * u64(h);
        if (mode == Mode::Temporal) {
            depth_offset = AlignUp(color_offset + color_bytes, 4096ull);
            depth_bytes = u64(render_row_bytes) * u64(h);
            motion_offset = AlignUp(depth_offset + depth_bytes, 4096ull);
            motion_bytes = u64(render_row_bytes) * u64(h);
            output_offset = AlignUp(motion_offset + motion_bytes, 4096ull);
        } else {
            depth_offset = depth_bytes = 0;
            motion_offset = motion_bytes = 0;
            output_offset = AlignUp(color_offset + color_bytes, 4096ull);
        }
        output_bytes = u64(output_row_bytes) * u64(oh);
        total_bytes = AlignUp(output_offset + output_bytes, 65536ull);

        if (!AllocateSharedBuffer(instance, err)) {
            ReleaseScalerAndBuffers(instance.GetDevice());
            return false;
        }

        // Prefer zero-copy linear MTLTexture views directly on mtl_buf so MetalFX reads inputs
        // without any MTLBlitCommandEncoder buffer->texture copies.
        auto make_linear_tex = [&](MTLPixelFormat pfmt, u64 offset,
                                   MTLTextureUsage usage) -> id<MTLTexture> {
            MTLTextureDescriptor* desc =
                [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pfmt
                                                                   width:w
                                                                  height:h
                                                               mipmapped:NO];
            desc.storageMode = MTLStorageModeShared;
            desc.usage = usage | MTLTextureUsageShaderRead;
            return [mtl_buf newTextureWithDescriptor:desc
                                              offset:static_cast<NSUInteger>(offset)
                                         bytesPerRow:static_cast<NSUInteger>(render_row_bytes)];
        };

        using_linear_inputs = false;
        if (mode == Mode::Temporal) {
            color_tex = make_linear_tex(color_fmt, color_offset, temporal_scaler.colorTextureUsage);
            depth_tex = make_linear_tex(MTLPixelFormatR32Float, depth_offset,
                                        temporal_scaler.depthTextureUsage);
            motion_tex = make_linear_tex(MTLPixelFormatRG16Float, motion_offset,
                                         temporal_scaler.motionTextureUsage);
            if (color_tex && depth_tex && motion_tex) {
                using_linear_inputs = true;
            } else {
                color_tex = make_private_tex(color_fmt, w, h, temporal_scaler.colorTextureUsage);
                depth_tex = make_private_tex(MTLPixelFormatR32Float, w, h,
                                             temporal_scaler.depthTextureUsage);
                motion_tex = make_private_tex(MTLPixelFormatRG16Float, w, h,
                                              temporal_scaler.motionTextureUsage);
                if (!color_tex || !depth_tex || !motion_tex) {
                    err = "failed to allocate MetalFX temporal input textures";
                    ReleaseScalerAndBuffers(instance.GetDevice());
                    return false;
                }
            }
        } else {
            color_tex = make_linear_tex(color_fmt, color_offset, spatial_scaler.colorTextureUsage);
            if (color_tex) {
                using_linear_inputs = true;
            } else {
                color_tex = make_private_tex(color_fmt, w, h, spatial_scaler.colorTextureUsage);
                if (!color_tex) {
                    err = "failed to allocate MetalFX spatial input texture";
                    ReleaseScalerAndBuffers(instance.GetDevice());
                    return false;
                }
            }
        }

        active_mode = mode;
        render_w = w;
        render_h = h;
        output_w = ow;
        output_h = oh;
        vk_format = fmt;
        configured = true;

        const char* interop = using_metal_heap    ? "MTLHeap zero-copy"
                              : using_nocopy_host ? "Unified-Memory zero-copy"
                                                  : "Host-staged";
        std::printf("MetalFX %s: %ux%u -> %ux%u (%s, %s%s, %.1f MB)\n",
                    mode == Mode::Temporal ? "Temporal" : "Spatial", w, h, ow, oh,
                    vk::to_string(fmt).c_str(), interop,
                    using_linear_inputs ? " + direct linear inputs" : "",
                    double(total_bytes) / 1e6);
        std::fflush(stdout);
        return true;
    }
};

MetalFxUpscaler::MetalFxUpscaler(const Instance& instance_) : instance{instance_} {
    @autoreleasepool {
        impl = new Impl();
        impl->device = MTLCreateSystemDefaultDevice();
        if (!impl->device) {
            problem = "MTLCreateSystemDefaultDevice returned nil";
            return;
        }
        impl->queue = [impl->device newCommandQueue];
        if (!impl->queue) {
            problem = "failed to create Metal command queue";
            return;
        }
        impl->temporal_supported = [MTLFXTemporalScalerDescriptor supportsDevice:impl->device];
        impl->spatial_supported = [MTLFXSpatialScalerDescriptor supportsDevice:impl->device];
        if (!impl->temporal_supported && !impl->spatial_supported) {
            problem = "MetalFX is not supported on this GPU";
            return;
        }
        impl->CreateGpuSync(instance);
    }
}

MetalFxUpscaler::~MetalFxUpscaler() {
    Destroy();
    @autoreleasepool {
        delete impl;
        impl = nullptr;
    }
}

void MetalFxUpscaler::Destroy() {
    if (!impl) {
        return;
    }
    @autoreleasepool {
        std::scoped_lock metal_lock{Scheduler::submit_mutex};
        impl->ReleaseScalerAndBuffers(instance.GetDevice());
        impl->DestroyGpuSync(instance.GetDevice());
    }
}

bool MetalFxUpscaler::IsAvailable(Mode mode) const {
    if (!impl || !impl->device || !impl->queue) {
        return false;
    }
    return mode == Mode::Temporal ? impl->temporal_supported : impl->spatial_supported;
}

bool MetalFxUpscaler::Upscale(Scheduler& scheduler, const DispatchParams& params) {
    if (!IsAvailable(params.mode)) {
        return false;
    }

    @autoreleasepool {
        const bool need_reconfig =
            !impl->configured || impl->active_mode != params.mode ||
            impl->render_w != params.render_width || impl->render_h != params.render_height ||
            impl->output_w != params.output_width || impl->output_h != params.output_height ||
            impl->vk_format != params.format;
        if (need_reconfig) {
            scheduler.Finish();
            std::scoped_lock metal_lock{Scheduler::submit_mutex};
            if (!impl->Configure(instance, params.mode, params.render_width, params.render_height,
                                 params.output_width, params.output_height, params.format,
                                 problem)) {
                return false;
            }
        }

        const auto make_barrier = [](vk::Image image, vk::ImageLayout from, vk::ImageLayout to,
                                     vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access,
                                     vk::PipelineStageFlags2 dst_stage,
                                     vk::AccessFlags2 dst_access) {
            return vk::ImageMemoryBarrier2{
                .srcStageMask = src_stage,
                .srcAccessMask = src_access,
                .dstStageMask = dst_stage,
                .dstAccessMask = dst_access,
                .oldLayout = from,
                .newLayout = to,
                .image = image,
                .subresourceRange = {vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1},
            };
        };

        // 1. Copy Vulkan inputs into the shared transfer buffer
        {
            auto encode_lock = scheduler.LockDirectEncode();
            const auto cmdbuf = scheduler.CommandBuffer();
            const u32 render_row_texels = impl->render_row_bytes / 4u;

            if (params.mode == Mode::Temporal) {
                const std::array to_src{
                    make_barrier(params.color_image, params.color_layout,
                                 vk::ImageLayout::eTransferSrcOptimal,
                                 vk::PipelineStageFlagBits2::eAllCommands,
                                 vk::AccessFlagBits2::eMemoryWrite,
                                 vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferRead),
                    make_barrier(params.depth_image, vk::ImageLayout::eGeneral,
                                 vk::ImageLayout::eTransferSrcOptimal,
                                 vk::PipelineStageFlagBits2::eComputeShader,
                                 vk::AccessFlagBits2::eShaderWrite,
                                 vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferRead),
                    make_barrier(params.motion_image, vk::ImageLayout::eGeneral,
                                 vk::ImageLayout::eTransferSrcOptimal,
                                 vk::PipelineStageFlagBits2::eComputeShader,
                                 vk::AccessFlagBits2::eShaderWrite,
                                 vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferRead),
                };
                cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(to_src.size()),
                                         .pImageMemoryBarriers = to_src.data()});

                const vk::BufferImageCopy color_copy{
                    .bufferOffset = impl->color_offset,
                    .bufferRowLength = render_row_texels,
                    .bufferImageHeight = params.render_height,
                    .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {params.render_width, params.render_height, 1},
                };
                const vk::BufferImageCopy depth_copy{
                    .bufferOffset = impl->depth_offset,
                    .bufferRowLength = render_row_texels,
                    .bufferImageHeight = params.render_height,
                    .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {params.render_width, params.render_height, 1},
                };
                const vk::BufferImageCopy motion_copy{
                    .bufferOffset = impl->motion_offset,
                    .bufferRowLength = render_row_texels,
                    .bufferImageHeight = params.render_height,
                    .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {params.render_width, params.render_height, 1},
                };
                cmdbuf.copyImageToBuffer(params.color_image, vk::ImageLayout::eTransferSrcOptimal,
                                         vk::Buffer(impl->vk_buf), color_copy);
                cmdbuf.copyImageToBuffer(params.depth_image, vk::ImageLayout::eTransferSrcOptimal,
                                         vk::Buffer(impl->vk_buf), depth_copy);
                cmdbuf.copyImageToBuffer(params.motion_image, vk::ImageLayout::eTransferSrcOptimal,
                                         vk::Buffer(impl->vk_buf), motion_copy);

                const std::array restore{
                    make_barrier(params.color_image, vk::ImageLayout::eTransferSrcOptimal,
                                 params.color_layout, vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferRead,
                                 vk::PipelineStageFlagBits2::eAllCommands,
                                 vk::AccessFlagBits2::eMemoryRead |
                                     vk::AccessFlagBits2::eMemoryWrite),
                    make_barrier(params.depth_image, vk::ImageLayout::eTransferSrcOptimal,
                                 vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferRead,
                                 vk::PipelineStageFlagBits2::eAllCommands,
                                 vk::AccessFlagBits2::eMemoryRead |
                                     vk::AccessFlagBits2::eMemoryWrite),
                    make_barrier(params.motion_image, vk::ImageLayout::eTransferSrcOptimal,
                                 vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
                                 vk::AccessFlagBits2::eTransferRead,
                                 vk::PipelineStageFlagBits2::eAllCommands,
                                 vk::AccessFlagBits2::eMemoryRead |
                                     vk::AccessFlagBits2::eMemoryWrite),
                };
                cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = u32(restore.size()),
                                         .pImageMemoryBarriers = restore.data()});
            } else {
                const auto to_src = make_barrier(
                    params.color_image, params.color_layout, vk::ImageLayout::eTransferSrcOptimal,
                    vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryWrite,
                    vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead);
                cmdbuf.pipelineBarrier2(
                    {.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_src});

                const vk::BufferImageCopy color_copy{
                    .bufferOffset = impl->color_offset,
                    .bufferRowLength = render_row_texels,
                    .bufferImageHeight = params.render_height,
                    .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                    .imageOffset = {0, 0, 0},
                    .imageExtent = {params.render_width, params.render_height, 1},
                };
                cmdbuf.copyImageToBuffer(params.color_image, vk::ImageLayout::eTransferSrcOptimal,
                                         vk::Buffer(impl->vk_buf), color_copy);

                const auto restore = make_barrier(
                    params.color_image, vk::ImageLayout::eTransferSrcOptimal, params.color_layout,
                    vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferRead,
                    vk::PipelineStageFlagBits2::eAllCommands,
                    vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite);
                cmdbuf.pipelineBarrier2(
                    {.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &restore});
            }
        }

        // Make the Vulkan copies visible to Metal before it reads the shared buffer. With GPU
        // sync, Vulkan signals the shared event and Metal waits on it on the GPU; otherwise the
        // CPU waits for the whole Vulkan submission.
        const bool gpu_sync = impl->CanGpuSync();
        u64 metal_done_value = 0;
        if (gpu_sync) {
            const u64 inputs_ready_value = ++impl->event_value;
            metal_done_value = ++impl->event_value;
            SubmitInfo info{};
            info.AddSignal(vk::Semaphore(impl->event_sema), inputs_ready_value);
            scheduler.Flush(info);
        } else {
            scheduler.Finish();
        }

        // If on non-page-aligned fallback, copy mapped Vulkan staging into Metal buffer.
        if (!impl->using_metal_heap && !impl->using_nocopy_host && impl->mapped_ptr) {
            std::memcpy(impl->mtl_buf.contents, impl->mapped_ptr,
                        static_cast<size_t>(impl->output_offset));
        }

        // 2. Run MetalFX directly on the Apple Silicon GPU.
        // Hold Scheduler::submit_mutex across Metal command encoding & commit so Apple AGX/IOGPU
        // never races on IOGPUResourceListReset with SwapThread/KosmicKrisp, and release it before
        // [mcb waitUntilCompleted].
        id<MTLCommandBuffer> mcb = nil;
        {
            std::scoped_lock metal_encode_lock{Scheduler::submit_mutex};
            mcb = [impl->queue commandBuffer];
            if (!mcb) {
            if (gpu_sync) {
                // Nothing will signal metal_done_value: drop it so later waits stop at the
                // value Vulkan signals, and leave the timeline to Vulkan (it must only grow).
                impl->event_value = metal_done_value - 1;
            }
            problem = "failed to create Metal command buffer";
            return false;
        }
        if (gpu_sync) {
            [mcb encodeWaitForEvent:impl->event value:metal_done_value - 1];
        }

        if (!impl->using_linear_inputs) {
            id<MTLBlitCommandEncoder> blit = [mcb blitCommandEncoder];
            [blit copyFromBuffer:impl->mtl_buf
                       sourceOffset:impl->color_offset
                  sourceBytesPerRow:impl->render_row_bytes
                sourceBytesPerImage:impl->color_bytes
                         sourceSize:MTLSizeMake(params.render_width, params.render_height, 1)
                          toTexture:impl->color_tex
                   destinationSlice:0
                   destinationLevel:0
                  destinationOrigin:MTLOriginMake(0, 0, 0)];
            if (params.mode == Mode::Temporal) {
                [blit copyFromBuffer:impl->mtl_buf
                           sourceOffset:impl->depth_offset
                      sourceBytesPerRow:impl->render_row_bytes
                    sourceBytesPerImage:impl->depth_bytes
                             sourceSize:MTLSizeMake(params.render_width, params.render_height, 1)
                              toTexture:impl->depth_tex
                       destinationSlice:0
                       destinationLevel:0
                      destinationOrigin:MTLOriginMake(0, 0, 0)];
                [blit copyFromBuffer:impl->mtl_buf
                           sourceOffset:impl->motion_offset
                      sourceBytesPerRow:impl->render_row_bytes
                    sourceBytesPerImage:impl->motion_bytes
                             sourceSize:MTLSizeMake(params.render_width, params.render_height, 1)
                              toTexture:impl->motion_tex
                       destinationSlice:0
                       destinationLevel:0
                      destinationOrigin:MTLOriginMake(0, 0, 0)];
            }
            [blit endEncoding];
        }

        if (params.mode == Mode::Temporal) {
            impl->temporal_scaler.colorTexture = impl->color_tex;
            impl->temporal_scaler.depthTexture = impl->depth_tex;
            impl->temporal_scaler.motionTexture = impl->motion_tex;
            impl->temporal_scaler.outputTexture = impl->output_tex;
            impl->temporal_scaler.inputContentWidth = params.render_width;
            impl->temporal_scaler.inputContentHeight = params.render_height;
            impl->temporal_scaler.jitterOffsetX = params.jitter_x;
            impl->temporal_scaler.jitterOffsetY = params.jitter_y;
            impl->temporal_scaler.motionVectorScaleX = 1.0f;
            impl->temporal_scaler.motionVectorScaleY = 1.0f;
            impl->temporal_scaler.depthReversed = params.depth_reversed ? YES : NO;
            impl->temporal_scaler.reset = params.reset ? YES : NO;
            [impl->temporal_scaler encodeToCommandBuffer:mcb];
        } else {
            impl->spatial_scaler.colorTexture = impl->color_tex;
            impl->spatial_scaler.outputTexture = impl->output_tex;
            impl->spatial_scaler.inputContentWidth = params.render_width;
            impl->spatial_scaler.inputContentHeight = params.render_height;
            [impl->spatial_scaler encodeToCommandBuffer:mcb];
        }

        {
            id<MTLBlitCommandEncoder> blit = [mcb blitCommandEncoder];
            [blit copyFromTexture:impl->output_tex
                             sourceSlice:0
                             sourceLevel:0
                            sourceOrigin:MTLOriginMake(0, 0, 0)
                              sourceSize:MTLSizeMake(params.output_width, params.output_height, 1)
                                toBuffer:impl->mtl_buf
                       destinationOffset:impl->output_offset
                  destinationBytesPerRow:impl->output_row_bytes
                destinationBytesPerImage:impl->output_bytes];
            [blit endEncoding];
        }

        if (gpu_sync) {
            [mcb encodeSignalEvent:impl->event value:metal_done_value];
            // If the command buffer fails, the GPU may never signal the event and the Vulkan
            // copy-back below would wait forever: signal it from the CPU and fall back to CPU
            // waits from the next frame on.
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
            [mcb commit];
        } else {
            [mcb commit];
        }
        } // Release Scheduler::submit_mutex before waiting on the GPU.

        if (!gpu_sync) {
            [mcb waitUntilCompleted];
            if (mcb.status != MTLCommandBufferStatusCompleted) {
                problem = mcb.error ? mcb.error.localizedDescription.UTF8String
                                    : "MetalFX command buffer failed";
                return false;
            }
        }

        if (!impl->using_metal_heap && !impl->using_nocopy_host && impl->mapped_ptr) {
            std::memcpy(static_cast<u8*>(impl->mapped_ptr) + impl->output_offset,
                        static_cast<const u8*>(impl->mtl_buf.contents) + impl->output_offset,
                        static_cast<size_t>(impl->output_bytes));
        }

        // 3. Copy MetalFX output from the shared buffer into Vulkan's `output_image`
        {
            auto encode_lock = scheduler.LockDirectEncode();
            const auto cmdbuf = scheduler.CommandBuffer();
            const u32 output_row_texels = impl->output_row_bytes / 4u;

            const auto to_dst = make_barrier(
                params.output_image, vk::ImageLayout::eGeneral,
                vk::ImageLayout::eTransferDstOptimal, vk::PipelineStageFlagBits2::eAllCommands,
                vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite,
                vk::PipelineStageFlagBits2::eTransfer, vk::AccessFlagBits2::eTransferWrite);
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_dst});

            const vk::BufferImageCopy out_copy{
                .bufferOffset = impl->output_offset,
                .bufferRowLength = output_row_texels,
                .bufferImageHeight = params.output_height,
                .imageSubresource = {vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                .imageOffset = {0, 0, 0},
                .imageExtent = {params.output_width, params.output_height, 1},
            };
            cmdbuf.copyBufferToImage(vk::Buffer(impl->vk_buf), params.output_image,
                                     vk::ImageLayout::eTransferDstOptimal, out_copy);

            const auto to_gen = make_barrier(
                params.output_image, vk::ImageLayout::eTransferDstOptimal,
                vk::ImageLayout::eGeneral, vk::PipelineStageFlagBits2::eTransfer,
                vk::AccessFlagBits2::eTransferWrite, vk::PipelineStageFlagBits2::eAllCommands,
                vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite);
            cmdbuf.pipelineBarrier2({.imageMemoryBarrierCount = 1, .pImageMemoryBarriers = &to_gen});
        }
        if (gpu_sync) {
            // Submit the copy-back now, gated on the GPU by Metal's signal.
            SubmitInfo info{};
            info.AddWait(vk::Semaphore(impl->event_sema), metal_done_value);
            scheduler.Flush(info);
        }
        return true;
    }
}

} // namespace Vulkan
