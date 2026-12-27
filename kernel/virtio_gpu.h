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

/* Virtio-GPU device feature bits. */
#define VIRTIO_GPU_F_VIRGL 0u
#define VIRTIO_GPU_F_EDID 1u
#define VIRTIO_GPU_F_RESOURCE_UUID 2u
#define VIRTIO_GPU_F_RESOURCE_BLOB 3u
#define VIRTIO_GPU_F_CONTEXT_INIT 4u

/* Blob resource memory types / usage flags. */
#define VIRTIO_GPU_BLOB_MEM_GUEST 0x0001u
#define VIRTIO_GPU_BLOB_MEM_HOST3D 0x0002u
#define VIRTIO_GPU_BLOB_MEM_HOST3D_GUEST 0x0003u
#define VIRTIO_GPU_BLOB_FLAG_USE_MAPPABLE 0x0001u
#define VIRTIO_GPU_BLOB_FLAG_USE_SHAREABLE 0x0002u
#define VIRTIO_GPU_BLOB_FLAG_USE_CROSS_DEVICE 0x0004u

#define VIRTIO_GPU_RESOURCE_FLAG_Y_0_TOP (1u << 0)
#define VIRTIO_GPU_CAPSET_VIRGL 1u
#define VIRTIO_GPU_CAPSET_VIRGL2 2u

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
    uint32_t depth;
    uint32_t format;
    uint32_t target;
    uint32_t bind;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
    uint64_t blob_id;
    void *backing; /* guest physical == virtual (identity mapped) */
    uint32_t backing_len;
    int created;
    int attached;
    int scanout_bound;
    int is_3d;
    int is_blob;
};

/* Parameters for RESOURCE_CREATE_3D (target/bind are VirGL enums). */
struct virtio_gpu_3d_params
{
    uint32_t target;
    uint32_t bind;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
};

/* 3D transfer box (VirGL box). */
struct virtio_gpu_box
{
    uint32_t x;
    uint32_t y;
    uint32_t z;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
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

/* Transfer + flush a rectangle. The backing must be tightly packed
 * (stride == width * 4); offset is derived from the rectangle. */
int virtio_gpu_present_resource_region(struct virtio_gpu_resource *resource,
                                       uint32_t x, uint32_t y, uint32_t width,
                                       uint32_t height);

/* ---- 3D / VirGL command subset (requires VIRTIO_GPU_F_VIRGL) ---- */

int virtio_gpu_has_virgl(void);
int virtio_gpu_has_blob(void);
uint64_t virtio_gpu_features(void);

/* ctx_id is carried in the control header; context_init low byte is
 * the capset id when VIRTIO_GPU_F_CONTEXT_INIT was negotiated. */
int virtio_gpu_context_create(uint32_t ctx_id, uint32_t capset_id, const char *name);
int virtio_gpu_context_destroy(uint32_t ctx_id);
int virtio_gpu_context_attach_resource(uint32_t ctx_id, struct virtio_gpu_resource *resource);
int virtio_gpu_context_detach_resource(uint32_t ctx_id, struct virtio_gpu_resource *resource);

int virtio_gpu_resource_create_3d(const struct virtio_gpu_3d_params *params,
                                  struct virtio_gpu_resource *resource);

/* Submit an opaque VirGL command stream for a context. */
int virtio_gpu_submit_3d(uint32_t ctx_id, const void *commands, uint32_t length);

int virtio_gpu_transfer_host_3d(struct virtio_gpu_resource *resource,
                                const struct virtio_gpu_box *box, uint64_t offset,
                                uint32_t level, uint32_t stride, uint32_t layer_stride);
int virtio_gpu_transfer_from_host_3d(struct virtio_gpu_resource *resource,
                                     const struct virtio_gpu_box *box, uint64_t offset,
                                     uint32_t level, uint32_t stride, uint32_t layer_stride);

/* Blob resources (requires VIRTIO_GPU_F_RESOURCE_BLOB). backing may be
 * NULL for host-allocated blobs (nr_entries = 0). */
int virtio_gpu_resource_create_blob(struct virtio_gpu_resource *resource,
                                    uint32_t blob_mem, uint32_t blob_flags,
                                    uint64_t blob_id, uint64_t size,
                                    void *backing, uint32_t backing_len);
/* offset is the guest-chosen offset in the host-visible region;
 * map_info receives the cache type. Requires the device to expose a
 * host-visible shared-memory region. */
int virtio_gpu_resource_map_blob(struct virtio_gpu_resource *resource,
                                 uint64_t offset, uint32_t *map_info);
int virtio_gpu_resource_unmap_blob(struct virtio_gpu_resource *resource);

#ifdef __cplusplus
}
#endif

#endif
