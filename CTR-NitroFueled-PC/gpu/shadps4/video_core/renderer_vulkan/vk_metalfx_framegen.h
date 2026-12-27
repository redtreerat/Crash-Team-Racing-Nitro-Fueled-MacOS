// SPDX-FileCopyrightText: Copyright 2026 CTR-NitroFueled-MacOS
// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native Apple MetalFX Frame Generation (MTLFXFrameInterpolator, macOS 26+) backend
// for Apple Silicon Macs.
//
// Pipelined two-stage execution:
//   1. RecordInputs() runs on the draw/Liverpool thread and records non-blocking
//      vkCmdCopyImageToBuffer commands into per-slot slices of a zero-copy MTLHeap buffer
//      (zero draw_scheduler.Finish(), zero Metal waits).
//   2. ExecuteOnPresent() runs on PresentThread after the draw submission completes on GPU,
//      executing MTLFXFrameInterpolator and blitting the output + prev-color history on Metal.
//   3. RecordUploadOutput() records vkCmdCopyBufferToImage on present_scheduler directly into
//      the swapchain image (1:1) or intermediate framegen output image.

#pragma once

#include <memory>
#include <string>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

class MetalFxFrameGen {
public:
    static constexpr u32 kMaxSlots = 8;

    struct Params {
        vk::Image color_image{};
        vk::Image hudless_image{};
        vk::Image depth_image{};
        vk::Image motion_image{};
        vk::Format color_format = vk::Format::eB8G8R8A8Unorm;
        u32 width = 0;
        u32 height = 0;
        float jitter_x = 0.0f;
        float jitter_y = 0.0f;
        float delta_time_s = 1.0f / 60.0f;
        float near_plane = 16.0f;
        float far_plane = 150000.0f;
        float fov_degrees = 73.74f;
        float aspect_ratio = 16.0f / 9.0f;
        bool has_vectors = false;
        bool depth_reversed = true;
        bool reset = false;
    };

    explicit MetalFxFrameGen(const Instance& instance);
    ~MetalFxFrameGen();

    MetalFxFrameGen(const MetalFxFrameGen&) = delete;
    MetalFxFrameGen& operator=(const MetalFxFrameGen&) = delete;

    [[nodiscard]] bool IsSupported() const;

    /// Stage 1 (draw thread): queues non-blocking GPU copies of the frame inputs into this
    /// slot's MTLHeap slice. Never blocks on the GPU or MetalFX.
    bool RecordInputs(Scheduler& draw_scheduler, u32 slot, const Params& params,
                      std::string& problem);

    /// Stage 2 (PresentThread): runs MTLFXFrameInterpolator for `slot` once `draw_scheduler`
    /// has finished writing its inputs. Returns true if an interpolated frame was written to
    /// the output slice and is ready for RecordUploadOutput().
    bool ExecuteOnPresent(u32 slot, bool produce_output, std::string& problem);

    /// Stage 3 (PresentThread): records vkCmdCopyBufferToImage from the completed MetalFX
    /// output slice into `dst_image` (already in TransferDstOptimal layout).
    bool RecordUploadOutput(Scheduler& present_scheduler, vk::CommandBuffer cmdbuf,
                            vk::Image dst_image, u32 width, u32 height);

    /// PresentThread, right after RecordUploadOutput(): with GPU sync, the semaphore the
    /// submission holding that copy must wait on at `wait_value` (any stage) and signal at
    /// `signal_value`. False when the copy needs no GPU sync (MetalFX already finished).
    bool TakeUploadSync(vk::Semaphore& semaphore, u64& wait_value, u64& signal_value);

    /// Marks an in-flight slot discarded (e.g., minimized window) and schedules a history reset.
    void DiscardSlot(u32 slot);

    void Reset();

private:
    struct Impl;
    const Instance& instance;
    std::unique_ptr<Impl> impl;
};

} // namespace Vulkan
