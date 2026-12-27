#include "virtio_gpu.h"

#include "config.h"
#include "klog.h"
#include "memory.h"

#define VIRTIO_GPU_CMD_GET_DISPLAY_INFO 0x0100u
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_2D 0x0101u
#define VIRTIO_GPU_CMD_RESOURCE_UNREF 0x0102u
#define VIRTIO_GPU_CMD_SET_SCANOUT 0x0103u
#define VIRTIO_GPU_CMD_RESOURCE_FLUSH 0x0104u
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D 0x0105u
#define VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING 0x0106u
#define VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING 0x0107u
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB 0x010Cu
#define VIRTIO_GPU_CMD_CTX_CREATE 0x0200u
#define VIRTIO_GPU_CMD_CTX_DESTROY 0x0201u
#define VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE 0x0202u
#define VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE 0x0203u
#define VIRTIO_GPU_CMD_RESOURCE_CREATE_3D 0x0204u
#define VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D 0x0205u
#define VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D 0x0206u
#define VIRTIO_GPU_CMD_SUBMIT_3D 0x0207u
#define VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB 0x0208u
#define VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB 0x0209u

#define VIRTIO_GPU_RESP_OK_NODATA 0x1100u
#define VIRTIO_GPU_RESP_OK_DISPLAY_INFO 0x1101u
#define VIRTIO_GPU_RESP_OK_MAP_INFO 0x1106u
#define VIRTIO_GPU_RESP_ERR_UNSPEC 0x1200u

#define VIRTIO_GPU_MAX_SCANOUTS 16u
#define VIRTIO_GPU_CONTROL_QUEUE_SIZE 64u
#define VIRTIO_GPU_DEFAULT_WIDTH 1024u
#define VIRTIO_GPU_DEFAULT_HEIGHT 768u

struct virtio_gpu_ctrl_hdr
{
    uint32_t type;
    uint32_t flags;
    uint64_t fence_id;
    uint32_t ctx_id;
    uint8_t ring_idx;
    uint8_t padding[3];
} __attribute__((packed));

struct virtio_gpu_rect
{
    uint32_t x;
    uint32_t y;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));

struct virtio_gpu_resource_create_2d
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t format;
    uint32_t width;
    uint32_t height;
} __attribute__((packed));

struct virtio_gpu_resource_unref
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_set_scanout
{
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect rect;
    uint32_t scanout_id;
    uint32_t resource_id;
} __attribute__((packed));

struct virtio_gpu_resource_flush
{
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect rect;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_transfer_to_host_2d
{
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_rect rect;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_mem_entry
{
    uint64_t addr;
    uint32_t length;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_attach_backing
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t nr_entries;
} __attribute__((packed));

struct virtio_gpu_resource_detach_backing
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_display_one
{
    struct virtio_gpu_rect rect;
    uint32_t enabled;
    uint32_t flags;
} __attribute__((packed));

struct virtio_gpu_resp_display_info
{
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_display_one pmodes[VIRTIO_GPU_MAX_SCANOUTS];
} __attribute__((packed));

struct virtio_gpu_box_wire
{
    uint32_t x;
    uint32_t y;
    uint32_t z;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} __attribute__((packed));

struct virtio_gpu_ctx_create
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t nlen;
    uint32_t context_init;
    char debug_name[64];
} __attribute__((packed));

struct virtio_gpu_ctx_destroy
{
    struct virtio_gpu_ctrl_hdr hdr;
} __attribute__((packed));

struct virtio_gpu_ctx_resource
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_create_3d
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t target;
    uint32_t format;
    uint32_t bind;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t array_size;
    uint32_t last_level;
    uint32_t nr_samples;
    uint32_t flags;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_transfer_host_3d
{
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_box_wire box;
    uint64_t offset;
    uint32_t resource_id;
    uint32_t level;
    uint32_t stride;
    uint32_t layer_stride;
} __attribute__((packed));

struct virtio_gpu_cmd_submit
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t size;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resource_create_blob
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t blob_mem;
    uint32_t blob_flags;
    uint32_t nr_entries;
    uint64_t blob_id;
    uint64_t size;
} __attribute__((packed));

struct virtio_gpu_resource_map_blob
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
    uint64_t offset;
} __attribute__((packed));

struct virtio_gpu_resource_unmap_blob
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t resource_id;
    uint32_t padding;
} __attribute__((packed));

struct virtio_gpu_resp_map_info
{
    struct virtio_gpu_ctrl_hdr hdr;
    uint32_t map_info;
    uint32_t padding;
} __attribute__((packed));

static struct virtio_device gpu_device;
static struct virtio_queue control_queue;
static struct virtio_gpu_mode preferred_mode;
static uint32_t scanout_count = 1;
static uint32_t next_resource_id = 1;
static uint64_t gpu_features;
static int gpu_ready;

static uint64_t guest_phys(const void *ptr)
{
    return (uint64_t)(uintptr_t)ptr;
}

static int gpu_send(const void *request, uint32_t request_len,
                    const void *extra, uint32_t extra_len,
                    void *response, uint32_t response_len,
                    uint32_t expected_response)
{
    struct virtio_sg sg[3];
    size_t count = 0;

    if (!gpu_ready || !request || request_len == 0)
        return -1;

    sg[count].addr = guest_phys(request);
    sg[count].len = request_len;
    sg[count].writable = 0;
    ++count;
    if (extra && extra_len > 0)
    {
        sg[count].addr = guest_phys(extra);
        sg[count].len = extra_len;
        sg[count].writable = 0;
        ++count;
    }
    if (response && response_len > 0)
    {
        struct virtio_gpu_ctrl_hdr *hdr = (struct virtio_gpu_ctrl_hdr *)response;
        for (size_t i = 0; i < response_len; ++i)
            ((uint8_t *)response)[i] = 0;
        sg[count].addr = guest_phys(response);
        sg[count].len = response_len;
        sg[count].writable = 1;
        ++count;
        if (virtio_queue_submit(&gpu_device, &control_queue, sg, count) < 0)
        {
            klog_error("virtio-gpu: control queue submit failed");
            return -1;
        }
        if (expected_response != 0 && hdr->type != expected_response)
        {
            char message[64];
            const char *prefix = "virtio-gpu: bad response type=";
            size_t pos = 0;
            uint32_t value = hdr->type;
            char digits[8];
            size_t digits_count = 0;
            for (const char *p = prefix; *p; ++p)
                message[pos++] = *p;
            if (value == 0)
                digits[digits_count++] = '0';
            while (value > 0 && digits_count < sizeof(digits))
            {
                digits[digits_count++] = (char)('0' + value % 10u);
                value /= 10u;
            }
            while (digits_count > 0)
                message[pos++] = digits[--digits_count];
            message[pos] = '\0';
            klog_error(message);
            return -1;
        }
        return 0;
    }
    return virtio_queue_submit(&gpu_device, &control_queue, sg, count);
}

static int gpu_send_nodata(const void *request, uint32_t request_len,
                           const void *extra, uint32_t extra_len)
{
    struct virtio_gpu_ctrl_hdr response;
    return gpu_send(request, request_len, extra, extra_len, &response,
                    (uint32_t)sizeof(response), VIRTIO_GPU_RESP_OK_NODATA);
}

static void gpu_fill_hdr(struct virtio_gpu_ctrl_hdr *hdr, uint32_t type)
{
    for (size_t i = 0; i < sizeof(*hdr); ++i)
        ((uint8_t *)hdr)[i] = 0;
    hdr->type = type;
}

static void gpu_fill_hdr_ctx(struct virtio_gpu_ctrl_hdr *hdr, uint32_t type, uint32_t ctx_id)
{
    gpu_fill_hdr(hdr, type);
    hdr->ctx_id = ctx_id;
}

static uint32_t gpu_alloc_resource_id(void)
{
    uint32_t id = next_resource_id++;
    if (next_resource_id == 0)
        next_resource_id = 1;
    return id;
}

static void gpu_query_display_info(struct virtio_gpu_mode *mode)
{
    struct virtio_gpu_ctrl_hdr request;
    struct virtio_gpu_resp_display_info *response;
    uint32_t i;

    mode->width = VIRTIO_GPU_DEFAULT_WIDTH;
    mode->height = VIRTIO_GPU_DEFAULT_HEIGHT;
    mode->scanout_id = 0;

    response = (struct virtio_gpu_resp_display_info *)kalloc_zero(sizeof(*response));
    if (!response)
        return;
    gpu_fill_hdr(&request, VIRTIO_GPU_CMD_GET_DISPLAY_INFO);
    if (gpu_send(&request, (uint32_t)sizeof(request), NULL, 0, response,
                 (uint32_t)sizeof(*response), VIRTIO_GPU_RESP_OK_DISPLAY_INFO) == 0)
    {
        for (i = 0; i < VIRTIO_GPU_MAX_SCANOUTS; ++i)
        {
            const struct virtio_gpu_display_one *display = &response->pmodes[i];
            if (display->rect.width == 0 || display->rect.height == 0)
                continue;
            mode->width = display->rect.width;
            mode->height = display->rect.height;
            mode->scanout_id = i;
            if (display->enabled != 0)
                break;
        }
    }
    else
    {
        klog_warn("virtio-gpu: GET_DISPLAY_INFO failed, using default mode");
    }
    kfree(response);

    /* Prefer a 1080p scanout: the host mode often reflects the window
     * size (1024x768 under headless/QEMU defaults), while a 1920x1080
     * resource is accepted by virtio-gpu hosts and scaled to fit. */
    if (mode->width < CONFIG_DISPLAY_WIDTH || mode->height < CONFIG_DISPLAY_HEIGHT)
    {
        mode->width = CONFIG_DISPLAY_WIDTH;
        mode->height = CONFIG_DISPLAY_HEIGHT;
        klog_info("virtio-gpu: 1080p scanout requested (1920x1080)");
    }
}

int virtio_gpu_init(void)
{
    if (gpu_ready)
        return 0;
    /* Negotiate VirGL/EDID only for now: this device's 2D scanout path
     * is the present path, and BLOB/CONTEXT_INIT get enabled with the
     * 3D context setup that uses them. */
    if (virtio_pci_probe_ex(&gpu_device, VIRTIO_PCI_DEVICE_ID_GPU,
                            (uint64_t)1u << VIRTIO_GPU_F_VIRGL |
                                (uint64_t)1u << VIRTIO_GPU_F_EDID) < 0)
        return -1;
    gpu_features = gpu_device.accepted_features;

    if (gpu_device.device_cfg)
    {
        volatile uint32_t *config = (volatile uint32_t *)gpu_device.device_cfg;
        uint32_t count = config[2]; /* num_scanouts */
        if (count > 0 && count <= VIRTIO_GPU_MAX_SCANOUTS)
            scanout_count = count;
    }

    if (virtio_queue_setup(&gpu_device, 0u, VIRTIO_GPU_CONTROL_QUEUE_SIZE,
                           &control_queue) < 0)
    {
        klog_error("virtio-gpu: control queue setup failed");
        return -1;
    }
    if (virtio_pci_finish_init(&gpu_device) < 0)
        return -1;

    gpu_ready = 1;
    gpu_query_display_info(&preferred_mode);
    klog_info("virtio-gpu: 2D driver ready");
    return 0;
}

int virtio_gpu_available(void)
{
    return gpu_ready;
}

const struct virtio_gpu_mode *virtio_gpu_preferred_mode(void)
{
    return gpu_ready ? &preferred_mode : NULL;
}

uint32_t virtio_gpu_scanout_count(void)
{
    return scanout_count;
}

int virtio_gpu_resource_create(uint32_t width, uint32_t height, uint32_t format,
                               struct virtio_gpu_resource *resource)
{
    struct virtio_gpu_resource_create_2d request;

    if (!gpu_ready || !resource || width == 0 || height == 0)
        return -1;
    for (size_t i = 0; i < sizeof(*resource); ++i)
        ((uint8_t *)resource)[i] = 0;

    resource->id = gpu_alloc_resource_id();
    resource->width = width;
    resource->height = height;
    resource->depth = 1;
    resource->format = format;

    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_CREATE_2D);
    request.resource_id = resource->id;
    request.format = format;
    request.width = width;
    request.height = height;
    if (gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0) < 0)
        return -1;
    resource->created = 1;
    return 0;
}

int virtio_gpu_resource_attach_backing(struct virtio_gpu_resource *resource,
                                       void *backing, uint32_t backing_len)
{
    struct virtio_gpu_resource_attach_backing request;
    struct virtio_gpu_mem_entry entry;

    if (!gpu_ready || !resource || !resource->created || !backing || backing_len == 0)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING);
    request.resource_id = resource->id;
    request.nr_entries = 1;
    entry.addr = guest_phys(backing);
    entry.length = backing_len;
    entry.padding = 0;
    if (gpu_send_nodata(&request, (uint32_t)sizeof(request), &entry,
                        (uint32_t)sizeof(entry)) < 0)
        return -1;
    resource->backing = backing;
    resource->backing_len = backing_len;
    resource->attached = 1;
    return 0;
}

int virtio_gpu_resource_detach_backing(struct virtio_gpu_resource *resource)
{
    struct virtio_gpu_resource_detach_backing request;

    if (!gpu_ready || !resource || !resource->created || !resource->attached)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING);
    request.resource_id = resource->id;
    request.padding = 0;
    if (gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0) < 0)
        return -1;
    resource->attached = 0;
    resource->backing = NULL;
    resource->backing_len = 0;
    return 0;
}

int virtio_gpu_resource_destroy(struct virtio_gpu_resource *resource)
{
    struct virtio_gpu_resource_unref request;

    if (!gpu_ready || !resource || !resource->created)
        return -1;
    if (resource->attached && virtio_gpu_resource_detach_backing(resource) < 0)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_UNREF);
    request.resource_id = resource->id;
    request.padding = 0;
    if (gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0) < 0)
        return -1;
    resource->created = 0;
    resource->scanout_bound = 0;
    return 0;
}

int virtio_gpu_set_scanout(struct virtio_gpu_resource *resource, uint32_t scanout_id,
                           uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    struct virtio_gpu_set_scanout request;

    if (!gpu_ready || scanout_id >= scanout_count)
        return -1;
    if (resource && !resource->created)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_SET_SCANOUT);
    request.rect.x = x;
    request.rect.y = y;
    request.rect.width = width;
    request.rect.height = height;
    request.scanout_id = scanout_id;
    request.resource_id = resource ? resource->id : 0;
    if (gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0) < 0)
        return -1;
    if (resource)
        resource->scanout_bound = 1;
    return 0;
}

int virtio_gpu_transfer_to_host_2d(struct virtio_gpu_resource *resource,
                                   uint32_t x, uint32_t y, uint32_t width,
                                   uint32_t height, uint64_t offset)
{
    struct virtio_gpu_transfer_to_host_2d request;

    if (!gpu_ready || !resource || !resource->created || !resource->attached)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D);
    request.rect.x = x;
    request.rect.y = y;
    request.rect.width = width;
    request.rect.height = height;
    request.offset = offset;
    request.resource_id = resource->id;
    request.padding = 0;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

int virtio_gpu_resource_flush(struct virtio_gpu_resource *resource,
                              uint32_t x, uint32_t y, uint32_t width, uint32_t height)
{
    struct virtio_gpu_resource_flush request;

    if (!gpu_ready || !resource || !resource->created)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_FLUSH);
    request.rect.x = x;
    request.rect.y = y;
    request.rect.width = width;
    request.rect.height = height;
    request.resource_id = resource->id;
    request.padding = 0;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

/* ---- 3D / VirGL ---- */

int virtio_gpu_has_virgl(void)
{
    return gpu_ready && (gpu_features & ((uint64_t)1u << VIRTIO_GPU_F_VIRGL)) != 0;
}

int virtio_gpu_has_blob(void)
{
    return gpu_ready && (gpu_features & ((uint64_t)1u << VIRTIO_GPU_F_RESOURCE_BLOB)) != 0;
}

uint64_t virtio_gpu_features(void)
{
    return gpu_ready ? gpu_features : 0;
}

static int gpu_require_virgl(void)
{
    return (gpu_ready && virtio_gpu_has_virgl()) ? 0 : -1;
}

int virtio_gpu_context_create(uint32_t ctx_id, uint32_t capset_id, const char *name)
{
    struct virtio_gpu_ctx_create request;
    size_t name_len = 0;

    if (gpu_require_virgl() < 0 || ctx_id == 0)
        return -1;
    for (size_t i = 0; i < sizeof(request); ++i)
        ((uint8_t *)&request)[i] = 0;
    gpu_fill_hdr_ctx(&request.hdr, VIRTIO_GPU_CMD_CTX_CREATE, ctx_id);
    if (name)
    {
        while (name[name_len] && name_len < sizeof(request.debug_name))
        {
            request.debug_name[name_len] = name[name_len];
            ++name_len;
        }
    }
    request.nlen = (uint32_t)name_len;
    request.context_init = capset_id & 0xFFu;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

int virtio_gpu_context_destroy(uint32_t ctx_id)
{
    struct virtio_gpu_ctx_destroy request;

    if (gpu_require_virgl() < 0 || ctx_id == 0)
        return -1;
    gpu_fill_hdr_ctx(&request.hdr, VIRTIO_GPU_CMD_CTX_DESTROY, ctx_id);
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

static int gpu_context_resource(uint32_t ctx_id, struct virtio_gpu_resource *resource,
                                int attach)
{
    struct virtio_gpu_ctx_resource request;

    if (gpu_require_virgl() < 0 || ctx_id == 0 || !resource || !resource->created)
        return -1;
    gpu_fill_hdr_ctx(&request.hdr,
                     attach ? VIRTIO_GPU_CMD_CTX_ATTACH_RESOURCE
                            : VIRTIO_GPU_CMD_CTX_DETACH_RESOURCE,
                     ctx_id);
    request.resource_id = resource->id;
    request.padding = 0;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

int virtio_gpu_context_attach_resource(uint32_t ctx_id, struct virtio_gpu_resource *resource)
{
    return gpu_context_resource(ctx_id, resource, 1);
}

int virtio_gpu_context_detach_resource(uint32_t ctx_id, struct virtio_gpu_resource *resource)
{
    return gpu_context_resource(ctx_id, resource, 0);
}

int virtio_gpu_resource_create_3d(const struct virtio_gpu_3d_params *params,
                                  struct virtio_gpu_resource *resource)
{
    struct virtio_gpu_resource_create_3d request;

    if (gpu_require_virgl() < 0 || !params || !resource || params->width == 0 ||
        params->height == 0)
        return -1;
    for (size_t i = 0; i < sizeof(*resource); ++i)
        ((uint8_t *)resource)[i] = 0;

    resource->id = gpu_alloc_resource_id();
    resource->width = params->width;
    resource->height = params->height;
    resource->depth = params->depth ? params->depth : 1;
    resource->format = VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    resource->target = params->target;
    resource->bind = params->bind;
    resource->array_size = params->array_size;
    resource->last_level = params->last_level;
    resource->nr_samples = params->nr_samples;
    resource->flags = params->flags;

    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_CREATE_3D);
    request.resource_id = resource->id;
    request.target = params->target;
    request.format = resource->format;
    request.bind = params->bind;
    request.width = params->width;
    request.height = params->height;
    request.depth = resource->depth;
    request.array_size = params->array_size;
    request.last_level = params->last_level;
    request.nr_samples = params->nr_samples;
    request.flags = params->flags;
    request.padding = 0;
    if (gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0) < 0)
        return -1;
    resource->created = 1;
    resource->is_3d = 1;
    return 0;
}

int virtio_gpu_submit_3d(uint32_t ctx_id, const void *commands, uint32_t length)
{
    struct virtio_gpu_cmd_submit request;

    if (gpu_require_virgl() < 0 || ctx_id == 0 || !commands || length == 0)
        return -1;
    gpu_fill_hdr_ctx(&request.hdr, VIRTIO_GPU_CMD_SUBMIT_3D, ctx_id);
    request.size = length;
    request.padding = 0;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), commands, length);
}

static int gpu_transfer_3d(struct virtio_gpu_resource *resource,
                           const struct virtio_gpu_box *box, uint64_t offset,
                           uint32_t level, uint32_t stride, uint32_t layer_stride,
                           int to_host)
{
    struct virtio_gpu_transfer_host_3d request;

    if (gpu_require_virgl() < 0 || !resource || !resource->created || !box)
        return -1;
    gpu_fill_hdr(&request.hdr,
                 to_host ? VIRTIO_GPU_CMD_TRANSFER_TO_HOST_3D
                         : VIRTIO_GPU_CMD_TRANSFER_FROM_HOST_3D);
    request.box.x = box->x;
    request.box.y = box->y;
    request.box.z = box->z;
    request.box.width = box->width;
    request.box.height = box->height;
    request.box.depth = box->depth;
    request.offset = offset;
    request.resource_id = resource->id;
    request.level = level;
    request.stride = stride;
    request.layer_stride = layer_stride;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

int virtio_gpu_transfer_host_3d(struct virtio_gpu_resource *resource,
                                const struct virtio_gpu_box *box, uint64_t offset,
                                uint32_t level, uint32_t stride, uint32_t layer_stride)
{
    return gpu_transfer_3d(resource, box, offset, level, stride, layer_stride, 1);
}

int virtio_gpu_transfer_from_host_3d(struct virtio_gpu_resource *resource,
                                     const struct virtio_gpu_box *box, uint64_t offset,
                                     uint32_t level, uint32_t stride, uint32_t layer_stride)
{
    return gpu_transfer_3d(resource, box, offset, level, stride, layer_stride, 0);
}

/* ---- Blob resources ---- */

int virtio_gpu_resource_create_blob(struct virtio_gpu_resource *resource,
                                    uint32_t blob_mem, uint32_t blob_flags,
                                    uint64_t blob_id, uint64_t size,
                                    void *backing, uint32_t backing_len)
{
    struct virtio_gpu_resource_create_blob request;
    struct virtio_gpu_mem_entry entry;

    if (!gpu_ready || !virtio_gpu_has_blob() || !resource || blob_mem == 0 || size == 0)
        return -1;
    if ((blob_mem & ~0x3u) != 0 ||
        ((blob_mem & VIRTIO_GPU_BLOB_MEM_HOST3D) != 0 && !virtio_gpu_has_virgl()))
        return -1;
    for (size_t i = 0; i < sizeof(*resource); ++i)
        ((uint8_t *)resource)[i] = 0;

    resource->id = gpu_alloc_resource_id();
    resource->blob_id = blob_id;
    resource->flags = blob_flags;

    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_CREATE_BLOB);
    request.resource_id = resource->id;
    request.blob_mem = blob_mem;
    request.blob_flags = blob_flags;
    request.nr_entries = backing ? 1u : 0u;
    request.blob_id = blob_id;
    request.size = size;

    if (backing)
    {
        entry.addr = guest_phys(backing);
        entry.length = backing_len ? backing_len : (uint32_t)size;
        entry.padding = 0;
        if (gpu_send_nodata(&request, (uint32_t)sizeof(request), &entry,
                            (uint32_t)sizeof(entry)) < 0)
            return -1;
        resource->backing = backing;
        resource->backing_len = entry.length;
        resource->attached = 1;
    }
    else if (gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0) < 0)
    {
        return -1;
    }
    resource->created = 1;
    resource->is_blob = 1;
    return 0;
}

int virtio_gpu_resource_map_blob(struct virtio_gpu_resource *resource,
                                 uint64_t offset, uint32_t *map_info)
{
    struct virtio_gpu_resource_map_blob request;
    struct virtio_gpu_resp_map_info response;

    if (!gpu_ready || !virtio_gpu_has_blob() || !resource || !resource->created ||
        !resource->is_blob)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_MAP_BLOB);
    request.resource_id = resource->id;
    request.padding = 0;
    request.offset = offset;
    if (gpu_send(&request, (uint32_t)sizeof(request), NULL, 0, &response,
                 (uint32_t)sizeof(response), VIRTIO_GPU_RESP_OK_MAP_INFO) < 0)
        return -1;
    if (map_info)
        *map_info = response.map_info & 0x0Fu;
    return 0;
}

int virtio_gpu_resource_unmap_blob(struct virtio_gpu_resource *resource)
{
    struct virtio_gpu_resource_unmap_blob request;

    if (!gpu_ready || !virtio_gpu_has_blob() || !resource || !resource->created ||
        !resource->is_blob)
        return -1;
    gpu_fill_hdr(&request.hdr, VIRTIO_GPU_CMD_RESOURCE_UNMAP_BLOB);
    request.resource_id = resource->id;
    request.padding = 0;
    return gpu_send_nodata(&request, (uint32_t)sizeof(request), NULL, 0);
}

int virtio_gpu_present_resource_region(struct virtio_gpu_resource *resource,
                                       uint32_t x, uint32_t y, uint32_t width,
                                       uint32_t height)
{
    uint64_t offset;

    if (!resource || !resource->created || !resource->attached || width == 0 ||
        height == 0 || x >= resource->width || y >= resource->height ||
        width > resource->width - x || height > resource->height - y)
        return -1;
    /* Transfer full-width band covering [y, y + height) so backing layout
     * stays contiguous across every Virtio-GPU host implementation, then
     * flush only the exact damaged rectangle. */
    offset = (uint64_t)y * resource->width * sizeof(uint32_t);
    if (virtio_gpu_transfer_to_host_2d(resource, 0, y, resource->width, height,
                                       offset) < 0)
        return -1;
    return virtio_gpu_resource_flush(resource, x, y, width, height);
}

int virtio_gpu_present_resource(struct virtio_gpu_resource *resource)
{
    if (!resource)
        return -1;
    return virtio_gpu_present_resource_region(resource, 0, 0, resource->width,
                                              resource->height);
}
