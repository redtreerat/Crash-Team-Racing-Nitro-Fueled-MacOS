// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef __APPLE__
#include <chrono>
#include <thread>
#endif
#include <cstddef>
#include <optional>

#include "common/assert.h"
#include "common/logging/log.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_resource_pool.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

namespace Vulkan {

#ifdef __APPLE__
// On macOS 26 / KosmicKrisp (Metal 4), the GPU signals MTLSharedEvent (timeline semaphore /
// fence) slightly before Apple's com.Metal4.CompletionQueue GCD thread runs
// -[IOGPUMetal4CommandQueue commandBufferComplete:] ->
// -[IOGPUMetal4CommandAllocator returnCommandBufferStorage:commandAllocatorGeneration:].
// Resetting an MTL4CommandAllocator (via vkBeginCommandBuffer) or VkDescriptorPool immediately
// when gpu_tick advances races with returnCommandBufferStorage: and crashes in
// IOGPUResourceListReset or IOGPUMemoryInfo::removeResourceFromList:.
// Wait for a non-blocking post-completion cooldown before recycling any slot.
constexpr auto APPLE_METAL4_COMPLETION_COOLDOWN = std::chrono::milliseconds(8);
#endif

ResourcePool::ResourcePool(Semaphore* work_semaphore_, std::size_t grow_step_)
    : work_semaphore{work_semaphore_}, grow_step{grow_step_} {}

std::size_t ResourcePool::CommitResource() {
    u64 gpu_tick = work_semaphore->KnownGpuTick();
#ifdef __APPLE__
    auto now = std::chrono::steady_clock::now();
    static constexpr auto never_used = std::chrono::steady_clock::time_point::min();
    static constexpr auto in_flight = std::chrono::steady_clock::time_point::max();
    constexpr auto kProactiveRefreshInterval = std::chrono::milliseconds(2);
    constexpr std::size_t kMaxCooldownPoolMultiplier = 2;

    const auto stamp_completed = [&](u64 tick, std::chrono::steady_clock::time_point ts) {
        for (std::size_t i = 0; i < ticks.size(); ++i) {
            if (completed_at[i] == in_flight && tick >= ticks[i]) {
                completed_at[i] = ts;
            }
        }
    };

    // Proactively stamp completed_at on finished in-flight slots before hint_iterator wraps
    // around, so slots finish their 8 ms Metal 4 cooldown in the background instead of causing
    // ManageOverflow() to grow the pool and leak MTL4CommandAllocators on every wraparound.
    if (!ticks.empty()) {
        if (last_refresh.time_since_epoch().count() == 0 ||
            now - last_refresh >= kProactiveRefreshInterval) {
            work_semaphore->Refresh();
            gpu_tick = work_semaphore->KnownGpuTick();
            last_refresh = now;
        }
        stamp_completed(gpu_tick, now);
    }

    const auto search = [this, &gpu_tick, &now](std::size_t begin,
                                                std::size_t end) -> std::optional<std::size_t> {
        for (std::size_t iterator = begin; iterator < end; ++iterator) {
            if (gpu_tick >= ticks[iterator]) {
                if (completed_at[iterator] == in_flight) {
                    completed_at[iterator] = now;
                    continue;
                }
                if (completed_at[iterator] != never_used &&
                    now - completed_at[iterator] < APPLE_METAL4_COMPLETION_COOLDOWN) {
                    continue;
                }
                completed_at[iterator] = in_flight;
                ticks[iterator] = work_semaphore->CurrentTick();
                return iterator;
            }
        }
        return std::nullopt;
    };
#else
    const auto search = [this, &gpu_tick](std::size_t begin,
                                          std::size_t end) -> std::optional<std::size_t> {
        for (std::size_t iterator = begin; iterator < end; ++iterator) {
            if (gpu_tick >= ticks[iterator]) {
                ticks[iterator] = work_semaphore->CurrentTick();
                return iterator;
            }
        }
        return std::nullopt;
    };
#endif

    // Try to find a free resource from the hinted position to the end.
    auto found = search(hint_iterator, ticks.size());
    if (!found) {
        // Refresh semaphore to query updated results
        work_semaphore->Refresh();
        gpu_tick = work_semaphore->KnownGpuTick();
#ifdef __APPLE__
        now = std::chrono::steady_clock::now();
        last_refresh = now;
        stamp_completed(gpu_tick, now);
#endif
        found = search(hint_iterator, ticks.size());
    }
    if (!found) {
        // Search from beginning to the hinted position.
        found = search(0, hint_iterator);
#ifdef __APPLE__
        if (!found && ticks.size() >= grow_step * kMaxCooldownPoolMultiplier) {
            // If the pool has already grown and existing slots are GPU-complete and only waiting
            // out the brief Metal 4 cooldown, wait for the oldest cooling slot instead of growing
            // the pool without bound during high-frequency submission bursts.
            std::optional<std::size_t> oldest_cooling;
            for (std::size_t i = 0; i < ticks.size(); ++i) {
                if (gpu_tick >= ticks[i] && completed_at[i] != in_flight &&
                    completed_at[i] != never_used) {
                    if (!oldest_cooling || completed_at[i] < completed_at[*oldest_cooling]) {
                        oldest_cooling = i;
                    }
                }
            }
            if (oldest_cooling) {
                const auto elapsed = now - completed_at[*oldest_cooling];
                if (elapsed < APPLE_METAL4_COMPLETION_COOLDOWN) {
                    std::this_thread::sleep_for(APPLE_METAL4_COMPLETION_COOLDOWN - elapsed);
                }
                completed_at[*oldest_cooling] = in_flight;
                ticks[*oldest_cooling] = work_semaphore->CurrentTick();
                found = *oldest_cooling;
            }
        }
#endif
        if (!found) {
            // Both searches failed, the pool is full; handle it.
            const std::size_t free_resource = ManageOverflow();

#ifdef __APPLE__
            completed_at[free_resource] = in_flight;
#endif
            ticks[free_resource] = work_semaphore->CurrentTick();
            found = free_resource;
        }
    }

    // Free iterator is hinted to the resource after the one that's been commited.
    hint_iterator = (*found + 1) % ticks.size();
    return *found;
}

std::size_t ResourcePool::ManageOverflow() {
    const std::size_t old_capacity = ticks.size();
    ticks.resize(old_capacity + grow_step);
#ifdef __APPLE__
    completed_at.resize(old_capacity + grow_step, std::chrono::steady_clock::time_point::min());
#endif
    Allocate(old_capacity, old_capacity + grow_step);
    return old_capacity;
}

#ifdef __APPLE__
constexpr std::size_t COMMAND_BUFFER_POOL_SIZE = 16;
#else
constexpr std::size_t COMMAND_BUFFER_POOL_SIZE = 4;
#endif

CommandPool::CommandPool(const Instance& instance, Semaphore* work_semaphore)
    : ResourcePool{work_semaphore, COMMAND_BUFFER_POOL_SIZE}, instance{instance} {
    const vk::CommandPoolCreateInfo pool_create_info = {
        .flags = vk::CommandPoolCreateFlagBits::eTransient |
                 vk::CommandPoolCreateFlagBits::eResetCommandBuffer,
        .queueFamilyIndex = instance.GetGraphicsQueueFamilyIndex(),
    };
    const vk::Device device = instance.GetDevice();
    auto [pool_result, pool] = device.createCommandPoolUnique(pool_create_info);
    ASSERT_MSG(pool_result == vk::Result::eSuccess, "Failed to create command pool: {}",
               vk::to_string(pool_result));
    cmd_pool = std::move(pool);
    SetObjectName(device, *cmd_pool, "CommandPool");
}

CommandPool::~CommandPool() = default;

void CommandPool::Allocate(std::size_t begin, std::size_t end) {
    cmd_buffers.resize(end);

    const vk::CommandBufferAllocateInfo buffer_alloc_info = {
        .commandPool = *cmd_pool,
        .level = vk::CommandBufferLevel::ePrimary,
        .commandBufferCount = static_cast<u32>(end - begin),
    };

    const vk::Device device = instance.GetDevice();
    const auto result =
        device.allocateCommandBuffers(&buffer_alloc_info, cmd_buffers.data() + begin);
    ASSERT_MSG(result == vk::Result::eSuccess,
               "Failed to allocate {} command buffers (begin={}, end={}): {}", end - begin, begin,
               end, vk::to_string(result));

    for (std::size_t i = begin; i < end; ++i) {
        ASSERT_MSG(static_cast<bool>(cmd_buffers[i]),
                   "vkAllocateCommandBuffers returned VK_NULL_HANDLE at slot {} (pool size {})", i,
                   end);
        SetObjectName(device, cmd_buffers[i], "CommandPool: Command Buffer {}", i);
    }
}

vk::CommandBuffer CommandPool::Commit() {
    const std::size_t index = CommitResource();
    if (!cmd_buffers[index]) [[unlikely]] {
        LOG_ERROR(Render_Vulkan,
                  "CommandPool::Commit() detected null VkCommandBuffer at slot {} (size={}); "
                  "reallocating handle",
                  index, cmd_buffers.size());
        const vk::CommandBufferAllocateInfo buffer_alloc_info = {
            .commandPool = *cmd_pool,
            .level = vk::CommandBufferLevel::ePrimary,
            .commandBufferCount = 1,
        };
        const vk::Device device = instance.GetDevice();
        const auto result =
            device.allocateCommandBuffers(&buffer_alloc_info, &cmd_buffers[index]);
        ASSERT_MSG(result == vk::Result::eSuccess && static_cast<bool>(cmd_buffers[index]),
                   "Failed to reallocate null command buffer at slot {}: {}", index,
                   vk::to_string(result));
        SetObjectName(device, cmd_buffers[index], "CommandPool: Command Buffer {}", index);
    }
    return cmd_buffers[index];
}

DescriptorHeap::DescriptorHeap(const Instance& instance, Semaphore* work_semaphore_,
                               std::span<const vk::DescriptorPoolSize> pool_sizes_,
                               u32 descriptor_heap_count_)
    : device{instance.GetDevice()}, work_semaphore{work_semaphore_},
      descriptor_heap_count{descriptor_heap_count_}, pool_sizes{pool_sizes_} {
    CreateDescriptorPool();
}

DescriptorHeap::~DescriptorHeap() {
    device.destroyDescriptorPool(curr_pool);
    for (const auto& entry : pending_pools) {
        work_semaphore->Wait(entry.tick);
        device.destroyDescriptorPool(entry.pool);
    }
}

vk::DescriptorSet DescriptorHeap::Commit(vk::DescriptorSetLayout set_layout) {
    const u64 set_key = std::bit_cast<u64>(set_layout);
    const auto [it, _] = descriptor_sets.try_emplace(set_key);

    // Check if allocated sets exist and pick one.
    if (!it->second.empty()) {
        const auto desc_set = it->second.back();
        it.value().pop_back();
        return desc_set;
    }

    DescSetBatch desc_sets(DescriptorSetBatch);
    std::array<vk::DescriptorSetLayout, DescriptorSetBatch> layouts;
    layouts.fill(set_layout);

    vk::DescriptorSetAllocateInfo alloc_info = {
        .descriptorPool = curr_pool,
        .descriptorSetCount = DescriptorSetBatch,
        .pSetLayouts = layouts.data(),
    };

#ifdef __APPLE__
    // Stamp completed_at on finished pending pools during normal batch refills so they finish
    // cooling down BEFORE curr_pool overflows and recycle immediately instead of leaking pools.
    if (!pending_pools.empty() && work_semaphore->IsFree(pending_pools.front().tick)) {
        const auto now = std::chrono::steady_clock::now();
        for (auto& entry : pending_pools) {
            if (!work_semaphore->IsFree(entry.tick)) {
                break;
            }
            if (entry.completed_at.time_since_epoch().count() == 0) {
                entry.completed_at = now;
            }
        }
    }
#endif

    // Attempt to allocate the descriptor set batch.
    auto result = device.allocateDescriptorSets(&alloc_info, desc_sets.data());
    if (result == vk::Result::eSuccess) {
        const auto desc_set = desc_sets.back();
        desc_sets.pop_back();
        it.value() = std::move(desc_sets);
        return desc_set;
    }

    // The pool has run out. Record current tick and place it in pending list.
    ASSERT_MSG(result == vk::Result::eErrorOutOfPoolMemory ||
                   result == vk::Result::eErrorFragmentedPool,
               "Unexpected error during descriptor set allocation: {}", vk::to_string(result));
    pending_pools.push_back(PendingPool{curr_pool, work_semaphore->CurrentTick()});
    bool recycled = false;
#ifdef __APPLE__
    if (!work_semaphore->IsFree(pending_pools.front().tick)) {
        work_semaphore->Refresh();
    }
    const auto now = std::chrono::steady_clock::now();
    for (auto& entry : pending_pools) {
        if (!work_semaphore->IsFree(entry.tick)) {
            break;
        }
        if (entry.completed_at.time_since_epoch().count() == 0) {
            entry.completed_at = now;
        }
    }
    if (auto& front = pending_pools.front();
        work_semaphore->IsFree(front.tick) &&
        front.completed_at.time_since_epoch().count() != 0 &&
        now - front.completed_at >= APPLE_METAL4_COMPLETION_COOLDOWN) {
        curr_pool = front.pool;
        pending_pools.pop_front();
        const auto reset_result = device.resetDescriptorPool(curr_pool);
        ASSERT_MSG(reset_result == vk::Result::eSuccess,
                   "Unexpected error resetting descriptor pool: {}", vk::to_string(reset_result));
        recycled = true;
    }
#else
    if (const auto& front = pending_pools.front(); work_semaphore->IsFree(front.tick)) {
        curr_pool = front.pool;
        pending_pools.pop_front();

        const auto reset_result = device.resetDescriptorPool(curr_pool);
        ASSERT_MSG(reset_result == vk::Result::eSuccess,
                   "Unexpected error resetting descriptor pool: {}", vk::to_string(reset_result));
        recycled = true;
    }
#endif
    if (!recycled) {
        CreateDescriptorPool();
    }

    // Attempt to allocate again with fresh pool.
    alloc_info.descriptorPool = curr_pool;
    result = device.allocateDescriptorSets(&alloc_info, desc_sets.data());
    ASSERT_MSG(result == vk::Result::eSuccess,
               "Unexpected error during descriptor set allocation {}", vk::to_string(result));

    // We've changed pool so also reset descriptor batch cache.
    descriptor_sets.clear();
    const auto desc_set = desc_sets.back();
    desc_sets.pop_back();
    descriptor_sets[set_key] = std::move(desc_sets);
    return desc_set;
}

void DescriptorHeap::CreateDescriptorPool() {
    const vk::DescriptorPoolCreateInfo pool_info = {
        .flags = vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind,
        .maxSets = descriptor_heap_count,
        .poolSizeCount = static_cast<u32>(pool_sizes.size()),
        .pPoolSizes = pool_sizes.data(),
    };
    auto [pool_result, pool] = device.createDescriptorPool(pool_info);
    ASSERT_MSG(pool_result == vk::Result::eSuccess, "Failed to create descriptor pool: {}",
               vk::to_string(pool_result));
    curr_pool = pool;
}

} // namespace Vulkan
