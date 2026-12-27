#include "virtio.h"

#include "klog.h"
#include "memory.h"

/*
 * Offsets within virtio_pci_common_cfg (modern PCI transport).
 */
#define VIRTIO_COMMON_DEVICE_FEATURE_SELECT 0x00u
#define VIRTIO_COMMON_DEVICE_FEATURE 0x04u
#define VIRTIO_COMMON_DRIVER_FEATURE_SELECT 0x08u
#define VIRTIO_COMMON_DRIVER_FEATURE 0x0Cu
#define VIRTIO_COMMON_MSIX_CONFIG 0x10u
#define VIRTIO_COMMON_NUM_QUEUES 0x12u
#define VIRTIO_COMMON_DEVICE_STATUS 0x14u
#define VIRTIO_COMMON_CONFIG_GENERATION 0x15u
#define VIRTIO_COMMON_QUEUE_SELECT 0x16u
#define VIRTIO_COMMON_QUEUE_SIZE 0x18u
#define VIRTIO_COMMON_QUEUE_MSIX_VECTOR 0x1Au
#define VIRTIO_COMMON_QUEUE_ENABLE 0x1Cu
#define VIRTIO_COMMON_QUEUE_NOTIFY_OFF 0x1Eu
#define VIRTIO_COMMON_QUEUE_DESC 0x20u
#define VIRTIO_COMMON_QUEUE_DRIVER 0x28u
#define VIRTIO_COMMON_QUEUE_DEVICE 0x30u

#define VIRTIO_QUEUE_MAX_SIZE 256u
#define VIRTIO_SUBMIT_POLL_LIMIT 20000000u
#define VIRTIO_DMA_ALIGN 4096u

static inline void virtio_compiler_barrier(void)
{
    __asm__ __volatile__("" ::: "memory");
}

/* Full hardware memory fence safe on all i686 CPUs (no SSE required). */
static inline void virtio_mb(void)
{
    __asm__ __volatile__("lock; addl $0, (%%esp)" ::: "memory", "cc");
}

static void virtio_zero_bytes(void *ptr, size_t len)
{
    uint8_t *dst = (uint8_t *)ptr;
    for (size_t i = 0; i < len; ++i)
        dst[i] = 0;
}

static uint8_t common_read8(const struct virtio_device *dev, uint32_t offset)
{
    return dev->common_cfg[offset];
}

static void common_write8(struct virtio_device *dev, uint32_t offset, uint8_t value)
{
    dev->common_cfg[offset] = value;
}

static uint16_t common_read16(const struct virtio_device *dev, uint32_t offset)
{
    volatile uint16_t *reg = (volatile uint16_t *)(dev->common_cfg + offset);
    return *reg;
}

static void common_write16(struct virtio_device *dev, uint32_t offset, uint16_t value)
{
    volatile uint16_t *reg = (volatile uint16_t *)(dev->common_cfg + offset);
    *reg = value;
}

static uint32_t common_read32(const struct virtio_device *dev, uint32_t offset)
{
    volatile uint32_t *reg = (volatile uint32_t *)(dev->common_cfg + offset);
    return *reg;
}

static void common_write32(struct virtio_device *dev, uint32_t offset, uint32_t value)
{
    volatile uint32_t *reg = (volatile uint32_t *)(dev->common_cfg + offset);
    *reg = value;
}

static void common_write64(struct virtio_device *dev, uint32_t offset, uint64_t value)
{
    common_write32(dev, offset, (uint32_t)value);
    common_write32(dev, offset + 4u, (uint32_t)(value >> 32));
}

static uint8_t device_status_read(const struct virtio_device *dev)
{
    return common_read8(dev, VIRTIO_COMMON_DEVICE_STATUS);
}

static void device_status_write(struct virtio_device *dev, uint8_t value)
{
    common_write8(dev, VIRTIO_COMMON_DEVICE_STATUS, value);
}

static uint64_t pci_bar_address(const struct pci_device_info *info, uint8_t bar_index)
{
    uint32_t raw;

    if (!info || bar_index >= 6u)
        return 0;
    raw = info->bar[bar_index];
    if (raw == 0 || (raw & 0x1u) != 0)
        return 0; /* empty or I/O BAR: modern Virtio caps live in MMIO BARs */
    if (((raw >> 1) & 0x3u) == 0x2u)
    {
        uint64_t high;
        if (bar_index + 1u >= 6u)
            return 0;
        high = info->bar[bar_index + 1u];
        return (high << 32) | (uint64_t)(raw & 0xFFFFFFF0u);
    }
    return (uint64_t)(raw & 0xFFFFFFF0u);
}

static int virtio_parse_capabilities(struct virtio_device *dev)
{
    const struct pci_device_info *info = &dev->pci;
    uint8_t cap_offset;
    unsigned int guard;

    cap_offset = pci_config_read8(info->bus, info->slot, info->function, 0x34u);
    for (guard = 0; cap_offset != 0 && guard < 48u; ++guard)
    {
        uint8_t cap_id = pci_config_read8(info->bus, info->slot, info->function, cap_offset);
        uint8_t next = pci_config_read8(info->bus, info->slot, info->function,
                                         (uint8_t)(cap_offset + 1u));
        uint8_t cfg_type;

        if (cap_id == 0x09u) /* PCI_CAP_ID_VNDR */
        {
            uint8_t bar_index = pci_config_read8(info->bus, info->slot, info->function,
                                                  (uint8_t)(cap_offset + 4u));
            uint32_t offset = pci_config_read32(info->bus, info->slot, info->function,
                                                (uint8_t)(cap_offset + 8u));
            uint64_t bar_base = pci_bar_address(info, bar_index);
            cfg_type = pci_config_read8(info->bus, info->slot, info->function,
                                        (uint8_t)(cap_offset + 3u));
            if (bar_base != 0)
            {
                volatile uint8_t *base = (volatile uint8_t *)(uintptr_t)bar_base + offset;
                switch (cfg_type)
                {
                case VIRTIO_PCI_CAP_COMMON_CFG:
                    dev->common_cfg = base;
                    break;
                case VIRTIO_PCI_CAP_NOTIFY_CFG:
                    dev->notify_cfg = base;
                    dev->notify_multiplier = pci_config_read32(
                        info->bus, info->slot, info->function, (uint8_t)(cap_offset + 16u));
                    if (dev->notify_multiplier == 0)
                        dev->notify_multiplier = 4u;
                    break;
                case VIRTIO_PCI_CAP_ISR_CFG:
                    dev->isr_cfg = base;
                    break;
                case VIRTIO_PCI_CAP_DEVICE_CFG:
                    dev->device_cfg = base;
                    break;
                default:
                    break;
                }
            }
        }
        cap_offset = next;
    }
    return (dev->common_cfg && dev->notify_cfg) ? 0 : -1;
}

static int virtio_negotiate_features(struct virtio_device *dev, uint64_t extra_features)
{
    uint64_t offered;
    uint64_t accepted = 0;
    uint8_t status;

    common_write32(dev, VIRTIO_COMMON_DEVICE_FEATURE_SELECT, 0u);
    offered = common_read32(dev, VIRTIO_COMMON_DEVICE_FEATURE);
    common_write32(dev, VIRTIO_COMMON_DEVICE_FEATURE_SELECT, 1u);
    offered |= (uint64_t)common_read32(dev, VIRTIO_COMMON_DEVICE_FEATURE) << 32;

    if ((offered & ((uint64_t)1u << VIRTIO_F_VERSION_1)) == 0)
    {
        klog_error("virtio: device does not offer VIRTIO_F_VERSION_1");
        return -1;
    }
    accepted |= (uint64_t)1u << VIRTIO_F_VERSION_1;
    accepted |= offered & extra_features;

    common_write32(dev, VIRTIO_COMMON_DRIVER_FEATURE_SELECT, 0u);
    common_write32(dev, VIRTIO_COMMON_DRIVER_FEATURE, (uint32_t)accepted);
    common_write32(dev, VIRTIO_COMMON_DRIVER_FEATURE_SELECT, 1u);
    common_write32(dev, VIRTIO_COMMON_DRIVER_FEATURE, (uint32_t)(accepted >> 32));
    dev->accepted_features = accepted;

    status = device_status_read(dev);
    device_status_write(dev, (uint8_t)(status | VIRTIO_STATUS_FEATURES_OK));
    status = device_status_read(dev);
    if ((status & VIRTIO_STATUS_FEATURES_OK) == 0)
    {
        klog_error("virtio: FEATURES_OK not acknowledged by device");
        return -1;
    }
    return 0;
}

int virtio_pci_probe_ex(struct virtio_device *dev, uint16_t pci_device_id,
                        uint64_t extra_features)
{
    uint32_t timeout;
    uint8_t status;

    if (!dev)
        return -1;
    for (size_t i = 0; i < sizeof(*dev); ++i)
        ((uint8_t *)dev)[i] = 0;

    if (pci_find_device(VIRTIO_PCI_VENDOR_ID, pci_device_id, &dev->pci) < 0)
        return -1;

    pci_enable_device(&dev->pci, (uint16_t)(PCI_COMMAND_MEMORY_SPACE |
                                            PCI_COMMAND_BUS_MASTER));

    if (virtio_parse_capabilities(dev) < 0)
    {
        klog_error("virtio: missing common/notify PCI capabilities");
        return -1;
    }

    /* Reset, then acknowledge the device. */
    device_status_write(dev, 0u);
    for (timeout = 0; timeout < 100000u; ++timeout)
    {
        if (device_status_read(dev) == 0)
            break;
    }
    if (device_status_read(dev) != 0)
    {
        klog_error("virtio: device reset timed out");
        return -1;
    }

    dev->num_queues = common_read16(dev, VIRTIO_COMMON_NUM_QUEUES);

    status = device_status_read(dev);
    device_status_write(dev, (uint8_t)(status | VIRTIO_STATUS_ACKNOWLEDGE));
    status = device_status_read(dev);
    device_status_write(dev, (uint8_t)(status | VIRTIO_STATUS_DRIVER));

    if (virtio_negotiate_features(dev, extra_features) < 0)
    {
        device_status_write(dev, VIRTIO_STATUS_FAILED);
        return -1;
    }

    dev->initialized = 1;
    return 0;
}

int virtio_pci_probe(struct virtio_device *dev, uint16_t pci_device_id)
{
    return virtio_pci_probe_ex(dev, pci_device_id, 0u);
}

int virtio_pci_finish_init(struct virtio_device *dev)
{
    uint8_t status;

    if (!dev || !dev->initialized)
        return -1;
    status = device_status_read(dev);
    device_status_write(dev, (uint8_t)(status | VIRTIO_STATUS_DRIVER_OK));
    return 0;
}

static int virtio_align_down_power_of_two(uint16_t value)
{
    uint16_t result = 1u;
    while ((uint16_t)(result << 1) <= value && (result << 1) != 0)
        result = (uint16_t)(result << 1);
    return result;
}

int virtio_queue_setup(struct virtio_device *dev, uint16_t queue_index,
                       uint16_t queue_size, struct virtio_queue *queue)
{
    uint16_t max_size;
    uint16_t size;
    size_t desc_bytes;
    size_t avail_bytes;
    size_t used_bytes;
    size_t i;

    if (!dev || !dev->initialized || !queue)
        return -1;
    for (i = 0; i < sizeof(*queue); ++i)
        ((uint8_t *)queue)[i] = 0;

    common_write16(dev, VIRTIO_COMMON_QUEUE_SELECT, queue_index);
    max_size = common_read16(dev, VIRTIO_COMMON_QUEUE_SIZE);
    if (max_size == 0)
        return -1;
    if (queue_size == 0 || queue_size > max_size)
        size = (uint16_t)virtio_align_down_power_of_two(max_size);
    else
        size = (uint16_t)virtio_align_down_power_of_two(queue_size);
    if (size > VIRTIO_QUEUE_MAX_SIZE)
        size = VIRTIO_QUEUE_MAX_SIZE;
    if (size < 8u)
        return -1;

    desc_bytes = (size_t)size * sizeof(struct virtio_ring_desc);
    avail_bytes = sizeof(uint16_t) * 2u + (size_t)size * sizeof(uint16_t) + sizeof(uint16_t);
    used_bytes = sizeof(uint16_t) * 2u + (size_t)size * sizeof(struct virtio_ring_used_elem) +
                 sizeof(uint16_t);

    queue->desc = (struct virtio_ring_desc *)kalloc_aligned(desc_bytes, VIRTIO_DMA_ALIGN);
    queue->avail = (struct virtio_ring_avail *)kalloc_aligned(avail_bytes, VIRTIO_DMA_ALIGN);
    queue->used = (struct virtio_ring_used *)kalloc_aligned(used_bytes, VIRTIO_DMA_ALIGN);
    if (!queue->desc || !queue->avail || !queue->used)
    {
        virtio_queue_cleanup(queue);
        return -1;
    }
    virtio_zero_bytes(queue->desc, desc_bytes);
    virtio_zero_bytes(queue->avail, avail_bytes);
    virtio_zero_bytes(queue->used, used_bytes);
    spinlock_init(&queue->lock);

    queue->size = size;
    queue->index = queue_index;
    queue->next_avail = 0;
    queue->last_used = 0;
    queue->avail->flags = VIRTIO_AVAIL_F_NO_INTERRUPT; /* polling driver */

    common_write16(dev, VIRTIO_COMMON_QUEUE_SIZE, size);
    common_write64(dev, VIRTIO_COMMON_QUEUE_DESC, (uint64_t)(uintptr_t)queue->desc);
    common_write64(dev, VIRTIO_COMMON_QUEUE_DRIVER, (uint64_t)(uintptr_t)queue->avail);
    common_write64(dev, VIRTIO_COMMON_QUEUE_DEVICE, (uint64_t)(uintptr_t)queue->used);
    common_write16(dev, VIRTIO_COMMON_QUEUE_MSIX_VECTOR, 0xFFFFu);
    virtio_mb();
    common_write16(dev, VIRTIO_COMMON_QUEUE_ENABLE, 1u);
    queue->notify_off = common_read16(dev, VIRTIO_COMMON_QUEUE_NOTIFY_OFF);
    return 0;
}

void virtio_queue_cleanup(struct virtio_queue *queue)
{
    if (!queue)
        return;
    kfree_aligned(queue->desc);
    kfree_aligned(queue->avail);
    kfree_aligned(queue->used);
    queue->desc = NULL;
    queue->avail = NULL;
    queue->used = NULL;
}

int virtio_queue_submit(struct virtio_device *dev, struct virtio_queue *queue,
                        const struct virtio_sg *sg, size_t sg_count)
{
    uint16_t head;
    uint16_t slot;
    volatile uint16_t *notify_addr;
    uint32_t poll;
    uint32_t irq_flags;

    if (!dev || !queue || !sg || sg_count == 0 || sg_count > queue->size)
        return -1;
    if (!queue->desc || !queue->avail || !queue->used || !dev->notify_cfg)
        return -1;

    spinlock_lock_irqsave(&queue->lock, &irq_flags);

    /* next_avail is the descriptor cursor and always stays inside the
     * descriptor table. avail->idx is the free-running request counter. */
    head = queue->next_avail;
    for (size_t i = 0; i < sg_count; ++i)
    {
        uint16_t index = (uint16_t)((head + i) % queue->size);
        struct virtio_ring_desc *desc = &queue->desc[index];

        desc->addr = sg[i].addr;
        desc->len = sg[i].len;
        desc->flags = (uint16_t)((i + 1u < sg_count ? VIRTIO_DESC_F_NEXT : 0u) |
                                 (sg[i].writable ? VIRTIO_DESC_F_WRITE : 0u));
        desc->next = (uint16_t)((index + 1u) % queue->size);
    }

    /* The available-ring position tracks avail->idx, not the number
     * of descriptors consumed by previous chains. */
    slot = (uint16_t)(queue->avail->idx % queue->size);
    queue->avail->ring[slot] = head;
    virtio_compiler_barrier();
    queue->avail->idx = (uint16_t)(queue->avail->idx + 1u);
    virtio_mb();

    notify_addr = (volatile uint16_t *)(dev->notify_cfg +
                                        (uintptr_t)queue->notify_off * dev->notify_multiplier);
    *notify_addr = queue->index;
    virtio_mb();

    for (poll = 0; poll < VIRTIO_SUBMIT_POLL_LIMIT; ++poll)
    {
        uint16_t used_idx = queue->used->idx;
        if (used_idx != queue->last_used)
        {
            virtio_mb();
            uint16_t used_index = (uint16_t)(queue->last_used % queue->size);
            uint32_t used_id = queue->used->ring[used_index].id;
            queue->last_used = (uint16_t)(queue->last_used + 1u);
            queue->next_avail = (uint16_t)((queue->next_avail + sg_count) % queue->size);
            spinlock_unlock_irqrestore(&queue->lock, irq_flags);
            if (used_id != head)
            {
                klog_error("virtio: used descriptor id mismatch");
                return -1;
            }
            return 0;
        }
        __asm__ __volatile__("pause");
    }
    spinlock_unlock_irqrestore(&queue->lock, irq_flags);
    klog_error("virtio: queue submit timed out");
    return -1;
}
