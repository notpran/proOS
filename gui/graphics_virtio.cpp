/* Virtio-GPU graphics backend: presents the CPU backbuffer through the
 * Virtio-GPU 2D control queue (create/attach/scanout/transfer/flush). */
#include "graphics_backend.h"

#include "memory.h"
#include "virtio_gpu.h"

#include <stddef.h>

namespace {

struct VirtioGpuState
{
    virtio_gpu_resource resource;
    uint32_t scanout_id;
    bool resource_ready;
};

int virtio_init(gfx_backend *backend)
{
    VirtioGpuState *state;
    const virtio_gpu_mode *mode;

    if (!backend)
        return -1;
    if (virtio_gpu_init() < 0)
        return -1;
    mode = virtio_gpu_preferred_mode();
    if (!mode || mode->width == 0 || mode->height == 0)
        return -1;
    state = (VirtioGpuState *)kalloc_zero(sizeof(*state));
    if (!state)
        return -1;
    state->scanout_id = mode->scanout_id;
    backend->state = state;
    backend->width = mode->width;
    backend->height = mode->height;
    return 0;
}

int virtio_attach_backbuffer(gfx_backend *backend, gfx_surface_t *surface)
{
    VirtioGpuState *state;
    uint32_t backing_len;

    if (!backend || !surface || !surface->pixels || !backend->state)
        return -1;
    state = (VirtioGpuState *)backend->state;
    /* Transferring a full frame assumes a tightly packed backbuffer. */
    if (surface->stride != surface->width)
        return -1;
    if (surface->width > UINT32_MAX / surface->height / sizeof(uint32_t))
        return -1;
    backing_len = surface->width * surface->height * (uint32_t)sizeof(uint32_t);

    if (virtio_gpu_resource_create(surface->width, surface->height,
                                   VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM,
                                   &state->resource) < 0)
    {
        return -1;
    }
    if (virtio_gpu_resource_attach_backing(&state->resource, surface->pixels,
                                           backing_len) < 0)
    {
        (void)virtio_gpu_resource_destroy(&state->resource);
        return -1;
    }
    if (virtio_gpu_set_scanout(&state->resource, state->scanout_id, 0, 0,
                               surface->width, surface->height) < 0)
    {
        (void)virtio_gpu_resource_destroy(&state->resource);
        return -1;
    }
    state->resource_ready = true;
    return 0;
}

int virtio_present(gfx_backend *backend, const gfx_surface_t *surface)
{
    VirtioGpuState *state;

    (void)surface;
    if (!backend || !backend->state)
        return -1;
    state = (VirtioGpuState *)backend->state;
    if (!state->resource_ready)
        return -1;
    return virtio_gpu_present_resource(&state->resource);
}

void virtio_destroy(gfx_backend *backend)
{
    VirtioGpuState *state;

    if (!backend)
        return;
    state = (VirtioGpuState *)backend->state;
    if (state && state->resource_ready)
        (void)virtio_gpu_resource_destroy(&state->resource);
    kfree(state);
    kfree(backend);
}

const gfx_backend_ops_t virtio_ops = {
    GFX_BACKEND_VIRTIO_GPU,
    "virtio-gpu",
    virtio_init,
    virtio_attach_backbuffer,
    virtio_present,
    virtio_destroy,
};

} // namespace

extern "C" {

gfx_backend *gfx_backend_create_virtio_gpu(void)
{
    gfx_backend *backend = (gfx_backend *)kalloc_zero(sizeof(*backend));
    if (!backend)
        return nullptr;
    backend->ops = &virtio_ops;
    return backend;
}

} // extern "C"
