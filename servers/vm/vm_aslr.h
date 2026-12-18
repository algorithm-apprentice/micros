#ifndef MICROS_SERVERS_VM_ASLR_H
#define MICROS_SERVERS_VM_ASLR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum micros_vm_aslr_mode {
    MICROS_VM_ASLR_OFF = 0,
    MICROS_VM_ASLR_BASE = 1,
    MICROS_VM_ASLR_FULL = 2,
};

enum {
    /*
     * Randomize across Sv39 user root slots [2..254] (0x80000000..0x3fbfffffff):
     * - keeps VPN2=0..1 free for low hints and fixed static image/stack windows;
     * - leaves VPN2=255 (1 GiB - 2 MiB) headroom below MICROS_VM_DYNAMIC_LIMIT;
     * - 253 root slots * 512 L0 windows * 384 pages = 49,741,824 positions (~25.6 bits).
     */
    MICROS_VM_ASLR_ROOT_SLOT_MIN = 2,
    MICROS_VM_ASLR_ROOT_SLOT_MAX = 254,
    MICROS_VM_ASLR_L0_SLOT_MIN = 0,
    MICROS_VM_ASLR_L0_SLOT_MAX = 511,
    MICROS_VM_ASLR_PAGE_OFFSET_LIMIT = 384,
    MICROS_VM_ASLR_JITTER_PAGES_MIN = 1,
    MICROS_VM_ASLR_JITTER_PAGES_MAX = 15,
};

struct micros_vm_aslr_state {
    uint32_t key[8];
    uint64_t counter;
    uint8_t mode;
    uint8_t seeded;
    uint8_t reserved[6];
};

void micros_vm_aslr_init(
    struct micros_vm_aslr_state *state,
    uint8_t mode
);

bool micros_vm_aslr_set_mode(
    struct micros_vm_aslr_state *state,
    uint8_t mode
);

void micros_vm_aslr_seed(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t entropy_a,
    uint64_t entropy_b,
    uint64_t entropy_c
);

void micros_vm_aslr_mix(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t salt_a,
    uint64_t salt_b
);

uint64_t micros_vm_aslr_next_u64(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t salt
);

uint64_t micros_vm_aslr_pick_base(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t process_salt
);

uint32_t micros_vm_aslr_pick_jitter_pages(
    struct micros_vm_aslr_state *state,
    uint64_t ticks,
    uint64_t mapping_salt
);

#endif
