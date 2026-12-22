#ifndef VIRTIO_INPUT_H
#define VIRTIO_INPUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/input.h"
#include "micros/virtio_mmio.h"

/*
 * Pure user-space modern VirtIO-MMIO v2 Input (Device ID 18) driver (ADR-0272).
 * Single 4 KiB DMA page holds the 64-entry eventq virtqueue and 64 event slots.
 */
enum {
    VIRTIO_INPUT_QUEUE_SIZE = 64,
    VIRTIO_INPUT_RESET_POLL_LIMIT = 100000,
    VIRTIO_INPUT_DMA_PAGE_COUNT = 1,

    /* VirtIO-Input config select codes */
    VIRTIO_INPUT_CFG_UNSET = 0x00,
    VIRTIO_INPUT_CFG_ID_NAME = 0x01,
    VIRTIO_INPUT_CFG_ID_SERIAL = 0x02,

    /* Modifier bitmask for keycode translator */
    INPUT_MOD_SHIFT = 1U << 0,
    INPUT_MOD_CTRL = 1U << 1,
    INPUT_MOD_ALT = 1U << 2,
};

struct virtio_input_event {
    uint16_t type;
    uint16_t code;
    uint32_t value;
};

struct virtio_input_avail {
    uint16_t flags;
    uint16_t idx;
    uint16_t ring[VIRTIO_INPUT_QUEUE_SIZE];
    uint16_t used_event;
};

struct virtio_input_used {
    uint16_t flags;
    uint16_t idx;
    struct virtq_used_elem ring[VIRTIO_INPUT_QUEUE_SIZE];
    uint16_t avail_event;
};

struct virtio_input_layout {
    _Alignas(16) struct virtq_desc desc[VIRTIO_INPUT_QUEUE_SIZE];
    _Alignas(2) struct virtio_input_avail avail;
    _Alignas(4) struct virtio_input_used used;
    _Alignas(8) struct virtio_input_event events[VIRTIO_INPUT_QUEUE_SIZE];
};

struct virtio_input_dma {
    _Alignas(16) struct virtq_desc desc[VIRTIO_INPUT_QUEUE_SIZE];
    _Alignas(2) struct virtio_input_avail avail;
    _Alignas(4) struct virtio_input_used used;
    _Alignas(8) struct virtio_input_event events[VIRTIO_INPUT_QUEUE_SIZE];
    uint8_t pad[4096U - sizeof(struct virtio_input_layout)];
};

_Static_assert(sizeof(struct virtio_input_event) == 8U, "virtio_input_event ABI");
_Static_assert(
    sizeof(struct virtio_input_dma) == 4096U,
    "virtio_input_dma must fit in 1 DMA page"
);

struct virtio_input_device {
    bool initialized;
    uint32_t irq_source;
    uintptr_t mmio_base;
    uint16_t queue_size;
    uint16_t avail_idx;
    uint16_t last_used_idx;
    struct virtio_input_dma *dma;
    char dev_name[INPUT_DEV_NAME_MAX];
};

struct virtio_input_key_action {
    uint8_t vt_switch; /* 0 = none, 1..4 = Alt+F1..F4 VT switch */
    uint8_t text_len;
    char text[4];
};

bool virtio_input_init_mapped(
    struct virtio_input_device *device,
    struct virtio_input_dma *dma,
    const struct virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t irq_source
);

bool virtio_input_poll_event(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops,
    struct virtio_input_event *ev_out
);

void virtio_input_ack_irq(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops
);

void virtio_input_quiesce(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops
);

/* Translate Linux EV_KEY (code, value: 0=up, 1=down, 2=repeat) into ASCII/ANSI or VT switch. */
void virtio_input_translate_key(
    uint32_t *mod_mask,
    uint16_t code,
    uint32_t value,
    struct virtio_input_key_action *out
);

#endif
