#ifndef VIRTIO_GPU_H
#define VIRTIO_GPU_H

#include <stddef.h>
#include <stdint.h>

#include "virtio.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Virtio-GPU driver (2D command subset, control queue).
 *
 * Resources are host-side 2D images. The guest renders into a backing
 * buffer, attaches it to a resource, then presents with
 * virtio_gpu_transfer_to_host_2d() + virtio_gpu_resource_flush() after
 * pointing a scanout at the resource with virtio_gpu_set_scanout().
 */

#define VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM 1u
#define VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM 2u
#define VIRTIO_GPU_FORMAT_X8R8G8B8_UNORM 4u

struct virtio_gpu_mode
{
    uint32_t width;
    uint32_t height;
    uint32_t scanout_id;
};

struct virtio_gpu_resource
{
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t format;
    void *backing; /* guest physical == virtual (identity mapped) */
    uint32_t backing_len;
    int created;
    int attached;
    int scanout_bound;
};

int virtio_gpu_init(void);
int virtio_gpu_available(void);
const struct virtio_gpu_mode *virtio_gpu_preferred_mode(void);
uint32_t virtio_gpu_scanout_count(void);

int virtio_gpu_resource_create(uint32_t width, uint32_t height, uint32_t format,
                               struct virtio_gpu_resource *resource);
/* backing must be guest-physical contiguous (identity-mapped heap). */
int virtio_gpu_resource_attach_backing(struct virtio_gpu_resource *resource,
                                       void *backing, uint32_t backing_len);
int virtio_gpu_resource_detach_backing(struct virtio_gpu_resource *resource);
int virtio_gpu_resource_destroy(struct virtio_gpu_resource *resource);

/* resource may be NULL to disable the scanout. */
int virtio_gpu_set_scanout(struct virtio_gpu_resource *resource, uint32_t scanout_id,
                           uint32_t x, uint32_t y, uint32_t width, uint32_t height);

/* Copy a rectangle from the attached backing (at offset) into the host resource. */
int virtio_gpu_transfer_to_host_2d(struct virtio_gpu_resource *resource,
                                   uint32_t x, uint32_t y, uint32_t width,
                                   uint32_t height, uint64_t offset);

/* Mark a rectangle of the resource as ready to scan out. */
int virtio_gpu_resource_flush(struct virtio_gpu_resource *resource,
                              uint32_t x, uint32_t y, uint32_t width, uint32_t height);

/* Transfer + flush the whole resource (the common present path). */
int virtio_gpu_present_resource(struct virtio_gpu_resource *resource);

#ifdef __cplusplus
}
#endif

#endif
