#include "internal.hpp"
#include "registry.hpp"
#include "window.hpp"

#include <borealis/log.hpp>
#include "dusk/deko3d_policy.hpp"
#include "dusk/gfx.hpp"
#include "dusk/mods/loader/loader.hpp"
#include "mods/svc/gfx.h"

#include <aurora/gfx.hpp>
#include <aurora/webgpu.hpp>
#include <dolphin/gx/GXAurora.h>
#include <fmt/format.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <chrono>
#include <cstring>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "dusk/mods/svc/gfx_sync_stats.hpp"

namespace dusk::mods {
namespace {

// Oops! We forgot the FIFO thread exists. The design of this service isn't thread safe.
// Encounter said he'd fix it, this is the temporary workaround.
// aleks2 (renut.9): each sync is counted and timed per kind of call (gfx_sync_stats.hpp): the renut.8.1 tour saw 33
// explicit FIFO drains per frame costing the game thread 3.5-4.6 ms, the same in every place and preset.
std::atomic<uint64_t> s_syncCalls[kGfxSyncKinds];
std::atomic<uint64_t> s_syncWaitTicks[kGfxSyncKinds];
std::atomic<uint64_t> s_streamBytes[4];  // verts, indices, uniform, storage pushed by mods

void timed_sync(GfxSyncKind kind) {
    const auto start = std::chrono::steady_clock::now();
    AuroraGXSync();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - start).count();
    s_syncCalls[static_cast<size_t>(kind)].fetch_add(1, std::memory_order_relaxed);
    s_syncWaitTicks[static_cast<size_t>(kind)].fetch_add(static_cast<uint64_t>(ns), std::memory_order_relaxed);
}
#define OH_FUCK_SYNC_AT(kind) timed_sync(GfxSyncKind::kind);

// aleks2 (1.2.2): with the ordered path (perf-lab mod_gfx_sync = ordered, deko3d only; Aurora's lib/gfx/ordered.hpp) a
// stage hook, a layout query, streamed data, a draw and a compute pass no longer wait: they go into the command
// stream. resolve_pass, create_pass and the present targets give back or need the recorder itself, so they still do.
std::atomic<uint64_t> s_orderedCalls[kGfxSyncKinds];

void count_ordered(GfxSyncKind kind) {
    s_orderedCalls[static_cast<size_t>(kind)].fetch_add(1, std::memory_order_relaxed);
}

constexpr borealis::Log Log{"dusk::mods::gfx"};

enum class GfxSlotKind : uint8_t {
    DrawType,
    StageHook,
    ComputeType,
    PresentTarget,
};

enum class GfxStreamBuffer : uint8_t {
    Verts,
    Indices,
    Uniform,
    Storage,
};

enum class PresentTargetStatus : uint8_t {
    Pending,
    Ready,
    TransientUnavailable,
    Lost,
    Error,
};

struct PresentTargetState {
    wgpu::Surface surface;
    wgpu::SurfaceConfiguration configuration;
    wgpu::Texture currentTexture;
    wgpu::TextureView currentView;
    std::atomic<PresentTargetStatus> status = PresentTargetStatus::Pending;
    bool configured = false;
    bool presentPending = false;
    bool vsync = true;
};

bool present_target_failed(const std::shared_ptr<PresentTargetState>& state) {
    if (state == nullptr) {
        return true;
    }
    const auto status = state->status.load(std::memory_order_acquire);
    return status == PresentTargetStatus::Lost || status == PresentTargetStatus::Error;
}

struct GfxSlot {
    GfxSlotKind kind = GfxSlotKind::DrawType;
    ModContext* ownerContext = nullptr;
    std::string ownerId;
    void* userData = nullptr;

    GfxDrawFn drawFn = nullptr;
    aurora::gfx::DrawTypeId auroraDrawId = aurora::gfx::InvalidDrawType;

    GfxStageFn stageFn = nullptr;
    GfxStage stage = GFX_STAGE_SCENE_AFTER_TERRAIN;

    GfxComputeFn computeFn = nullptr;
    aurora::gfx::EncoderTaskId auroraTaskId = aurora::gfx::InvalidEncoderTask;

    GfxPresentFn presentFn = nullptr;
    std::shared_ptr<PresentTargetState> presentState;
    WindowHandle window = 0;
    uint32_t targetWidth = 0;
    uint32_t targetHeight = 0;
    WGPUTextureUsage targetUsage = WGPUTextureUsage_RenderAttachment;
    WGPUTextureFormat preferredFormat = WGPUTextureFormat_Undefined;
    WGPUCompositeAlphaMode preferredAlphaMode = WGPUCompositeAlphaMode_Auto;
    uint32_t lastPresentFrame = UINT32_MAX;
};

struct WorkerFailure {
    std::string modId;
    std::string message;
};

std::mutex s_mutex;
using GfxSlotMap = svc::SlotMap<GfxSlot>;
GfxSlotMap s_slots;
std::vector<WorkerFailure> s_workerFailures;
bool s_modOffscreenOpen = false;
// v1.1: mods whose callback did something deko3d could not (Aurora's dk_modgfx.cpp counted it); noted on the
// game thread by gfx_frame_begin, and the next start uses Vulkan for them
std::vector<std::string> s_dekoMisses;

void note_deko_miss(uint32_t before, const std::string& ownerId) {
    if (!deko3d_policy::deko3d_running() || deko3d_policy::modgfx_failures() == before) [[likely]] {
        return;
    }
    std::lock_guard lock{s_mutex};
    if (std::find(s_dekoMisses.begin(), s_dekoMisses.end(), ownerId) == s_dekoMisses.end()) {
        s_dekoMisses.push_back(ownerId);
    }
}

GfxSlotMap::Entry* resolve_entry_locked(uint64_t handle, GfxSlotKind kind) {
    auto* entry = s_slots.find(handle);
    if (entry == nullptr || entry->value.kind != kind) {
        return nullptr;
    }
    return entry;
}

GfxSlot* resolve_slot_locked(uint64_t handle, GfxSlotKind kind) {
    auto* entry = resolve_entry_locked(handle, kind);
    return entry != nullptr ? &entry->value : nullptr;
}

GfxSlot* resolve_owned_slot_locked(LoadedMod& mod, uint64_t handle, GfxSlotKind kind) {
    auto* entry = s_slots.find_owned(handle, mod);
    if (entry == nullptr || entry->value.kind != kind) {
        return nullptr;
    }
    return &entry->value;
}

void take_mod_types_locked(LoadedMod& owner, std::vector<aurora::gfx::DrawTypeId>& drawIds,
    std::vector<aurora::gfx::EncoderTaskId>& taskIds) {
    std::vector<uint64_t> drawHandles;
    std::vector<uint64_t> taskHandles;
    s_slots.for_each([&](uint64_t handle, const auto& entry) {
        if (entry.owner != &owner) {
            return;
        }
        const auto& slot = entry.value;
        if (slot.kind == GfxSlotKind::DrawType && slot.auroraDrawId != aurora::gfx::InvalidDrawType)
        {
            drawHandles.push_back(handle);
        } else if ((slot.kind == GfxSlotKind::ComputeType ||
                       slot.kind == GfxSlotKind::PresentTarget) &&
                   slot.auroraTaskId != aurora::gfx::InvalidEncoderTask)
        {
            taskHandles.push_back(handle);
        }
    });
    for (const auto handle : drawHandles) {
        auto* entry = s_slots.find(handle);
        drawIds.push_back(std::exchange(entry->value.auroraDrawId, aurora::gfx::InvalidDrawType));
    }
    for (const auto handle : taskHandles) {
        auto* entry = s_slots.find(handle);
        taskIds.push_back(
            std::exchange(entry->value.auroraTaskId, aurora::gfx::InvalidEncoderTask));
    }
}

void unregister_aurora_types(const std::vector<aurora::gfx::DrawTypeId>& drawIds,
    const std::vector<aurora::gfx::EncoderTaskId>& taskIds) {
    for (const auto id : drawIds) {
        aurora::gfx::unregister_draw_type(id);
    }
    for (const auto id : taskIds) {
        aurora::gfx::unregister_encoder_task_type(id);
    }
}

void gfx_mod_deactivating(LoadedMod& mod) {
    std::vector<aurora::gfx::DrawTypeId> drawIds;
    std::vector<aurora::gfx::EncoderTaskId> taskIds;
    {
        std::lock_guard lock{s_mutex};
        take_mod_types_locked(mod, drawIds, taskIds);
    }
    unregister_aurora_types(drawIds, taskIds);
    if (!drawIds.empty() || !taskIds.empty()) {
        aurora::gfx::synchronize();
    }
}

GfxAttachmentSemantic gfx_attachment_semantic(aurora::gfx::ColorAttachmentSemantic semantic) {
    switch (semantic) {
    case aurora::gfx::ColorAttachmentSemantic::SceneColor:
        return GFX_ATTACHMENT_SCENE_COLOR;
    case aurora::gfx::ColorAttachmentSemantic::Normal:
        return GFX_ATTACHMENT_NORMAL;
    case aurora::gfx::ColorAttachmentSemantic::Auxiliary:
        return GFX_ATTACHMENT_AUXILIARY;
    }
    return GFX_ATTACHMENT_AUXILIARY;
}

GfxRenderTargetLayout gfx_render_target_layout(const aurora::gfx::RenderTargetLayout& layout) {
    GfxRenderTargetLayout result = GFX_RENDER_TARGET_LAYOUT_INIT;
    result.key = layout.key;
    result.color_attachment_count =
        std::min<uint32_t>(layout.colorAttachmentCount, GFX_MAX_COLOR_ATTACHMENTS);
    for (uint32_t i = 0; i < result.color_attachment_count; ++i) {
        result.color_attachments[i] = {
            .semantic = gfx_attachment_semantic(layout.colorAttachments[i].semantic),
            .format = static_cast<WGPUTextureFormat>(layout.colorAttachments[i].format),
            .width = layout.colorAttachments[i].width,
            .height = layout.colorAttachments[i].height,
        };
    }
    result.depth_stencil_format = static_cast<WGPUTextureFormat>(layout.depthStencilFormat);
    result.sample_count = layout.sampleCount;
    return result;
}

void draw_trampoline(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass,
    const void* payload, size_t payloadSize, void* userdata) {
    const auto handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(userdata));
    GfxDrawFn fn = nullptr;
    void* userData = nullptr;
    ModContext* modContext = nullptr;
    std::string ownerId;
    {
        std::lock_guard lock{s_mutex};
        auto* entry = resolve_entry_locked(handle, GfxSlotKind::DrawType);
        if (entry == nullptr) {
            return;
        }
        const auto& slot = entry->value;
        fn = slot.drawFn;
        userData = slot.userData;
        modContext = slot.ownerContext;
        ownerId = slot.ownerId;
    }

    GfxDrawContext drawContext{
        .struct_size = sizeof(GfxDrawContext),
        .device = ctx.device.Get(),
        .queue = ctx.queue.Get(),
        .pass = pass.Get(),
        .vertex_buffer = ctx.vertexBuffer.Get(),
        .index_buffer = ctx.indexBuffer.Get(),
        .uniform_buffer = ctx.uniformBuffer.Get(),
        .storage_buffer = ctx.storageBuffer.Get(),
        .color_format = static_cast<WGPUTextureFormat>(
            ctx.layout.colorAttachments[GFX_SCENE_COLOR_ATTACHMENT_INDEX].format),
        .depth_format = static_cast<WGPUTextureFormat>(ctx.layout.depthStencilFormat),
        .sample_count = ctx.layout.sampleCount,
        .uses_reversed_z = aurora::gfx::uses_reversed_z(),
        .layout = gfx_render_target_layout(ctx.layout),
    };

    std::string failure;
    const uint32_t dekoBefore = deko3d_policy::modgfx_failures();
    try {
        fn(modContext, &drawContext, payload, payloadSize, userData);
        note_deko_miss(dekoBefore, ownerId);
        return;
    } catch (const std::exception& e) {
        failure = fmt::format("exception in gfx draw callback: {}", e.what());
    } catch (...) {
        failure = "unknown exception in gfx draw callback";
    }

    std::lock_guard lock{s_mutex};
    WorkerFailure record{
        .modId = std::move(ownerId),
        .message = std::move(failure),
    };
    s_workerFailures.push_back(std::move(record));
}

void compute_trampoline(const aurora::gfx::EncoderTaskContext& ctx, const wgpu::CommandEncoder& cmd,
    const void* payload, size_t payloadSize, void* userdata) {
    const auto handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(userdata));
    GfxComputeFn fn = nullptr;
    void* userData = nullptr;
    ModContext* modContext = nullptr;
    std::string ownerId;
    {
        std::lock_guard lock{s_mutex};
        auto* entry = resolve_entry_locked(handle, GfxSlotKind::ComputeType);
        if (entry == nullptr) {
            return;
        }
        const auto& slot = entry->value;
        fn = slot.computeFn;
        userData = slot.userData;
        modContext = slot.ownerContext;
        ownerId = slot.ownerId;
    }

    GfxComputeContext computeContext{
        .struct_size = sizeof(GfxComputeContext),
        .device = ctx.device.Get(),
        .queue = ctx.queue.Get(),
        .encoder = cmd.Get(),
        .vertex_buffer = ctx.vertexBuffer.Get(),
        .index_buffer = ctx.indexBuffer.Get(),
        .uniform_buffer = ctx.uniformBuffer.Get(),
        .storage_buffer = ctx.storageBuffer.Get(),
    };

    std::string failure;
    const uint32_t dekoBefore = deko3d_policy::modgfx_failures();
    try {
        fn(modContext, &computeContext, payload, payloadSize, userData);
        note_deko_miss(dekoBefore, ownerId);
        return;
    } catch (const std::exception& e) {
        failure = fmt::format("exception in gfx compute callback: {}", e.what());
    } catch (...) {
        failure = "unknown exception in gfx compute callback";
    }

    std::lock_guard lock{s_mutex};
    WorkerFailure record{
        .modId = std::move(ownerId),
        .message = std::move(failure),
    };
    s_workerFailures.push_back(std::move(record));
}

template <typename T>
bool contains(const T* values, size_t count, T value) {
    for (size_t i = 0; i < count; ++i) {
        if (values[i] == value) {
            return true;
        }
    }
    return false;
}

bool configure_present_target(const std::shared_ptr<PresentTargetState>& state,
    const aurora::gfx::EncoderTaskContext& ctx, uint32_t width, uint32_t height,
    WGPUTextureUsage requestedUsage, WGPUTextureFormat preferredFormat,
    WGPUCompositeAlphaMode preferredAlphaMode, bool vsync) {
    if (width == 0 || height == 0) {
        state->status.store(PresentTargetStatus::TransientUnavailable, std::memory_order_release);
        return false;
    }
    if (!state->surface) {
        state->status.store(PresentTargetStatus::Error, std::memory_order_release);
        return false;
    }

    const auto adapter = ctx.device.GetAdapter();
    wgpu::SurfaceCapabilities capabilities;
    if (!adapter ||
        state->surface.GetCapabilities(adapter, &capabilities) != wgpu::Status::Success ||
        capabilities.formatCount == 0 || capabilities.presentModeCount == 0 ||
        capabilities.alphaModeCount == 0)
    {
        state->status.store(PresentTargetStatus::Error, std::memory_order_release);
        return false;
    }

    auto format = static_cast<wgpu::TextureFormat>(preferredFormat);
    if (format == wgpu::TextureFormat::Undefined ||
        !contains(capabilities.formats, capabilities.formatCount, format))
    {
        format = aurora::gfx::color_format();
    }
    if (format == wgpu::TextureFormat::Undefined ||
        !contains(capabilities.formats, capabilities.formatCount, format))
    {
        format = capabilities.formats[0];
    }

    const auto presentMode = aurora::webgpu::select_present_mode(capabilities);

    auto alphaMode = static_cast<wgpu::CompositeAlphaMode>(preferredAlphaMode);
    if (alphaMode != wgpu::CompositeAlphaMode::Auto &&
        !contains(capabilities.alphaModes, capabilities.alphaModeCount, alphaMode))
    {
        alphaMode = capabilities.alphaModes[0];
    }

    auto usage = static_cast<wgpu::TextureUsage>(requestedUsage);
    if (usage == wgpu::TextureUsage::None) {
        usage = wgpu::TextureUsage::RenderAttachment;
    }
    if ((usage & wgpu::TextureUsage::RenderAttachment) == wgpu::TextureUsage::None ||
        (usage & ~capabilities.usages) != wgpu::TextureUsage::None)
    {
        state->status.store(PresentTargetStatus::Error, std::memory_order_release);
        return false;
    }

    state->configuration = wgpu::SurfaceConfiguration{
        .device = ctx.device,
        .format = format,
        .usage = usage,
        .width = width,
        .height = height,
        .alphaMode = alphaMode,
        .presentMode = presentMode,
    };
    state->surface.Configure(&state->configuration);
    state->configured = true;
    state->vsync = vsync;
    state->status.store(PresentTargetStatus::Pending, std::memory_order_release);
    return true;
}

void present_trampoline(const aurora::gfx::EncoderTaskContext& ctx, const wgpu::CommandEncoder& cmd,
    const void* payload, size_t payloadSize, void* userdata) {
    const auto handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(userdata));
    GfxPresentFn fn = nullptr;
    void* userData = nullptr;
    ModContext* modContext = nullptr;
    std::string ownerId;
    std::shared_ptr<PresentTargetState> state;
    uint32_t width = 0;
    uint32_t height = 0;
    WGPUTextureUsage usage = WGPUTextureUsage_RenderAttachment;
    WGPUTextureFormat preferredFormat = WGPUTextureFormat_Undefined;
    WGPUCompositeAlphaMode preferredAlphaMode = WGPUCompositeAlphaMode_Auto;
    {
        std::lock_guard lock{s_mutex};
        auto* entry = resolve_entry_locked(handle, GfxSlotKind::PresentTarget);
        if (entry == nullptr) {
            return;
        }
        const auto& slot = entry->value;
        fn = slot.presentFn;
        userData = slot.userData;
        modContext = slot.ownerContext;
        ownerId = slot.ownerId;
        state = slot.presentState;
        width = slot.targetWidth;
        height = slot.targetHeight;
        usage = slot.targetUsage;
        preferredFormat = slot.preferredFormat;
        preferredAlphaMode = slot.preferredAlphaMode;
    }
    if (fn == nullptr || state == nullptr || present_target_failed(state)) {
        return;
    }

    state->presentPending = false;
    state->currentView = {};
    state->currentTexture = {};
    const bool vsync = aurora::webgpu::vsync_enabled();
    if (!state->configured || state->configuration.width != width ||
        state->configuration.height != height || state->vsync != vsync)
    {
        if (!configure_present_target(
                state, ctx, width, height, usage, preferredFormat, preferredAlphaMode, vsync))
        {
            return;
        }
    }

    wgpu::SurfaceTexture surfaceTexture;
    state->surface.GetCurrentTexture(&surfaceTexture);
    if (surfaceTexture.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal &&
        surfaceTexture.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal)
    {
        if (surfaceTexture.status == wgpu::SurfaceGetCurrentTextureStatus::Lost) {
            state->status.store(PresentTargetStatus::Lost, std::memory_order_release);
            state->configured = false;
        } else if (surfaceTexture.status == wgpu::SurfaceGetCurrentTextureStatus::Outdated) {
            state->status.store(
                PresentTargetStatus::TransientUnavailable, std::memory_order_release);
            state->configured = false;
        } else if (surfaceTexture.status == wgpu::SurfaceGetCurrentTextureStatus::Error) {
            state->status.store(PresentTargetStatus::Error, std::memory_order_release);
            state->configured = false;
        } else {
            state->status.store(
                PresentTargetStatus::TransientUnavailable, std::memory_order_release);
        }
        return;
    }

    state->currentTexture = std::move(surfaceTexture.texture);
    state->currentView = state->currentTexture.CreateView();
    if (!state->currentTexture || !state->currentView) {
        state->status.store(PresentTargetStatus::Error, std::memory_order_release);
        return;
    }

    const GfxPresentContext presentContext{
        .struct_size = sizeof(GfxPresentContext),
        .device = ctx.device.Get(),
        .queue = ctx.queue.Get(),
        .encoder = cmd.Get(),
        .target_texture = state->currentTexture.Get(),
        .target_view = state->currentView.Get(),
        .target_format = static_cast<WGPUTextureFormat>(state->configuration.format),
        .target_width = width,
        .target_height = height,
        .vertex_buffer = ctx.vertexBuffer.Get(),
        .index_buffer = ctx.indexBuffer.Get(),
        .uniform_buffer = ctx.uniformBuffer.Get(),
        .storage_buffer = ctx.storageBuffer.Get(),
    };

    std::string failure;
    try {
        fn(modContext, &presentContext, payload, payloadSize, userData);
        state->presentPending = true;
        state->status.store(PresentTargetStatus::Ready, std::memory_order_release);
        if (surfaceTexture.status == wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal) {
            state->configured = false;
        }
        return;
    } catch (const std::exception& e) {
        failure = fmt::format("exception in gfx present callback: {}", e.what());
    } catch (...) {
        failure = "unknown exception in gfx present callback";
    }

    state->presentPending = false;
    state->status.store(PresentTargetStatus::Error, std::memory_order_release);
    std::lock_guard lock{s_mutex};
    s_workerFailures.push_back(WorkerFailure{
        .modId = std::move(ownerId),
        .message = std::move(failure),
    });
}

void present_after_submit_trampoline(
    const aurora::gfx::EncoderTaskCompletionContext&, const void*, size_t, void* userdata) {
    const auto handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(userdata));
    std::shared_ptr<PresentTargetState> state;
    {
        std::lock_guard lock{s_mutex};
        const auto* entry = resolve_entry_locked(handle, GfxSlotKind::PresentTarget);
        if (entry == nullptr) {
            return;
        }
        state = entry->value.presentState;
    }
    if (state == nullptr || !state->presentPending) {
        return;
    }

    const bool presented = state->surface.Present();
    state->presentPending = false;
    state->currentView = {};
    state->currentTexture = {};
    if (!presented) {
        state->configured = false;
        state->status.store(PresentTargetStatus::Error, std::memory_order_release);
    }
}

}  // namespace

ModResult gfx_register_draw_type(
    LoadedMod& mod, const char* label, GfxDrawFn draw, void* userData, uint64_t& outHandle) {
    outHandle = 0;

    uint64_t handle = 0;
    {
        std::lock_guard lock{s_mutex};
        handle = s_slots.emplace(mod, GfxSlot{
                                          .kind = GfxSlotKind::DrawType,
                                          .ownerContext = mod.context.get(),
                                          .ownerId = mod.metadata.id,
                                          .userData = userData,
                                          .drawFn = draw,
                                      });
    }

    const auto auroraId = aurora::gfx::register_draw_type(aurora::gfx::DrawTypeDescriptor{
        .label = label,
        .draw = draw_trampoline,
        .userdata = reinterpret_cast<void*>(static_cast<uintptr_t>(handle)),
    });
    if (auroraId == aurora::gfx::InvalidDrawType) {
        std::lock_guard lock{s_mutex};
        s_slots.erase_owned(handle, mod);
        return MOD_ERROR;
    }

    {
        std::lock_guard lock{s_mutex};
        if (auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::DrawType)) {
            slot->auroraDrawId = auroraId;
        }
    }
    outHandle = handle;
    return MOD_OK;
}

ModResult gfx_unregister_draw_type(LoadedMod& mod, uint64_t handle) {
    aurora::gfx::DrawTypeId auroraId = aurora::gfx::InvalidDrawType;
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::DrawType);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        auroraId = slot->auroraDrawId;
        s_slots.erase_owned(handle, mod);
    }
    aurora::gfx::unregister_draw_type(auroraId);
    return MOD_OK;
}

ModResult gfx_push_draw(LoadedMod& mod, uint64_t handle, const void* payload, size_t payloadSize) {
    aurora::gfx::DrawTypeId auroraId = aurora::gfx::InvalidDrawType;
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::DrawType);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        auroraId = slot->auroraDrawId;
    }
    if (aurora::gfx::push_custom_draw_ordered(auroraId, payload, payloadSize)) {
        count_ordered(GfxSyncKind::Draw);
        return MOD_OK;
    }
    timed_sync(GfxSyncKind::Draw);
    if (!aurora::gfx::push_custom_draw(auroraId, payload, payloadSize)) {
        return MOD_UNAVAILABLE;
    }
    return MOD_OK;
}

ModResult gfx_push_stream(
    GfxStreamBuffer buffer, const void* data, size_t size, size_t alignment, GfxRange& outRange) {
    aurora::gfx::Range range;
    const auto* bytes = static_cast<const uint8_t*>(data);
    bool ordered = false;
    GfxSyncKind kind = GfxSyncKind::Verts;
    switch (buffer) {
    case GfxStreamBuffer::Verts:
        ordered = aurora::gfx::push_verts_ordered(bytes, size, alignment, range);
        break;
    case GfxStreamBuffer::Indices:
        kind = GfxSyncKind::Indices;
        ordered = aurora::gfx::push_indices_ordered(bytes, size, alignment, range);
        break;
    case GfxStreamBuffer::Uniform:
        kind = GfxSyncKind::Uniform;
        ordered = aurora::gfx::push_uniform_ordered(bytes, size, range);
        break;
    case GfxStreamBuffer::Storage:
        kind = GfxSyncKind::Storage;
        ordered = aurora::gfx::push_storage_ordered(bytes, size, range);
        break;
    }
    if (ordered) {
        count_ordered(kind);
        s_streamBytes[static_cast<size_t>(buffer)].fetch_add(size, std::memory_order_relaxed);
        outRange = GfxRange{.offset = range.offset, .size = range.size};
        return MOD_OK;
    }
    timed_sync(kind);
    switch (buffer) {
    case GfxStreamBuffer::Verts:
        range = aurora::gfx::push_verts(bytes, size, alignment);
        break;
    case GfxStreamBuffer::Indices:
        range = aurora::gfx::push_indices(bytes, size, alignment);
        break;
    case GfxStreamBuffer::Uniform:
        range = aurora::gfx::push_uniform(bytes, size);
        break;
    case GfxStreamBuffer::Storage:
        range = aurora::gfx::push_storage(bytes, size);
        break;
    }
    s_streamBytes[static_cast<size_t>(buffer)].fetch_add(size, std::memory_order_relaxed);  // renut.9 probe
    if (range.size == 0) {
        return MOD_UNAVAILABLE;
    }
    outRange = GfxRange{.offset = range.offset, .size = range.size};
    return MOD_OK;
}

ModResult gfx_register_stage_hook(
    LoadedMod& mod, GfxStage stage, GfxStageFn callback, void* userData, uint64_t& outHandle) {
    outHandle = 0;
    std::lock_guard lock{s_mutex};
    outHandle = s_slots.emplace(mod, GfxSlot{
                                         .kind = GfxSlotKind::StageHook,
                                         .ownerContext = mod.context.get(),
                                         .ownerId = mod.metadata.id,
                                         .userData = userData,
                                         .stageFn = callback,
                                         .stage = stage,
                                     });
    return MOD_OK;
}

ModResult gfx_unregister_stage_hook(LoadedMod& mod, uint64_t handle) {
    std::lock_guard lock{s_mutex};
    auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::StageHook);
    if (slot == nullptr) {
        return MOD_INVALID_ARGUMENT;
    }
    s_slots.erase_owned(handle, mod);
    return MOD_OK;
}

ModResult gfx_resolve_pass(LoadedMod& mod, const GfxResolveDesc& desc, GfxResolvedTargets& out) {
    out = GfxResolvedTargets{.struct_size = sizeof(GfxResolvedTargets)};
    if (aurora::gfx::is_offscreen() && !s_modOffscreenOpen) {
        Log.error(
            "[{}] resolve_pass: the active offscreen pass belongs to the game", mod.metadata.id);
        return MOD_UNAVAILABLE;
    }
    const bool closesModOffscreen = s_modOffscreenOpen;

    aurora::gfx::ResolvedTargets resolved;
    if (!aurora::gfx::resolve_pass(
            aurora::gfx::ResolveDesc{
                .color = desc.color,
                .depth = desc.depth,
                .normal = desc.normal != 0,
            },
            resolved))
    {
        return MOD_UNAVAILABLE;
    }
    if (closesModOffscreen) {
        s_modOffscreenOpen = false;
    }

    out.color = resolved.color.Get();
    out.depth = resolved.depth.Get();
    out.color_format = static_cast<WGPUTextureFormat>(resolved.colorFormat);
    out.width = resolved.width;
    out.height = resolved.height;
    out.normal = resolved.normal.Get();

    out.colorTexture = resolved.colorTexture.Get();
    out.depthTexture = resolved.depthTexture.Get();
    out.normalTexture = resolved.normalTexture.Get();
    return MOD_OK;
}

ModResult gfx_create_pass(LoadedMod& mod, uint32_t width, uint32_t height) {
    if (aurora::gfx::is_offscreen()) {
        Log.error("[{}] create_pass: an offscreen pass is already active", mod.metadata.id);
        return MOD_UNAVAILABLE;
    }
    if (!aurora::gfx::create_pass(width, height)) {
        return MOD_UNAVAILABLE;
    }
    s_modOffscreenOpen = true;
    return MOD_OK;
}

ModResult gfx_register_compute_type(
    LoadedMod& mod, const char* label, GfxComputeFn callback, void* userData, uint64_t& outHandle) {
    outHandle = 0;

    uint64_t handle = 0;
    {
        std::lock_guard lock{s_mutex};
        handle = s_slots.emplace(mod, GfxSlot{
                                          .kind = GfxSlotKind::ComputeType,
                                          .ownerContext = mod.context.get(),
                                          .ownerId = mod.metadata.id,
                                          .userData = userData,
                                          .computeFn = callback,
                                      });
    }

    const auto auroraId =
        aurora::gfx::register_encoder_task_type(aurora::gfx::EncoderTaskDescriptor{
            .label = label,
            .callback = compute_trampoline,
            .userdata = reinterpret_cast<void*>(static_cast<uintptr_t>(handle)),
        });
    if (auroraId == aurora::gfx::InvalidEncoderTask) {
        std::lock_guard lock{s_mutex};
        s_slots.erase_owned(handle, mod);
        return MOD_ERROR;
    }

    {
        std::lock_guard lock{s_mutex};
        if (auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::ComputeType)) {
            slot->auroraTaskId = auroraId;
        }
    }
    outHandle = handle;
    return MOD_OK;
}

ModResult gfx_unregister_compute_type(LoadedMod& mod, uint64_t handle) {
    aurora::gfx::EncoderTaskId auroraId = aurora::gfx::InvalidEncoderTask;
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::ComputeType);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        auroraId = slot->auroraTaskId;
        s_slots.erase_owned(handle, mod);
    }
    aurora::gfx::unregister_encoder_task_type(auroraId);
    return MOD_OK;
}

ModResult gfx_push_compute(
    LoadedMod& mod, uint64_t handle, const void* payload, size_t payloadSize) {
    aurora::gfx::EncoderTaskId auroraId = aurora::gfx::InvalidEncoderTask;
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::ComputeType);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        auroraId = slot->auroraTaskId;
    }
    if (aurora::gfx::push_encoder_task_ordered(auroraId, payload, payloadSize)) {
        count_ordered(GfxSyncKind::Compute);
        return MOD_OK;
    }
    timed_sync(GfxSyncKind::Compute);
    if (!aurora::gfx::push_encoder_task(auroraId, payload, payloadSize)) {
        return MOD_UNAVAILABLE;
    }
    return MOD_OK;
}

ModResult gfx_register_present_target(LoadedMod& mod, wgpu::Surface surface, WindowHandle window,
    const GfxPresentTargetDesc& desc, uint64_t& outHandle) {
    outHandle = 0;
    auto state = std::make_shared<PresentTargetState>();
    state->surface = std::move(surface);

    uint64_t handle = 0;
    {
        std::lock_guard lock{s_mutex};
        handle = s_slots.emplace(mod, GfxSlot{
                                          .kind = GfxSlotKind::PresentTarget,
                                          .ownerContext = mod.context.get(),
                                          .ownerId = mod.metadata.id,
                                          .userData = desc.user_data,
                                          .presentFn = desc.render,
                                          .presentState = state,
                                          .window = window,
                                          .targetWidth = desc.width,
                                          .targetHeight = desc.height,
                                          .targetUsage = desc.usage == WGPUTextureUsage_None ?
                                                             WGPUTextureUsage_RenderAttachment :
                                                             desc.usage,
                                          .preferredFormat = desc.preferred_format,
                                          .preferredAlphaMode = desc.preferred_alpha_mode,
                                      });
    }

    const auto auroraId =
        aurora::gfx::register_encoder_task_type(aurora::gfx::EncoderTaskDescriptor{
            .label = desc.label,
            .callback = present_trampoline,
            .userdata = reinterpret_cast<void*>(static_cast<uintptr_t>(handle)),
            .afterSubmit = present_after_submit_trampoline,
        });
    if (auroraId == aurora::gfx::InvalidEncoderTask) {
        std::lock_guard lock{s_mutex};
        s_slots.erase_owned(handle, mod);
        return MOD_ERROR;
    }

    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::PresentTarget);
        if (slot == nullptr) {
            aurora::gfx::unregister_encoder_task_type(auroraId);
            return MOD_ERROR;
        }
        slot->auroraTaskId = auroraId;
    }
    outHandle = handle;
    return MOD_OK;
}

ModResult gfx_unregister_present_target(LoadedMod& mod, uint64_t handle) {
    aurora::gfx::EncoderTaskId auroraId = aurora::gfx::InvalidEncoderTask;
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::PresentTarget);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        auroraId = slot->auroraTaskId;
    }

    if (auroraId != aurora::gfx::InvalidEncoderTask) {
        aurora::gfx::unregister_encoder_task_type(auroraId);
        aurora::gfx::synchronize();
    }

    std::optional<GfxSlotMap::Entry> removed;
    {
        std::lock_guard lock{s_mutex};
        removed = s_slots.take_owned(handle, mod);
    }
    if (!removed.has_value()) {
        return MOD_INVALID_ARGUMENT;
    }
    if (removed->value.presentState != nullptr && removed->value.presentState->configured) {
        removed->value.presentState->surface.Unconfigure();
    }
    if (removed->value.window != 0) {
        svc::window_release_for_graphics(mod, removed->value.window);
    }
    return MOD_OK;
}

ModResult gfx_resize_present_target(
    LoadedMod& mod, uint64_t handle, uint32_t width, uint32_t height) {
    std::lock_guard lock{s_mutex};
    auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::PresentTarget);
    if (slot == nullptr || width == 0 || height == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    if (slot->window != 0) {
        return MOD_UNSUPPORTED;
    }
    slot->targetWidth = width;
    slot->targetHeight = height;
    return MOD_OK;
}

ModResult gfx_push_present(
    LoadedMod& mod, uint64_t handle, const void* payload, size_t payloadSize) {
    if (deko3d_policy::deko3d_running()) [[unlikely]] {  // aleks2 (deko3d rc12): deko3d does not run it
        deko3d_policy::note_gfx_mod(mod.metadata.id, mod.metadata.name, "a present");
    }
    WindowHandle window = 0;
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::PresentTarget);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        if (present_target_failed(slot->presentState)) {
            return MOD_ERROR;
        }
        window = slot->window;
    }

    uint32_t width = 0;
    uint32_t height = 0;
    if (window != 0 && !svc::window_get_pixel_size(mod, window, width, height)) {
        return MOD_UNAVAILABLE;
    }

    aurora::gfx::EncoderTaskId auroraId = aurora::gfx::InvalidEncoderTask;
    const uint32_t frame = aurora::gfx::current_frame();
    {
        std::lock_guard lock{s_mutex};
        auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::PresentTarget);
        if (slot == nullptr) {
            return MOD_INVALID_ARGUMENT;
        }
        if (present_target_failed(slot->presentState)) {
            return MOD_ERROR;
        }
        if (slot->lastPresentFrame == frame) {
            return MOD_CONFLICT;
        }
        if (window != 0) {
            slot->targetWidth = width;
            slot->targetHeight = height;
        }
        auroraId = slot->auroraTaskId;
    }
    if (!aurora::gfx::push_encoder_task(auroraId, payload, payloadSize)) {
        return MOD_UNAVAILABLE;
    }
    {
        std::lock_guard lock{s_mutex};
        if (auto* slot = resolve_owned_slot_locked(mod, handle, GfxSlotKind::PresentTarget)) {
            slot->lastPresentFrame = frame;
        }
    }
    return MOD_OK;
}

void gfx_run_stage(
    GfxStage stage, const view_class* gameView, const view_port_class* gameViewport) {
    struct StageEntry {
        uint64_t handle;
        GfxStageFn fn;
        void* userData;
        ModContext* context;
        LoadedMod* owner;
    };

    std::vector<StageEntry> entries;
    {
        std::lock_guard lock{s_mutex};
        s_slots.for_each([&](uint64_t handle, const auto& slotEntry) {
            const auto& slot = slotEntry.value;
            if (slot.kind == GfxSlotKind::StageHook && slot.stage == stage) {
                entries.push_back(StageEntry{
                    .handle = handle,
                    .fn = slot.stageFn,
                    .userData = slot.userData,
                    .context = slot.ownerContext,
                    .owner = slotEntry.owner,
                });
            }
        });
    }
    if (entries.empty()) {
        return;
    }

    const GfxStageContext stageContext{
        .struct_size = sizeof(GfxStageContext),
        .stage = stage,
        .game_view = gameView,
        .game_viewport = gameViewport,
    };

    // Ordered: only what GX still holds back is written, so the hook's commands land after it, as with the drain.
    if (aurora::gfx::ordered_available()) {
        GXFlush();
        count_ordered(GfxSyncKind::StageBefore);
    } else {
        timed_sync(GfxSyncKind::StageBefore);
    }
    for (const auto& entry : entries) {
        {
            std::lock_guard lock{s_mutex};
            if (resolve_slot_locked(entry.handle, GfxSlotKind::StageHook) == nullptr) {
                continue;
            }
        }
        if (!entry.owner->active) {
            continue;
        }

        // Ordered: the state at the point the stream has been written to; else the recorder's, just drained.
        const bool ordered = aurora::gfx::ordered_available();
        const bool wasOffscreen =
            ordered ? aurora::gfx::offscreen_at_write_point() : aurora::gfx::is_offscreen();
        const uint32_t dekoBefore = deko3d_policy::modgfx_failures();  // (per thread: this one's)
        try {
            entry.fn(entry.context, &stageContext, entry.userData);
            note_deko_miss(dekoBefore, entry.owner->metadata.id);
        } catch (const std::exception& e) {
            fail_mod(*entry.owner, MOD_ERROR,
                fmt::format("exception in gfx stage callback: {}", e.what()));
        } catch (...) {
            fail_mod(*entry.owner, MOD_ERROR, "unknown exception in gfx stage callback");
        }

        if (ordered && aurora::gfx::ordered_available() &&
            aurora::gfx::offscreen_at_write_point() == wasOffscreen)
        {
            GXFlush();
            count_ordered(GfxSyncKind::StageAfter);
            continue;
        }
        timed_sync(GfxSyncKind::StageAfter);
        if (aurora::gfx::is_offscreen() != wasOffscreen) {
            aurora::gfx::ResolvedTargets discarded;
            aurora::gfx::resolve_pass(
                aurora::gfx::ResolveDesc{.color = false, .depth = false}, discarded);
            s_modOffscreenOpen = false;
            fail_mod(*entry.owner, MOD_ERROR,
                "gfx stage callback returned with its offscreen pass still open");
        }
    }
}

void gfx_mod_detached(LoadedMod& mod) {
    gfx_mod_deactivating(mod);

    std::vector<GfxSlotMap::Entry> entries;
    {
        std::lock_guard lock{s_mutex};
        entries = s_slots.take_all(mod);
    }
    for (auto& entry : entries) {
        auto& slot = entry.value;
        if (slot.kind != GfxSlotKind::PresentTarget) {
            continue;
        }
        if (slot.presentState != nullptr && slot.presentState->configured) {
            slot.presentState->surface.Unconfigure();
        }
        if (slot.window != 0) {
            svc::window_release_for_graphics(mod, slot.window);
        }
    }
}

void gfx_frame_begin() {
    std::vector<WorkerFailure> failures;
    std::vector<std::string> dekoMisses;
    {
        std::lock_guard lock{s_mutex};
        failures.swap(s_workerFailures);
        dekoMisses.swap(s_dekoMisses);
    }
    for (const auto& id : dekoMisses) {
        for (auto& mod : ModLoader::instance().mods()) {
            if (mod.metadata.id == id) {
                deko3d_policy::note_gfx_mod(mod.metadata.id, mod.metadata.name, "graphics deko3d cannot draw");
                break;
            }
        }
    }
    if (failures.empty()) {
        return;
    }

    for (const auto& failure : failures) {
        for (auto& mod : ModLoader::instance().mods()) {
            if (mod.metadata.id == failure.modId && mod.active) {
                gfx_mod_detached(mod);
                fail_mod(mod, MOD_ERROR, failure.message);
                break;
            }
        }
    }
}

}  // namespace dusk::mods

namespace dusk::mods::svc {
namespace {

ModResult gfx_get_device_info(ModContext* context, GfxDeviceInfo* outInfo) {
    constexpr uint32_t v0Size = offsetof(GfxDeviceInfo, instance);
    if (outInfo == nullptr || outInfo->struct_size < v0Size) {
        return MOD_INVALID_ARGUMENT;
    }
    const uint32_t structSize = outInfo->struct_size;
    outInfo->device = nullptr;
    outInfo->queue = nullptr;
    outInfo->color_format = WGPUTextureFormat_Undefined;
    outInfo->depth_format = WGPUTextureFormat_Undefined;
    outInfo->sample_count = 1;
    outInfo->uses_reversed_z = false;
    if (structSize >= sizeof(GfxDeviceInfo)) {
        outInfo->instance = nullptr;
        outInfo->adapter = nullptr;
    }

    auto* mod = mod_from_context(context);
    if (mod == nullptr) {
        return MOD_INVALID_ARGUMENT;
    }

    const auto device = aurora::gfx::device();
    if (!device) {
        // aleks2 (loader-only lab mode): no graphics were initialised; the out fields stay empty.
        return MOD_UNAVAILABLE;
    }
    outInfo->device = device.Get();
    outInfo->queue = aurora::gfx::queue().Get();
    outInfo->color_format = static_cast<WGPUTextureFormat>(aurora::gfx::color_format());
    outInfo->depth_format = static_cast<WGPUTextureFormat>(aurora::gfx::depth_format());
    outInfo->sample_count = aurora::gfx::sample_count();
    outInfo->uses_reversed_z = aurora::gfx::uses_reversed_z();
    if (structSize >= sizeof(GfxDeviceInfo)) {
        const auto adapter = device.GetAdapter();
        const auto instance = adapter ? adapter.GetInstance() : wgpu::Instance{};
        outInfo->instance = instance.Get();
        outInfo->adapter = adapter.Get();
    }
    return MOD_OK;
}

ModResult gfx_get_scene_target_layout(ModContext* context, GfxRenderTargetLayout* outLayout) {
    // Ordered: the layout changes on the worker only when a normal buffer someone asked for is added.
    if (aurora::gfx::ordered_available() && aurora::gfx::scene_layout_settled()) {
        count_ordered(GfxSyncKind::SceneLayout);
    } else {
        timed_sync(GfxSyncKind::SceneLayout);
    }

    if (outLayout == nullptr || outLayout->struct_size < sizeof(GfxRenderTargetLayout) ||
        mod_from_context(context) == nullptr)
    {
        return MOD_INVALID_ARGUMENT;
    }

    const uint32_t structSize = outLayout->struct_size;
    *outLayout = gfx_render_target_layout(aurora::gfx::scene_render_target_layout());
    outLayout->struct_size = structSize;
    return MOD_OK;
}

void* gfx_get_proc_address(ModContext* context, const char* name) {
    if (mod_from_context(context) == nullptr || name == nullptr) {
        return nullptr;
    }
    // v1.1: the deko3d side of the gfx service first (it forwards to Dawn while Dawn renders)
    if (void* fn = deko3d_policy::wgpu_proc(name)) {
        return fn;
    }
    return reinterpret_cast<void*>(wgpuGetProcAddress(WGPUStringView{name, WGPU_STRLEN}));
}

bool valid_present_desc(const GfxPresentTargetDesc* desc) {
    return desc != nullptr && desc->struct_size >= sizeof(GfxPresentTargetDesc) &&
           desc->render != nullptr;
}

ModResult gfx_register_present_target_impl(ModContext* context, WGPUSurface surface,
    const GfxPresentTargetDesc* desc, GfxPresentTargetHandle* outHandle) {
    if (outHandle != nullptr) {
        *outHandle = 0;
    }
    auto* mod = mod_from_context(context);
    if (mod == nullptr || surface == nullptr || !valid_present_desc(desc) || outHandle == nullptr ||
        desc->width == 0 || desc->height == 0)
    {
        return MOD_INVALID_ARGUMENT;
    }
    uint64_t handle = 0;
    const auto result = gfx_register_present_target(*mod, wgpu::Surface{surface}, 0, *desc, handle);
    if (result == MOD_OK) {
        *outHandle = handle;
    }
    return result;
}

ModResult gfx_register_window_present_target_impl(ModContext* context, WindowHandle window,
    const GfxPresentTargetDesc* desc, GfxPresentTargetHandle* outHandle) {
    if (outHandle != nullptr) {
        *outHandle = 0;
    }
    auto* mod = mod_from_context(context);
    if (mod == nullptr || window == 0 || !valid_present_desc(desc) || outHandle == nullptr) {
        return MOD_INVALID_ARGUMENT;
    }

    SDL_Window* sdlWindow = nullptr;
    const auto acquireResult = window_acquire_for_graphics(*mod, window, sdlWindow);
    if (acquireResult != MOD_OK) {
        return acquireResult;
    }
    uint32_t width = 0;
    uint32_t height = 0;
    if (!window_get_pixel_size(*mod, window, width, height)) {
        window_release_for_graphics(*mod, window);
        return MOD_UNAVAILABLE;
    }

    const auto device = aurora::gfx::device();
    const auto adapter = device.GetAdapter();
    const auto instance = adapter ? adapter.GetInstance() : wgpu::Instance{};
    auto surface = aurora::webgpu::create_window_surface(instance, sdlWindow, desc->label);
    if (!surface) {
        window_release_for_graphics(*mod, window);
        return MOD_UNAVAILABLE;
    }

    auto windowDesc = *desc;
    windowDesc.width = width;
    windowDesc.height = height;
    uint64_t handle = 0;
    const auto result =
        gfx_register_present_target(*mod, std::move(surface), window, windowDesc, handle);
    if (result != MOD_OK) {
        window_release_for_graphics(*mod, window);
        return result;
    }
    *outHandle = handle;
    return MOD_OK;
}

ModResult gfx_resize_present_target_impl(
    ModContext* context, GfxPresentTargetHandle handle, uint32_t width, uint32_t height) {
    OH_FUCK_SYNC_AT(ResizePresent)

    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0 || width == 0 || height == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_resize_present_target(*mod, handle, width, height);
}

ModResult gfx_unregister_present_target_impl(ModContext* context, GfxPresentTargetHandle handle) {
    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_unregister_present_target(*mod, handle);
}

ModResult gfx_push_present_impl(
    ModContext* context, GfxPresentTargetHandle handle, const void* payload, size_t payloadSize) {
    OH_FUCK_SYNC_AT(Present)

    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0 || payloadSize > GFX_INLINE_DRAW_PAYLOAD_SIZE ||
        (payloadSize > 0 && payload == nullptr))
    {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_push_present(*mod, handle, payload, payloadSize);
}

ModResult gfx_register_draw_type_impl(
    ModContext* context, const GfxDrawTypeDesc* desc, GfxDrawTypeHandle* outHandle) {
    if (outHandle != nullptr) {
        *outHandle = 0;
    }
    auto* mod = mod_from_context(context);
    if (mod == nullptr || desc == nullptr || desc->struct_size < sizeof(GfxDrawTypeDesc) ||
        desc->draw == nullptr || outHandle == nullptr)
    {
        return MOD_INVALID_ARGUMENT;
    }
    uint64_t handle = 0;
    const auto result =
        gfx_register_draw_type(*mod, desc->label, desc->draw, desc->user_data, handle);
    if (result != MOD_OK) {
        return result;
    }
    *outHandle = handle;
    return MOD_OK;
}

ModResult gfx_unregister_draw_type_impl(ModContext* context, GfxDrawTypeHandle handle) {
    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_unregister_draw_type(*mod, handle);
}

ModResult gfx_push_draw_impl(
    ModContext* context, GfxDrawTypeHandle handle, const void* payload, size_t payloadSize) {
    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0 || payloadSize > GFX_INLINE_DRAW_PAYLOAD_SIZE ||
        (payloadSize > 0 && payload == nullptr))
    {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_push_draw(*mod, handle, payload, payloadSize);
}

ModResult gfx_push_stream_impl(ModContext* context, GfxStreamBuffer buffer, const void* data,
    size_t size, size_t alignment, GfxRange* outRange) {
    if (outRange != nullptr) {
        *outRange = GfxRange{0, 0};
    }
    if (mod_from_context(context) == nullptr || data == nullptr || size == 0 || outRange == nullptr)
    {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_push_stream(buffer, data, size, alignment, *outRange);
}

ModResult gfx_push_verts_impl(
    ModContext* context, const void* data, size_t size, size_t alignment, GfxRange* outRange) {
    return gfx_push_stream_impl(context, GfxStreamBuffer::Verts, data, size, alignment, outRange);
}

ModResult gfx_push_indices_impl(
    ModContext* context, const void* data, size_t size, size_t alignment, GfxRange* outRange) {
    return gfx_push_stream_impl(context, GfxStreamBuffer::Indices, data, size, alignment, outRange);
}

ModResult gfx_push_uniform_impl(
    ModContext* context, const void* data, size_t size, GfxRange* outRange) {
    return gfx_push_stream_impl(context, GfxStreamBuffer::Uniform, data, size, 0, outRange);
}

ModResult gfx_push_storage_impl(
    ModContext* context, const void* data, size_t size, GfxRange* outRange) {
    return gfx_push_stream_impl(context, GfxStreamBuffer::Storage, data, size, 0, outRange);
}

bool valid_stage(GfxStage stage) {
    return stage == GFX_STAGE_SCENE_AFTER_TERRAIN || stage == GFX_STAGE_FRAME_BEFORE_HUD ||
           stage == GFX_STAGE_FRAME_AFTER_HUD || stage == GFX_STAGE_SCENE_BEGIN ||
           stage == GFX_STAGE_SCENE_AFTER_OPAQUE;
}

ModResult gfx_register_stage_hook_impl(ModContext* context, GfxStage stage,
    const GfxStageHookDesc* desc, GfxStageHookHandle* outHandle) {
    if (outHandle != nullptr) {
        *outHandle = 0;
    }
    auto* mod = mod_from_context(context);
    if (mod == nullptr || desc == nullptr || desc->struct_size < sizeof(GfxStageHookDesc) ||
        desc->callback == nullptr || outHandle == nullptr || !valid_stage(stage))
    {
        return MOD_INVALID_ARGUMENT;
    }
    uint64_t handle = 0;
    const auto result =
        gfx_register_stage_hook(*mod, stage, desc->callback, desc->user_data, handle);
    if (result != MOD_OK) {
        return result;
    }
    *outHandle = handle;
    return MOD_OK;
}

ModResult gfx_unregister_stage_hook_impl(ModContext* context, GfxStageHookHandle handle) {
    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_unregister_stage_hook(*mod, handle);
}

ModResult gfx_resolve_pass_impl(
    ModContext* context, const GfxResolveDesc* desc, GfxResolvedTargets* outTargets) {
    OH_FUCK_SYNC_AT(Resolve)

    constexpr size_t v0DescSize = offsetof(GfxResolveDesc, normal);
    constexpr size_t v3DescSize = sizeof(GfxResolveDesc);
    constexpr size_t v0TargetsSize = offsetof(GfxResolvedTargets, normal);
    constexpr size_t v3TargetsSize = offsetof(GfxResolvedTargets, colorTexture);
    constexpr size_t v4TargetsSize = sizeof(GfxResolvedTargets);
    const size_t outputSize = outTargets != nullptr ? std::min<size_t>(outTargets->struct_size,
                                                          sizeof(GfxResolvedTargets)) :
                                                      0;

    GfxResolvedTargets resolved = GFX_RESOLVED_TARGETS_INIT;
    if (outputSize == v0TargetsSize || outputSize == v3TargetsSize || outputSize >= v4TargetsSize) {
        resolved.struct_size = outputSize;
        std::memcpy(outTargets, &resolved, outputSize);
    } else {
        return MOD_INVALID_ARGUMENT;
    }

    auto* mod = mod_from_context(context);
    if (mod == nullptr || desc == nullptr || desc->struct_size < v0DescSize)
    {
        return MOD_INVALID_ARGUMENT;
    }
    
    GfxResolveDesc request = GFX_RESOLVE_DESC_INIT;
    request.color = desc->color;
    request.depth = desc->depth;
    request.normal = desc->struct_size >= v3DescSize ? desc->normal : 0;
    if ((!request.color && !request.depth && !request.normal) ||
        (request.normal && outputSize < v3TargetsSize))
    {
        return MOD_INVALID_ARGUMENT;
    }

    const auto result = gfx_resolve_pass(*mod, request, resolved);
    resolved.struct_size = static_cast<uint32_t>(outputSize);
    std::memcpy(outTargets, &resolved, outputSize);
    return result;
}

ModResult gfx_create_pass_impl(ModContext* context, uint32_t width, uint32_t height) {
    OH_FUCK_SYNC_AT(CreatePass)

    auto* mod = mod_from_context(context);
    if (mod == nullptr || width == 0 || height == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_create_pass(*mod, width, height);
}

ModResult gfx_register_compute_type_impl(
    ModContext* context, const GfxComputeTypeDesc* desc, GfxComputeTypeHandle* outHandle) {
    if (outHandle != nullptr) {
        *outHandle = 0;
    }
    auto* mod = mod_from_context(context);
    if (mod == nullptr || desc == nullptr || desc->struct_size < sizeof(GfxComputeTypeDesc) ||
        desc->callback == nullptr || outHandle == nullptr)
    {
        return MOD_INVALID_ARGUMENT;
    }
    uint64_t handle = 0;
    const auto result =
        gfx_register_compute_type(*mod, desc->label, desc->callback, desc->user_data, handle);
    if (result != MOD_OK) {
        return result;
    }
    *outHandle = handle;
    return MOD_OK;
}

ModResult gfx_unregister_compute_type_impl(ModContext* context, GfxComputeTypeHandle handle) {
    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0) {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_unregister_compute_type(*mod, handle);
}

ModResult gfx_push_compute_impl(
    ModContext* context, GfxComputeTypeHandle handle, const void* payload, size_t payloadSize) {
    auto* mod = mod_from_context(context);
    if (mod == nullptr || handle == 0 || payloadSize > GFX_INLINE_DRAW_PAYLOAD_SIZE ||
        (payloadSize > 0 && payload == nullptr))
    {
        return MOD_INVALID_ARGUMENT;
    }
    return gfx_push_compute(*mod, handle, payload, payloadSize);
}

constexpr GfxService s_gfxService{
    .header = SERVICE_HEADER(GfxService, GFX_SERVICE_MAJOR, GFX_SERVICE_MINOR),
    .get_device_info = gfx_get_device_info,
    .get_proc_address = gfx_get_proc_address,
    .register_draw_type = gfx_register_draw_type_impl,
    .unregister_draw_type = gfx_unregister_draw_type_impl,
    .push_draw = gfx_push_draw_impl,
    .register_compute_type = gfx_register_compute_type_impl,
    .unregister_compute_type = gfx_unregister_compute_type_impl,
    .push_compute = gfx_push_compute_impl,
    .push_verts = gfx_push_verts_impl,
    .push_indices = gfx_push_indices_impl,
    .push_uniform = gfx_push_uniform_impl,
    .push_storage = gfx_push_storage_impl,
    .register_stage_hook = gfx_register_stage_hook_impl,
    .unregister_stage_hook = gfx_unregister_stage_hook_impl,
    .resolve_pass = gfx_resolve_pass_impl,
    .create_pass = gfx_create_pass_impl,
    .register_present_target = gfx_register_present_target_impl,
    .register_window_present_target = gfx_register_window_present_target_impl,
    .resize_present_target = gfx_resize_present_target_impl,
    .unregister_present_target = gfx_unregister_present_target_impl,
    .push_present = gfx_push_present_impl,
    .get_scene_target_layout = gfx_get_scene_target_layout,
};

}  // namespace

constinit const ServiceModule g_gfxModule{
    .id = GFX_SERVICE_ID,
    .majorVersion = GFX_SERVICE_MAJOR,
    .minorVersion = GFX_SERVICE_MINOR,
    .service = &s_gfxService,
    .modDeactivating = gfx_mod_deactivating,
    .modDetached = gfx_mod_detached,
    .frameBegin = gfx_frame_begin,
};

}  // namespace dusk::mods::svc

namespace dusk::mods {

std::string take_gfx_sync_report() {
    static constexpr const char* kNames[kGfxSyncKinds] = {"scene_layout", "resize_present", "present", "draw",
        "verts", "indices", "uniform", "storage", "resolve", "create_pass", "compute", "stage_before", "stage_after"};
    uint64_t calls = 0, ns = 0;
    std::string parts;
    for (size_t i = 0; i < kGfxSyncKinds; ++i) {
        const uint64_t c = s_syncCalls[i].exchange(0, std::memory_order_relaxed);
        const uint64_t t = s_syncWaitTicks[i].exchange(0, std::memory_order_relaxed);
        if (c == 0) continue;
        calls += c;
        ns += t;
        parts += fmt::format("{}{} {} ({:.1f} ms)", parts.empty() ? "" : ", ", kNames[i], c, t / 1e6);
    }
    uint64_t ordered = 0;
    std::string orderedParts;
    for (size_t i = 0; i < kGfxSyncKinds; ++i) {
        const uint64_t c = s_orderedCalls[i].exchange(0, std::memory_order_relaxed);
        if (c == 0) continue;
        ordered += c;
        orderedParts += fmt::format("{}{} {}", orderedParts.empty() ? "" : ", ", kNames[i], c);
    }
    if (calls == 0 && ordered == 0) return {};
    const uint64_t v = s_streamBytes[0].exchange(0), ix = s_streamBytes[1].exchange(0), u = s_streamBytes[2].exchange(0),
                   st = s_streamBytes[3].exchange(0);
    return fmt::format("{} syncs, {:.1f} ms waited: {}; {} in order without waiting: {}; bytes pushed: verts {} KiB, "
                       "indices {} KiB, uniform {} KiB, storage {} KiB", calls, ns / 1e6, parts.empty() ? "none" : parts,
                       ordered, orderedParts.empty() ? "none" : orderedParts, v >> 10, ix >> 10, u >> 10, st >> 10);
}

}  // namespace dusk::mods
