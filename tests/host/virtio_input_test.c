#include "lib/virtio/virtio_input.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "virtio_input_test FAIL at %s:%d: %s\n",           \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mock_vinput {
    uint32_t status;
    uint32_t dev_feat_sel;
    uint32_t q_sel;
    uint32_t q_num;
    uint32_t q_ready;
    uint32_t irq_status;
    uint32_t notify_count;
    uint8_t cfg_select;
    const char *name;
    struct virtio_input_dma *dma;
};

static uint64_t mock_v2p(void *ctx, const void *va_ptr)
{
    struct mock_vinput *m = (struct mock_vinput *)ctx;
    uintptr_t base = (uintptr_t)m->dma;
    uintptr_t va = (uintptr_t)va_ptr;

    if (va < base || va >= base + sizeof(*m->dma)) {
        return 0U;
    }
    return UINT64_C(0x8b000000) + (uint64_t)(va - base);
}

static void mock_fence(void *ctx) { (void)ctx; }

static uint8_t mock_rd8(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_vinput *m = (struct mock_vinput *)ctx;
    (void)base;
    if (m->cfg_select == VIRTIO_INPUT_CFG_ID_NAME && off >= VIRTIO_MMIO_REG_CONFIG + 8U) {
        size_t idx = (size_t)(off - (VIRTIO_MMIO_REG_CONFIG + 8U));
        size_t nlen = strlen(m->name);
        return idx < nlen ? (uint8_t)m->name[idx] : 0U;
    }
    return 0U;
}

static uint32_t mock_rd32(void *ctx, uintptr_t base, uint32_t off)
{
    struct mock_vinput *m = (struct mock_vinput *)ctx;
    (void)base;
    if (off == VIRTIO_MMIO_REG_MAGIC_VALUE) return VIRTIO_MMIO_MAGIC;
    if (off == VIRTIO_MMIO_REG_VERSION) return VIRTIO_MMIO_VERSION_MODERN;
    if (off == VIRTIO_MMIO_REG_DEVICE_ID) return VIRTIO_DEVICE_ID_INPUT;
    if (off == VIRTIO_MMIO_REG_STATUS) return m->status;
    if (off == VIRTIO_MMIO_REG_DEVICE_FEATURES) {
        return m->dev_feat_sel == 1U ? VIRTIO_F_VERSION_1_HI : 0U;
    }
    if (off == VIRTIO_MMIO_REG_QUEUE_NUM_MAX) return 64U;
    if (off == VIRTIO_MMIO_REG_INTERRUPT_STATUS) return m->irq_status;
    if (off == VIRTIO_MMIO_REG_CONFIG && m->cfg_select == VIRTIO_INPUT_CFG_ID_NAME) {
        return (uint32_t)VIRTIO_INPUT_CFG_ID_NAME | ((uint32_t)strlen(m->name) << 16);
    }
    return 0U;
}

static void mock_wr32(void *ctx, uintptr_t base, uint32_t off, uint32_t val)
{
    struct mock_vinput *m = (struct mock_vinput *)ctx;
    (void)base;
    if (off == VIRTIO_MMIO_REG_STATUS) m->status = val;
    else if (off == VIRTIO_MMIO_REG_DEVICE_FEATURES_SEL) m->dev_feat_sel = val;
    else if (off == VIRTIO_MMIO_REG_QUEUE_SEL) m->q_sel = val;
    else if (off == VIRTIO_MMIO_REG_QUEUE_NUM) m->q_num = val;
    else if (off == VIRTIO_MMIO_REG_QUEUE_READY) m->q_ready = val;
    else if (off == VIRTIO_MMIO_REG_QUEUE_NOTIFY) ++m->notify_count;
    else if (off == VIRTIO_MMIO_REG_INTERRUPT_ACK) m->irq_status &= ~val;
    else if (off == VIRTIO_MMIO_REG_CONFIG) m->cfg_select = (uint8_t)(val & 0xffU);
}

static bool test_virtio_input_queue_and_keymap(void)
{
    static struct virtio_input_dma dma;
    struct mock_vinput mock;
    struct virtio_input_device dev;
    struct virtio_mmio_ops ops = {
        .context = &mock,
        .read8 = mock_rd8,
        .read32 = mock_rd32,
        .write32 = mock_wr32,
        .fence = mock_fence,
        .virt_to_phys = mock_v2p,
    };
    struct virtio_input_event ev;
    struct virtio_input_key_action act;
    uint32_t mods = 0U;

    memset(&mock, 0, sizeof(mock));
    mock.dma = &dma;
    mock.name = "QEMU Virtio Keyboard";

    CHECK(virtio_input_init_mapped(&dev, &dma, &ops, 0x10007000U, 7U));
    CHECK(strcmp(dev.dev_name, "QEMU Virtio Keyboard") == 0);
    CHECK(dev.queue_size == 64U && dma.avail.idx == 64U && mock.q_ready == 1U);
    CHECK(!virtio_input_poll_event(&dev, &ops, &ev));

    /* Inject 70 events (exceeds queue size 64 -> tests ring wraparound and descriptor repost) */
    for (uint32_t i = 0U; i < 70U; ++i) {
        uint16_t slot = (uint16_t)(i % 64U);
        uint16_t desc_id = dma.avail.ring[slot];

        dma.events[desc_id].type = EV_KEY;
        dma.events[desc_id].code = KEY_A;
        dma.events[desc_id].value = (i & 1U) == 0U ? 1U : 0U;
        dma.used.ring[dma.used.idx % 64U].id = desc_id;
        dma.used.ring[dma.used.idx % 64U].len = sizeof(struct virtio_input_event);
        ++dma.used.idx;

        CHECK(virtio_input_poll_event(&dev, &ops, &ev));
        CHECK(ev.type == EV_KEY && ev.code == KEY_A && ev.value == ((i & 1U) == 0U ? 1U : 0U));
    }
    CHECK(!virtio_input_poll_event(&dev, &ops, &ev));
    CHECK(dma.avail.idx == 64U + 70U);

    /* IRQ ack */
    mock.irq_status = 1U;
    virtio_input_ack_irq(&dev, &ops);
    CHECK(mock.irq_status == 0U);

    /* Keycode translator: plain, Shift, Ctrl, Arrow, and Alt+F2 VT switch */
    virtio_input_translate_key(&mods, KEY_H, 1U, &act);
    CHECK(act.vt_switch == 0U && act.text_len == 1U && act.text[0] == 'h');
    virtio_input_translate_key(&mods, KEY_LEFTSHIFT, 1U, &act);
    virtio_input_translate_key(&mods, KEY_H, 1U, &act);
    CHECK(act.text_len == 1U && act.text[0] == 'H');
    virtio_input_translate_key(&mods, KEY_LEFTSHIFT, 0U, &act);

    virtio_input_translate_key(&mods, KEY_LEFTCTRL, 1U, &act);
    virtio_input_translate_key(&mods, KEY_C, 1U, &act);
    CHECK(act.text_len == 1U && act.text[0] == 0x03); /* Ctrl-C */
    virtio_input_translate_key(&mods, KEY_LEFTCTRL, 0U, &act);

    virtio_input_translate_key(&mods, KEY_UP, 1U, &act);
    CHECK(act.text_len == 3U && memcmp(act.text, "\x1b[A", 3U) == 0);

    virtio_input_translate_key(&mods, KEY_LEFTALT, 1U, &act);
    virtio_input_translate_key(&mods, KEY_F2, 1U, &act);
    CHECK(act.vt_switch == 2U && act.text_len == 0U);
    virtio_input_translate_key(&mods, KEY_LEFTALT, 0U, &act);

    /* Quiesce resets status to 0 */
    virtio_input_quiesce(&dev, &ops);
    CHECK(!dev.initialized && mock.status == 0U);
    return true;
}

int main(void)
{
    if (!test_virtio_input_queue_and_keymap()) {
        return 1;
    }
    printf("virtio_input_test: PASS\n");
    return 0;
}
