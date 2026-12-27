#ifndef VIRTIO_H
#define VIRTIO_H

#include <stddef.h>
#include <stdint.h>

#include "pci.h"
#include "spinlock.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Common Virtio PCI (modern, split virtqueues) transport.
 *
 * This layer knows how to find a modern Virtio PCI device, negotiate
 * features, allocate/setup virtqueues and submit synchronous scatter-
 * gather requests. Device-specific drivers (GPU, block, net, ...) build
 * on virtio_pci_probe()/virtio_queue_setup()/virtio_queue_submit().
 */

#define VIRTIO_PCI_VENDOR_ID 0x1AF4u
/* Modern PCI device id = 0x1040 + virtio device id. GPU type is 16. */
#define VIRTIO_PCI_DEVICE_ID_GPU 0x1050u

#define VIRTIO_PCI_CAP_COMMON_CFG 1u
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2u
#define VIRTIO_PCI_CAP_ISR_CFG 3u
#define VIRTIO_PCI_CAP_DEVICE_CFG 4u
#define VIRTIO_PCI_CAP_PCI_CFG 5u

/* Device status bits (virtio_pci_common_cfg.device_status). */
#define VIRTIO_STATUS_ACKNOWLEDGE 0x01u
#define VIRTIO_STATUS_DRIVER 0x02u
#define VIRTIO_STATUS_DRIVER_OK 0x04u
#define VIRTIO_STATUS_FEATURES_OK 0x08u
#define VIRTIO_STATUS_FAILED 0x80u

/* Feature bits. */
#define VIRTIO_F_RING_INDIRECT_DESC 28u
#define VIRTIO_F_RING_EVENT_IDX 29u
#define VIRTIO_F_VERSION_1 32u
#define VIRTIO_F_IOMMU_PLATFORM 33u

/* virtio_ring flags. */
#define VIRTIO_DESC_F_NEXT 0x0001u
#define VIRTIO_DESC_F_WRITE 0x0002u
#define VIRTIO_AVAIL_F_NO_INTERRUPT 0x0001u
#define VIRTIO_USED_F_NO_NOTIFY 0x0001u

struct virtio_ring_desc
{
    uint64_t addr;
    uint32_t len;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct virtio_ring_used_elem
{
    uint32_t id;
    uint32_t len;
} __attribute__((packed));

struct virtio_ring_avail
{
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[];
} __attribute__((packed));

struct virtio_ring_used
{
    uint16_t flags;
    uint16_t idx;
    struct virtio_ring_used_elem ring[];
} __attribute__((packed));

struct virtio_queue
{
    struct virtio_ring_desc *desc;
    struct virtio_ring_avail *avail;
    struct virtio_ring_used *used;
    spinlock_t lock;
    uint16_t size;
    uint16_t index;
    uint16_t notify_off;
    uint16_t next_avail;
    uint16_t last_used;
};

struct virtio_device
{
    struct pci_device_info pci;
    volatile uint8_t *common_cfg;
    volatile uint8_t *notify_cfg;
    volatile uint8_t *isr_cfg;
    volatile uint8_t *device_cfg;
    uint32_t notify_multiplier;
    uint16_t num_queues;
    uint64_t accepted_features;
    int initialized;
};

/* One scatter-gather entry handed to virtio_queue_submit(). */
struct virtio_sg
{
    uint64_t addr; /* guest physical address */
    uint32_t len;
    uint8_t writable; /* device may write (response buffers) */
};

/*
 * Find and initialise the transport for a modern Virtio PCI device with
 * the given PCI device id. Resets the device, acknowledges it, and
 * negotiates VIRTIO_F_VERSION_1 plus any extra_features the device
 * offers (stored in dev->accepted_features). Callers must set up their
 * virtqueues and then call virtio_pci_finish_init() (sets DRIVER_OK).
 */
int virtio_pci_probe_ex(struct virtio_device *dev, uint16_t pci_device_id,
                        uint64_t extra_features);
int virtio_pci_probe(struct virtio_device *dev, uint16_t pci_device_id);

/* Mark the device ready for operation (DRIVER_OK). */
int virtio_pci_finish_init(struct virtio_device *dev);

/*
 * Allocate and enable a split virtqueue. queue_size is rounded down to
 * the largest power of two not exceeding the device maximum (and the
 * requested size when non-zero).
 */
int virtio_queue_setup(struct virtio_device *dev, uint16_t queue_index,
                       uint16_t queue_size, struct virtio_queue *queue);
void virtio_queue_cleanup(struct virtio_queue *queue);

/*
 * Submit one request synchronously: build the descriptor chain, publish
 * it on the available ring, notify the device and poll the used ring
 * until the request completes (or times out).
 */
int virtio_queue_submit(struct virtio_device *dev, struct virtio_queue *queue,
                        const struct virtio_sg *sg, size_t sg_count);

#ifdef __cplusplus
}
#endif

#endif
