#include "servers/vm/vm_aslr.h"

#include "micros/vm_dynamic.h"

static inline uint32_t aslr_rotl32(uint32_t v, unsigned n)
{
    return (v << n) | (v >> (32U - n));
}

static inline void aslr_qr(uint32_t x[16], size_t a, size_t b, size_t c, size_t d)
{
    x[a] += x[b]; x[d] = aslr_rotl32(x[d] ^ x[a], 16U);
    x[c] += x[d]; x[b] = aslr_rotl32(x[b] ^ x[c], 12U);
    x[a] += x[b]; x[d] = aslr_rotl32(x[d] ^ x[a], 8U);
    x[c] += x[d]; x[b] = aslr_rotl32(x[b] ^ x[c], 7U);
}

static void aslr_wipe(void *p, size_t n)
{
    volatile uint8_t *vp = (volatile uint8_t *)p;

    for (size_t i = 0; i < n; ++i) {
        vp[i] = 0U;
    }
}

static __attribute__((noinline)) void aslr_chacha20_block(
    const uint32_t key[8],
    uint32_t ctr,
    const uint32_t nonce[3],
    uint8_t out[64]
)
{
    uint32_t init[16];
    uint32_t x[16];

    init[0] = UINT32_C(0x61707865);
    init[1] = UINT32_C(0x3320646e);
    init[2] = UINT32_C(0x79622d32);
    init[3] = UINT32_C(0x6b206574);
    for (size_t i = 0; i < 8; ++i) {
        init[4 + i] = key[i];
    }
    init[12] = ctr;
    init[13] = nonce[0];
    init[14] = nonce[1];
    init[15] = nonce[2];
    for (size_t i = 0; i < 16; ++i) {
        x[i] = init[i];
    }
    for (unsigned r = 0; r < 10U; ++r) {
        aslr_qr(x, 0, 4, 8, 12);
        aslr_qr(x, 1, 5, 9, 13);
        aslr_qr(x, 2, 6, 10, 14);
        aslr_qr(x, 3, 7, 11, 15);
        aslr_qr(x, 0, 5, 10, 15);
        aslr_qr(x, 1, 6, 11, 12);
        aslr_qr(x, 2, 7, 8, 13);
        aslr_qr(x, 3, 4, 9, 14);
    }
    for (size_t i = 0; i < 16; ++i) {
        uint32_t w = x[i] + init[i];

        out[i * 4 + 0] = (uint8_t)(w & 0xffU);
        out[i * 4 + 1] = (uint8_t)((w >> 8) & 0xffU);
        out[i * 4 + 2] = (uint8_t)((w >> 16) & 0xffU);
        out[i * 4 + 3] = (uint8_t)((w >> 24) & 0xffU);
    }
    aslr_wipe(x, sizeof(x));
    aslr_wipe(init, sizeof(init));
}

static void aslr_load_key_le(uint32_t key[8], const uint8_t bytes[32])
{
    for (size_t i = 0; i < 8; ++i) {
        key[i] = (uint32_t)bytes[i * 4 + 0]
            | ((uint32_t)bytes[i * 4 + 1] << 8)
            | ((uint32_t)bytes[i * 4 + 2] << 16)
            | ((uint32_t)bytes[i * 4 + 3] << 24);
    }
}

static uint64_t aslr_read_u64_le(const uint8_t bytes[8])
{
    uint64_t v = 0;

    for (size_t i = 0; i < 8; ++i) {
        v |= (uint64_t)bytes[i] << (i * 8U);
    }
    return v;
}

void micros_vm_aslr_init(
    struct micros_vm_aslr_state *state,
    uint8_t mode
)
{
    if (state == NULL) {
        return;
    }
    aslr_wipe(state, sizeof(*state));
    state->mode = mode <= MICROS_VM_ASLR_FULL ? mode : MICROS_VM_ASLR_OFF;
}

bool micros_vm_aslr_set_mode(
    struct micros_vm_aslr_state *state,
    uint8_t mode
)
{
    if (state == NULL || mode > MICROS_VM_ASLR_FULL) {
        return false;
    }
    state->mode = mode;
    return true;
}

void micros_vm_aslr_seed(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t entropy_a,
    uint64_t entropy_b,
    uint64_t entropy_c
)
{
    uint32_t nonce[3];
    uint8_t block[64];

    if (state == NULL) {
        return;
    }
    state->key[0] ^= UINT32_C(0x9e3779b9) ^ (uint32_t)(ticks & UINT32_C(0xffffffff));
    state->key[1] ^= UINT32_C(0x7f4a7c15) ^ (uint32_t)(ticks >> 32);
    state->key[2] ^= UINT32_C(0xbf58476d) ^ (uint32_t)(entropy_a & UINT32_C(0xffffffff));
    state->key[3] ^= UINT32_C(0x1ce4e5b9) ^ (uint32_t)(entropy_a >> 32);
    state->key[4] ^= UINT32_C(0x94d049bb) ^ (uint32_t)(entropy_b & UINT32_C(0xffffffff));
    state->key[5] ^= UINT32_C(0x133111eb) ^ (uint32_t)(entropy_b >> 32);
    state->key[6] ^= UINT32_C(0x6a09e667) ^ (uint32_t)(entropy_c & UINT32_C(0xffffffff));
    state->key[7] ^= UINT32_C(0xbb67ae85) ^ (uint32_t)(entropy_c >> 32);
    ++state->counter;
    nonce[0] = (uint32_t)(state->counter & UINT32_C(0xffffffff));
    nonce[1] = (uint32_t)(state->counter >> 32);
    nonce[2] = (uint32_t)(ticks ^ (ticks >> 32));
    aslr_chacha20_block(state->key, 0U, nonce, block);
    aslr_load_key_le(state->key, block);
    aslr_wipe(block, sizeof(block));
    state->seeded = 1U;
}

void micros_vm_aslr_mix(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t salt_a,
    uint64_t salt_b
)
{
    if (state == NULL) {
        return;
    }
    micros_vm_aslr_seed(state, ticks, salt_a, salt_b, state->counter);
}

uint64_t micros_vm_aslr_next_u64(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t salt
)
{
    uint32_t gen_key[8];
    uint32_t nonce[3];
    uint8_t block[64];
    uint64_t value;

    if (state == NULL) {
        return 0U;
    }
    if (!state->seeded) {
        micros_vm_aslr_seed(state, ticks, salt, UINT64_C(0x243f6a8885a308d3), UINT64_C(0x13198a2e03707344));
    }
    ++state->counter;
    {
        uint64_t mix = ticks ^ salt;

        nonce[0] = (uint32_t)(state->counter & UINT32_C(0xffffffff));
        nonce[1] = (uint32_t)(state->counter >> 32);
        nonce[2] = (uint32_t)(mix ^ (mix >> 32));
    }

    /* Fast-key-erasure: bytes 0..31 rekey state->key; bytes 32..39 produce output. */
    for (size_t i = 0; i < 8; ++i) {
        gen_key[i] = state->key[i];
    }
    aslr_chacha20_block(gen_key, 0U, nonce, block);
    aslr_load_key_le(state->key, block);
    value = aslr_read_u64_le(&block[32]);
    aslr_wipe(gen_key, sizeof(gen_key));
    aslr_wipe(block, sizeof(block));
    return value;
}

uint64_t micros_vm_aslr_pick_base(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t process_salt
)
{
    const uint64_t root_span = (uint64_t)(
        MICROS_VM_ASLR_ROOT_SLOT_MAX - MICROS_VM_ASLR_ROOT_SLOT_MIN + 1
    );
    const uint64_t l0_span = (uint64_t)(
        MICROS_VM_ASLR_L0_SLOT_MAX - MICROS_VM_ASLR_L0_SLOT_MIN + 1
    );
    const uint64_t page_span = (uint64_t)MICROS_VM_ASLR_PAGE_OFFSET_LIMIT;
    uint64_t rnd;
    uint64_t root_slot;
    uint64_t l0_slot;
    uint64_t page_off;
    uint64_t base;

    if (state == NULL || state->mode == MICROS_VM_ASLR_OFF) {
        return MICROS_VM_DYNAMIC_BASE;
    }
    rnd = micros_vm_aslr_next_u64(state, ticks, process_salt);
    root_slot = (uint64_t)MICROS_VM_ASLR_ROOT_SLOT_MIN + ((rnd >> 32) % root_span);
    l0_slot = (uint64_t)MICROS_VM_ASLR_L0_SLOT_MIN + (((rnd >> 16) & UINT64_C(0xffff)) % l0_span);
    page_off = (rnd & UINT64_C(0xffff)) % page_span;
    base = (root_slot << 30) | (l0_slot << 21) | (page_off << 12);
    if (!micros_vm_dynamic_address_is_valid(base)) {
        return MICROS_VM_DYNAMIC_BASE;
    }
    return base;
}

uint32_t micros_vm_aslr_pick_jitter_pages(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t mapping_salt
)
{
    const uint64_t span = (uint64_t)(
        MICROS_VM_ASLR_JITTER_PAGES_MAX - MICROS_VM_ASLR_JITTER_PAGES_MIN + 1
    );
    uint64_t rnd;

    if (state == NULL || state->mode < MICROS_VM_ASLR_FULL) {
        return 0U;
    }
    rnd = micros_vm_aslr_next_u64(state, ticks, mapping_salt);
    return (uint32_t)((uint64_t)MICROS_VM_ASLR_JITTER_PAGES_MIN + (rnd % span));
}
