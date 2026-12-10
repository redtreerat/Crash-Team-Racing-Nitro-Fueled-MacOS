// SPDX-License-Identifier: GPL-2.0-or-later
// Apple MetalFX upscaling (MTLFXTemporalScaler & MTLFXSpatialScaler) for native Apple Silicon macOS.
// Uses VK_EXT_external_memory_metal (MTLHeap import) on KosmicKrisp for zero-copy GPU-shared
// transfers, with a unified-memory newBufferWithBytesNoCopy fallback for MoltenVK.

#pragma once

#include <string>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance;
class Scheduler;

class MetalFxUpscaler {
public:
    enum class Mode {
        Temporal,
        Spatial,
    };

    struct DispatchParams {
        Mode mode = Mode::Temporal;
        vk::Image color_image = nullptr;
        vk::ImageLayout color_layout = vk::ImageLayout::eShaderReadOnlyOptimal;
        vk::Image depth_image = nullptr;
        vk::Image motion_image = nullptr;
        vk::Image output_image = nullptr;
        vk::Format format = vk::Format::eR8G8B8A8Unorm;
        u32 render_width = 0;
        u32 render_height = 0;
        u32 output_width = 0;
        u32 output_height = 0;
        float jitter_x = 0.0f;
        float jitter_y = 0.0f;
        bool depth_reversed = false;
        bool reset = false;
    };

    explicit MetalFxUpscaler(const Instance& instance);
    ~MetalFxUpscaler();

    MetalFxUpscaler(const MetalFxUpscaler&) = delete;
    MetalFxUpscaler& operator=(const MetalFxUpscaler&) = delete;

    /// Returns true if MetalFX is supported on this Apple Silicon GPU.
    [[nodiscard]] bool IsAvailable(Mode mode) const;

    /// Human-readable diagnostic message when unavailable or failed.
    [[nodiscard]] const std::string& Problem() const { return problem; }

    /// Records Vulkan->Metal transfer, runs MetalFX on the GPU, and copies the result into
    /// `params.output_image` (left in vk::ImageLayout::eGeneral).
    bool Upscale(Scheduler& scheduler, const DispatchParams& params);

    /// Releases GPU resources (called on shutdown or fatal error).
    void Destroy();

private:
    struct Impl;
    const Instance& instance;
    Impl* impl = nullptr;
    std::string problem;
};

} // namespace Vulkan
