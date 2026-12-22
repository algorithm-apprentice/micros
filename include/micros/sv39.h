#ifndef SV39_H
#define SV39_H

#include <stdbool.h>
#include <stdint.h>

enum {
    SV39_PAGE_SIZE = 4096,
    SV39_TABLE_ENTRY_COUNT = 512,
    SV39_LEVEL_COUNT = 3,
    SV48_LEVEL_COUNT = 4,
};

enum sv39_permission {
    SV39_PERMISSION_READ = 1U << 0,
    SV39_PERMISSION_WRITE = 1U << 1,
    SV39_PERMISSION_EXECUTE = 1U << 2,
    SV39_PERMISSION_USER = 1U << 3,
};

enum sv39_error {
    SV39_OK = 0,
    SV39_ERROR_ARGUMENT,
    SV39_ERROR_NONCANONICAL,
    SV39_ERROR_LEVEL,
    SV39_ERROR_UNALIGNED,
    SV39_ERROR_PHYSICAL_RANGE,
    SV39_ERROR_PERMISSIONS,
    SV39_ERROR_MALFORMED_PTE,
};

enum sv39_pte_kind {
    SV39_PTE_ABSENT = 0,
    SV39_PTE_TABLE,
    SV39_PTE_LEAF,
};

struct sv39_decoded_pte {
    enum sv39_pte_kind kind;
    uint64_t physical_address;
    uint32_t permissions;
    bool accessed;
    bool dirty;
};

bool sv39_virtual_address_is_canonical(uint64_t virtual_address);

enum sv39_error sv39_vpn_index(
    uint64_t virtual_address,
    unsigned int level,
    uint16_t *index
);

bool sv48_virtual_address_is_canonical(uint64_t virtual_address);

enum sv39_error sv48_vpn_index(
    uint64_t virtual_address,
    unsigned int level,
    uint16_t *index
);

enum sv39_error sv39_make_table_pte(
    uint64_t physical_address,
    uint64_t *pte
);

enum sv39_error sv39_make_leaf_pte(
    uint64_t physical_address,
    uint32_t permissions,
    uint64_t *pte
);

enum sv39_error sv39_decode_pte(
    uint64_t pte,
    struct sv39_decoded_pte *decoded
);

#endif
