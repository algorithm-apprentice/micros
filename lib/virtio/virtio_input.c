#include "lib/virtio/virtio_input.h"

static void vi_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        p[i] = 0U;
    }
}

static bool vi_ops_valid(const struct virtio_mmio_ops *ops)
{
    return ops != NULL
        && ops->read32 != NULL
        && ops->write32 != NULL
        && ops->fence != NULL
        && ops->virt_to_phys != NULL;
}

static bool vi_reset_slot(const struct virtio_mmio_ops *ops, uintptr_t base)
{
    ops->write32(ops->context, base, VIRTIO_MMIO_REG_STATUS, 0U);
    ops->fence(ops->context);
    for (uint32_t i = 0U; i < VIRTIO_INPUT_RESET_POLL_LIMIT; ++i) {
        if (ops->read32(ops->context, base, VIRTIO_MMIO_REG_STATUS) == 0U) {
            return true;
        }
        ops->fence(ops->context);
    }
    return false;
}

static void vi_read_name(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops
)
{
    static const char k_fallback[] = "virtio-input";
    uint32_t cfg_hdr;
    uint8_t sz;
    size_t out_len = 0U;

    /* Select VIRTIO_INPUT_CFG_ID_NAME (select=1, subsel=0) at config offset 0x100. */
    ops->write32(ops->context, device->mmio_base, VIRTIO_MMIO_REG_CONFIG, VIRTIO_INPUT_CFG_ID_NAME);
    ops->fence(ops->context);
    cfg_hdr = ops->read32(ops->context, device->mmio_base, VIRTIO_MMIO_REG_CONFIG);
    sz = (uint8_t)((cfg_hdr >> 16) & 0xffU);
    if (sz > 0U && ops->read8 != NULL) {
        size_t limit = sz < (INPUT_DEV_NAME_MAX - 1U) ? (size_t)sz : (INPUT_DEV_NAME_MAX - 1U);

        for (size_t i = 0U; i < limit; ++i) {
            uint8_t ch = ops->read8(
                ops->context, device->mmio_base, VIRTIO_MMIO_REG_CONFIG + 8U + (uint32_t)i
            );

            if (ch == 0U) {
                break;
            }
            if (ch >= 0x20U && ch < 0x7fU) {
                device->dev_name[out_len++] = (char)ch;
            }
        }
        device->dev_name[out_len] = '\0';
    }
    if (out_len == 0U) {
        for (size_t i = 0U; i < sizeof(k_fallback); ++i) {
            device->dev_name[i] = k_fallback[i];
        }
    }
}

bool virtio_input_init_mapped(
    struct virtio_input_device *device,
    struct virtio_input_dma *dma,
    const struct virtio_mmio_ops *ops,
    uintptr_t mapped_base,
    uint32_t irq_source
)
{
    uint32_t status;
    uint32_t features_hi;
    uint32_t queue_max;
    uint16_t qsz;
    uint64_t desc_pa;
    uint64_t avail_pa;
    uint64_t used_pa;

    if (device == NULL || dma == NULL || !vi_ops_valid(ops) || mapped_base == 0U) {
        return false;
    }
    if (
        ops->read32(ops->context, mapped_base, VIRTIO_MMIO_REG_MAGIC_VALUE) != VIRTIO_MMIO_MAGIC
        || ops->read32(ops->context, mapped_base, VIRTIO_MMIO_REG_VERSION) != VIRTIO_MMIO_VERSION_MODERN
        || ops->read32(ops->context, mapped_base, VIRTIO_MMIO_REG_DEVICE_ID) != VIRTIO_DEVICE_ID_INPUT
    ) {
        return false;
    }
    if (!vi_reset_slot(ops, mapped_base)) {
        return false;
    }

    vi_zero(device, sizeof(*device));
    vi_zero(dma, sizeof(*dma));
    device->mmio_base = mapped_base;
    device->irq_source = irq_source;
    device->dma = dma;

    status = VIRTIO_STATUS_ACKNOWLEDGE;
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_STATUS, status);
    status |= VIRTIO_STATUS_DRIVER;
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_STATUS, status);

    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL, 1U);
    ops->fence(ops->context);
    features_hi = ops->read32(ops->context, mapped_base, VIRTIO_MMIO_REG_DEVICE_FEATURES);
    if ((features_hi & VIRTIO_F_VERSION_1_HI) == 0U) {
        (void)vi_reset_slot(ops, mapped_base);
        return false;
    }
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 0U);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_DRIVER_FEATURES, 0U);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_DRIVER_FEATURES_SEL, 1U);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_DRIVER_FEATURES, VIRTIO_F_VERSION_1_HI);

    status |= VIRTIO_STATUS_FEATURES_OK;
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    if ((ops->read32(ops->context, mapped_base, VIRTIO_MMIO_REG_STATUS)
         & VIRTIO_STATUS_FEATURES_OK) == 0U) {
        (void)vi_reset_slot(ops, mapped_base);
        return false;
    }

    vi_read_name(device, ops);

    /* Configure eventq (queue 0) */
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_SEL, 0U);
    ops->fence(ops->context);
    queue_max = ops->read32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_NUM_MAX);
    if (queue_max == 0U) {
        (void)vi_reset_slot(ops, mapped_base);
        return false;
    }
    qsz = queue_max < VIRTIO_INPUT_QUEUE_SIZE ? (uint16_t)queue_max : (uint16_t)VIRTIO_INPUT_QUEUE_SIZE;
    device->queue_size = qsz;

    desc_pa = ops->virt_to_phys(ops->context, dma->desc);
    avail_pa = ops->virt_to_phys(ops->context, &dma->avail);
    used_pa = ops->virt_to_phys(ops->context, &dma->used);
    if (desc_pa == 0U || avail_pa == 0U || used_pa == 0U) {
        (void)vi_reset_slot(ops, mapped_base);
        return false;
    }

    for (uint16_t i = 0U; i < qsz; ++i) {
        uint64_t ev_pa = ops->virt_to_phys(ops->context, &dma->events[i]);

        if (ev_pa == 0U) {
            (void)vi_reset_slot(ops, mapped_base);
            return false;
        }
        dma->desc[i].addr = ev_pa;
        dma->desc[i].len = (uint32_t)sizeof(struct virtio_input_event);
        dma->desc[i].flags = VIRTQ_DESC_F_WRITE;
        dma->desc[i].next = 0U;
        dma->avail.ring[i] = i;
    }
    ops->fence(ops->context);
    dma->avail.idx = qsz;
    device->avail_idx = qsz;
    device->last_used_idx = 0U;
    ops->fence(ops->context);

    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_NUM, qsz);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_DESC_LOW, (uint32_t)desc_pa);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_DESC_HIGH, (uint32_t)(desc_pa >> 32));
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_DRIVER_LOW, (uint32_t)avail_pa);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_DRIVER_HIGH, (uint32_t)(avail_pa >> 32));
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_DEVICE_LOW, (uint32_t)used_pa);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_DEVICE_HIGH, (uint32_t)(used_pa >> 32));
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_READY, 1U);
    ops->fence(ops->context);

    status |= VIRTIO_STATUS_DRIVER_OK;
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_STATUS, status);
    ops->fence(ops->context);
    ops->write32(ops->context, mapped_base, VIRTIO_MMIO_REG_QUEUE_NOTIFY, 0U);
    ops->fence(ops->context);

    device->initialized = true;
    return true;
}

bool virtio_input_poll_event(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops,
    struct virtio_input_event *ev_out
)
{
    volatile struct virtio_input_used *used;
    uint16_t used_idx;
    uint16_t ring_slot;
    uint32_t desc_id;
    uint32_t byte_len;

    if (device == NULL || !device->initialized || !vi_ops_valid(ops) || ev_out == NULL) {
        return false;
    }
    used = &device->dma->used;
    ops->fence(ops->context);
    used_idx = used->idx;
    if (used_idx == device->last_used_idx) {
        return false;
    }
    /* Acquire barrier after observing used->idx before reading ring element and DMA payload. */
    ops->fence(ops->context);
    ring_slot = (uint16_t)(device->last_used_idx % device->queue_size);
    desc_id = used->ring[ring_slot].id;
    byte_len = used->ring[ring_slot].len;
    ++device->last_used_idx;

    if (desc_id >= device->queue_size) {
        return false;
    }
    if (byte_len >= sizeof(struct virtio_input_event)) {
        const volatile struct virtio_input_event *src = &device->dma->events[desc_id];

        ev_out->type = src->type;
        ev_out->code = src->code;
        ev_out->value = src->value;
    } else {
        ev_out->type = EV_SYN;
        ev_out->code = SYN_REPORT;
        ev_out->value = 0U;
    }

    /* Repost descriptor back to avail ring and notify device. */
    device->dma->avail.ring[device->avail_idx % device->queue_size] = (uint16_t)desc_id;
    ops->fence(ops->context);
    ++device->avail_idx;
    device->dma->avail.idx = device->avail_idx;
    ops->fence(ops->context);
    ops->write32(ops->context, device->mmio_base, VIRTIO_MMIO_REG_QUEUE_NOTIFY, 0U);
    ops->fence(ops->context);
    return true;
}

void virtio_input_ack_irq(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops
)
{
    uint32_t st;

    if (device == NULL || !device->initialized || !vi_ops_valid(ops)) {
        return;
    }
    st = ops->read32(ops->context, device->mmio_base, VIRTIO_MMIO_REG_INTERRUPT_STATUS);
    if (st != 0U) {
        ops->write32(ops->context, device->mmio_base, VIRTIO_MMIO_REG_INTERRUPT_ACK, st);
        ops->fence(ops->context);
    }
}

void virtio_input_quiesce(
    struct virtio_input_device *device,
    const struct virtio_mmio_ops *ops
)
{
    if (device != NULL && device->initialized && vi_ops_valid(ops)) {
        (void)vi_reset_slot(ops, device->mmio_base);
        device->initialized = false;
    }
}

static char keycode_to_ascii(uint16_t code, bool shift)
{
    static const char k_unshifted[58] = {
        0, 0x1b, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\x7f', '\t',
        'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n', 0,
        'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`', 0, '\\',
        'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0, '*', 0, ' ',
    };
    static const char k_shifted[58] = {
        0, 0x1b, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\x7f', '\t',
        'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n', 0,
        'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~', 0, '|',
        'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0, '*', 0, ' ',
    };

    if (code >= sizeof(k_unshifted)) {
        return 0;
    }
    return shift ? k_shifted[code] : k_unshifted[code];
}

void virtio_input_translate_key(
    uint32_t *mod_mask,
    uint16_t code,
    uint32_t value,
    struct virtio_input_key_action *out
)
{
    uint32_t mods;
    bool pressed = (value == 1U || value == 2U);

    if (out == NULL || mod_mask == NULL) {
        return;
    }
    vi_zero(out, sizeof(*out));

    if (code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT) {
        if (pressed) *mod_mask |= INPUT_MOD_SHIFT;
        else *mod_mask &= ~INPUT_MOD_SHIFT;
        return;
    }
    if (code == KEY_LEFTCTRL || code == KEY_RIGHTCTRL) {
        if (pressed) *mod_mask |= INPUT_MOD_CTRL;
        else *mod_mask &= ~INPUT_MOD_CTRL;
        return;
    }
    if (code == KEY_LEFTALT || code == KEY_RIGHTALT) {
        if (pressed) *mod_mask |= INPUT_MOD_ALT;
        else *mod_mask &= ~INPUT_MOD_ALT;
        return;
    }
    if (!pressed) {
        return;
    }

    mods = *mod_mask;
    if ((mods & INPUT_MOD_ALT) != 0U && code >= KEY_F1 && code <= KEY_F4) {
        out->vt_switch = (uint8_t)(code - KEY_F1 + 1U);
        return;
    }
    if (code == KEY_UP || code == KEY_DOWN || code == KEY_RIGHT || code == KEY_LEFT) {
        out->text[0] = '\x1b';
        out->text[1] = '[';
        out->text[2] = code == KEY_UP ? 'A' : (code == KEY_DOWN ? 'B' : (code == KEY_RIGHT ? 'C' : 'D'));
        out->text_len = 3U;
        return;
    }
    {
        char ch = keycode_to_ascii(code, (mods & INPUT_MOD_SHIFT) != 0U);

        if (ch == 0) {
            return;
        }
        if ((mods & INPUT_MOD_CTRL) != 0U) {
            if (ch >= 'a' && ch <= 'z') {
                ch = (char)(ch - 'a' + 1);
            } else if (ch >= 'A' && ch <= 'Z') {
                ch = (char)(ch - 'A' + 1);
            }
        }
        out->text[0] = ch;
        out->text_len = 1U;
    }
}
