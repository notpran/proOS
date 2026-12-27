/* Virtio-GPU graphics backend (freestanding C++17).
 *
 * Uses ping-pong double-buffered host 2D resources (both attached to
 * the identity-mapped CPU backbuffer so zero extra guest RAM is used)
 * to eliminate tearing/flickering:
 *
 *   1. TRANSFER_TO_HOST_2D writes into the *off-screen* back resource.
 *   2. SET_SCANOUT atomically flips the scanout to the completed frame.
 *   3. RESOURCE_FLUSH notifies the host compositor to repaint.
 *
 * On partial damage presents, the union of the previous frame's dirty
 * region and the current dirty region is transferred to keep the
 * alternate host resource coherent while flushing only the new region.
 * If the host rejects a second resource, it falls back seamlessly to
 * single-buffered region present. */
#include "graphics_backend.h"

#include "klog.h"
#include "memory.h"
#include "virtio_gpu.h"

#include <stddef.h>
#include <stdint.h>

namespace {

struct Rect
{
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;

    bool valid() const { return width > 0 && height > 0; }

    static Rect unite(const Rect &a, const Rect &b)
    {
        if (!a.valid())
            return b;
        if (!b.valid())
            return a;
        uint32_t left = a.x < b.x ? a.x : b.x;
        uint32_t top = a.y < b.y ? a.y : b.y;
        uint32_t a_right = a.x + a.width;
        uint32_t b_right = b.x + b.width;
        uint32_t a_bottom = a.y + a.height;
        uint32_t b_bottom = b.y + b.height;
        uint32_t right = a_right > b_right ? a_right : b_right;
        uint32_t bottom = a_bottom > b_bottom ? a_bottom : b_bottom;
        return Rect{ left, top, right - left, bottom - top };
    }
};

/* RAII guard for a host Virtio-GPU resource (non-copyable, move-only). */
class ScopedGpuResource
{
public:
    ScopedGpuResource() = default;
    ~ScopedGpuResource() { reset(); }

    ScopedGpuResource(const ScopedGpuResource &) = delete;
    ScopedGpuResource &operator=(const ScopedGpuResource &) = delete;

    bool create_and_attach(uint32_t width, uint32_t height, uint32_t format,
                           void *backing, uint32_t backing_len)
    {
        reset();
        if (virtio_gpu_resource_create(width, height, format, &res_) < 0)
            return false;
        active_ = true;
        if (virtio_gpu_resource_attach_backing(&res_, backing, backing_len) < 0)
        {
            reset();
            return false;
        }
        return true;
    }

    void reset()
    {
        if (active_)
        {
            (void)virtio_gpu_resource_destroy(&res_);
            active_ = false;
        }
    }

    bool valid() const { return active_ && res_.created && res_.attached; }
    virtio_gpu_resource &get() { return res_; }
    const virtio_gpu_resource &get() const { return res_; }

private:
    virtio_gpu_resource res_{};
    bool active_ = false;
};

struct VirtioGpuState
{
    ScopedGpuResource resources[2];
    uint32_t scanout_id = 0;
    uint32_t front_index = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    Rect prev_dirty{};
    bool double_buffered = false;
    bool resource_ready = false;

    void reset_resources()
    {
        resources[0].reset();
        resources[1].reset();
        front_index = 0;
        prev_dirty = Rect{};
        double_buffered = false;
        resource_ready = false;
    }
};

int virtio_transfer_band(virtio_gpu_resource &resource, const Rect &rect)
{
    uint64_t offset = (uint64_t)rect.y * resource.width * sizeof(uint32_t);
    return virtio_gpu_transfer_to_host_2d(&resource, 0, rect.y,
                                          resource.width, rect.height, offset);
}

int virtio_init(gfx_backend *backend)
{
    if (!backend)
        return -1;
    if (virtio_gpu_init() < 0)
        return -1;
    const virtio_gpu_mode *mode = virtio_gpu_preferred_mode();
    if (!mode || mode->width == 0 || mode->height == 0)
        return -1;
    auto *state = static_cast<VirtioGpuState *>(kalloc_zero(sizeof(VirtioGpuState)));
    if (!state)
        return -1;
    state->scanout_id = mode->scanout_id;
    state->width = mode->width;
    state->height = mode->height;
    backend->state = state;
    backend->width = mode->width;
    backend->height = mode->height;
    backend->capabilities = GFX_BACKEND_CAP_REGION_PRESENT;
    if (virtio_gpu_has_virgl())
        backend->capabilities |= GFX_BACKEND_CAP_VIRGL;
    return 0;
}

int virtio_attach_backbuffer(gfx_backend *backend, gfx_surface_t *surface)
{
    if (!backend || !surface || !surface->pixels || !backend->state)
        return -1;
    auto *state = static_cast<VirtioGpuState *>(backend->state);
    if (surface->stride != surface->width || surface->width == 0 || surface->height == 0)
        return -1;
    if (surface->width > UINT32_MAX / surface->height / sizeof(uint32_t))
        return -1;
    uint32_t backing_len = surface->width * surface->height * (uint32_t)sizeof(uint32_t);

    state->reset_resources();
    state->width = surface->width;
    state->height = surface->height;

    if (!state->resources[0].create_and_attach(surface->width, surface->height,
                                               VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM,
                                               surface->pixels, backing_len))
    {
        return -1;
    }

    if (virtio_gpu_set_scanout(&state->resources[0].get(), state->scanout_id, 0, 0,
                               surface->width, surface->height) < 0)
    {
        state->reset_resources();
        return -1;
    }

    /* Try to enable tear-free ping-pong double buffering using a second
     * host resource attached to the same guest backing store. */
    if (state->resources[1].create_and_attach(surface->width, surface->height,
                                              VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM,
                                              surface->pixels, backing_len))
    {
        state->double_buffered = true;
        backend->capabilities |= GFX_BACKEND_CAP_DOUBLE_BUFFER;
        state->prev_dirty = Rect{ 0, 0, surface->width, surface->height };
        klog_info("virtio-gpu: double-buffered scanout enabled");
    }
    else
    {
        state->double_buffered = false;
        backend->capabilities &= ~GFX_BACKEND_CAP_DOUBLE_BUFFER;
        klog_warn("virtio-gpu: single-buffered fallback");
    }

    state->front_index = 0;
    state->resource_ready = true;
    return 0;
}

int virtio_present(gfx_backend *backend, const gfx_surface_t *surface)
{
    (void)surface;
    if (!backend || !backend->state)
        return -1;
    auto *state = static_cast<VirtioGpuState *>(backend->state);
    if (!state->resource_ready)
        return -1;

    Rect full{ 0, 0, state->width, state->height };
    if (state->double_buffered)
    {
        uint32_t back_index = state->front_index ^ 1u;
        virtio_gpu_resource &back = state->resources[back_index].get();
        if (virtio_gpu_transfer_to_host_2d(&back, 0, 0, full.width, full.height, 0) < 0)
            return -1;
        if (virtio_gpu_set_scanout(&back, state->scanout_id, 0, 0,
                                   full.width, full.height) < 0)
            return -1;
        if (virtio_gpu_resource_flush(&back, 0, 0, full.width, full.height) < 0)
            return -1;
        state->front_index = back_index;
        state->prev_dirty = full;
        return 0;
    }

    return virtio_gpu_present_resource(&state->resources[0].get());
}

int virtio_present_region(gfx_backend *backend, const gfx_surface_t *surface,
                          int x, int y, int width, int height)
{
    if (!backend || !surface || !backend->state || x < 0 || y < 0 || width <= 0 ||
        height <= 0)
        return -1;
    auto *state = static_cast<VirtioGpuState *>(backend->state);
    if (!state->resource_ready || surface->stride != surface->width)
        return -1;
    if ((uint32_t)x >= surface->width || (uint32_t)y >= surface->height ||
        (uint32_t)width > surface->width - (uint32_t)x ||
        (uint32_t)height > surface->height - (uint32_t)y)
        return -1;

    Rect damage{ (uint32_t)x, (uint32_t)y, (uint32_t)width, (uint32_t)height };

    if (state->double_buffered)
    {
        /* Transfer the union of previous and current damage into the
         * off-screen resource so every pixel outside damage matches
         * the active front resource before flipping scanout. */
        uint32_t back_index = state->front_index ^ 1u;
        virtio_gpu_resource &back = state->resources[back_index].get();
        Rect sync_region = Rect::unite(state->prev_dirty, damage);
        if (virtio_transfer_band(back, sync_region) < 0)
            return -1;
        if (virtio_gpu_set_scanout(&back, state->scanout_id, 0, 0,
                                   state->width, state->height) < 0)
            return -1;
        if (virtio_gpu_resource_flush(&back, damage.x, damage.y,
                                      damage.width, damage.height) < 0)
            return -1;
        state->front_index = back_index;
        state->prev_dirty = damage;
        return 0;
    }

    virtio_gpu_resource &front = state->resources[0].get();
    if (virtio_transfer_band(front, damage) < 0)
        return -1;
    return virtio_gpu_resource_flush(&front, damage.x, damage.y,
                                     damage.width, damage.height);
}

void virtio_destroy(gfx_backend *backend)
{
    if (!backend)
        return;
    auto *state = static_cast<VirtioGpuState *>(backend->state);
    if (state)
    {
        state->reset_resources();
        kfree(state);
    }
    kfree(backend);
}

const gfx_backend_ops_t virtio_ops = {
    GFX_BACKEND_VIRTIO_GPU,
    "virtio-gpu",
    virtio_init,
    virtio_attach_backbuffer,
    virtio_present,
    virtio_destroy,
    virtio_present_region,
};

} // namespace

extern "C" {

gfx_backend *gfx_backend_create_virtio_gpu(void)
{
    auto *backend = static_cast<gfx_backend *>(kalloc_zero(sizeof(gfx_backend)));
    if (!backend)
        return nullptr;
    backend->ops = &virtio_ops;
    return backend;
}

} // extern "C"
