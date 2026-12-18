#ifndef MICROS_VM_DYNAMIC_H
#define MICROS_VM_DYNAMIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/ipc.h"

enum {
    MICROS_VM_DYNAMIC_PROTOCOL_VERSION = 1,
    MICROS_VM_DYNAMIC_PAGE_SIZE = 4096,
    MICROS_VM_DYNAMIC_MIDDLE_INDEX_MIN = 1,
    MICROS_VM_DYNAMIC_MIDDLE_INDEX_MAX = 510,
    MICROS_VM_STATIC_ROOT_INDEX = 1,
    MICROS_VM_USER_ROOT_SLOT_COUNT = 256,
    MICROS_VM_PAGE_FAULT_INFO_VERSION = 1,
    MICROS_VM_PAGE_FAULT_INFO_SIZE = 40,
};

#define MICROS_VM_DYNAMIC_MIN             UINT64_C(0x0000000000200000)
#define MICROS_VM_DYNAMIC_BASE            UINT64_C(0x0000000040200000)
#define MICROS_VM_DYNAMIC_LIMIT           UINT64_C(0x0000003fffe00000)
#define MICROS_VM_STATIC_IMAGE_HOLE_START UINT64_C(0x0000000040000000)
#define MICROS_VM_STATIC_IMAGE_HOLE_END   UINT64_C(0x0000000040200000)
#define MICROS_VM_STATIC_STACK_HOLE_START UINT64_C(0x000000007fe00000)
#define MICROS_VM_STATIC_STACK_HOLE_END   UINT64_C(0x0000000080000000)

#define MICROS_VM_TABLE_KEY_L1_FLAG       UINT32_C(0x80000000)

static inline bool micros_vm_dynamic_address_is_valid(uint64_t va)
{
    return va >= MICROS_VM_DYNAMIC_MIN
        && va < MICROS_VM_DYNAMIC_LIMIT
        && !(va >= MICROS_VM_STATIC_IMAGE_HOLE_START && va < MICROS_VM_STATIC_IMAGE_HOLE_END)
        && !(va >= MICROS_VM_STATIC_STACK_HOLE_START && va < MICROS_VM_STATIC_STACK_HOLE_END);
}

static inline bool micros_vm_dynamic_range_is_valid(uint64_t start, uint64_t length)
{
    uint64_t end;

    if (
        length == 0U
        || start < MICROS_VM_DYNAMIC_MIN
        || start >= MICROS_VM_DYNAMIC_LIMIT
        || length > MICROS_VM_DYNAMIC_LIMIT - start
    ) {
        return false;
    }
    end = start + length;
    if (start < MICROS_VM_STATIC_IMAGE_HOLE_END && end > MICROS_VM_STATIC_IMAGE_HOLE_START) {
        return false;
    }
    if (start < MICROS_VM_STATIC_STACK_HOLE_END && end > MICROS_VM_STATIC_STACK_HOLE_START) {
        return false;
    }
    return true;
}

static inline bool micros_vm_table_key_is_l1(uint32_t table_key)
{
    return (table_key & MICROS_VM_TABLE_KEY_L1_FLAG) != 0U;
}

static inline uint32_t micros_vm_table_key_for_l1(uint16_t root_index)
{
    return MICROS_VM_TABLE_KEY_L1_FLAG | (uint32_t)root_index;
}

static inline uint32_t micros_vm_table_key_for_l0(uint16_t root_index, uint16_t middle_index)
{
    return ((uint32_t)root_index << 9) | (uint32_t)middle_index;
}

static inline uint32_t micros_vm_table_key_for_va_l0(uint64_t virtual_address)
{
    return (uint32_t)((virtual_address >> 21) & UINT64_C(0x1ffff));
}

static inline uint16_t micros_vm_table_key_l1_root(uint32_t table_key)
{
    return (uint16_t)(table_key & ~MICROS_VM_TABLE_KEY_L1_FLAG);
}

static inline uint16_t micros_vm_table_key_l0_root(uint32_t table_key)
{
    return (uint16_t)((table_key >> 9) & UINT32_C(0xff));
}

static inline uint16_t micros_vm_table_key_l0_middle(uint32_t table_key)
{
    return (uint16_t)(table_key & UINT32_C(0x1ff));
}

static inline bool micros_vm_table_key_is_valid(uint32_t table_key)
{
    if (micros_vm_table_key_is_l1(table_key)) {
        uint32_t root_index = table_key & ~MICROS_VM_TABLE_KEY_L1_FLAG;

        return root_index < (uint32_t)MICROS_VM_USER_ROOT_SLOT_COUNT
            && root_index != (uint32_t)MICROS_VM_STATIC_ROOT_INDEX;
    }
    if (table_key >= ((uint32_t)MICROS_VM_USER_ROOT_SLOT_COUNT << 9)) {
        return false;
    }
    return micros_vm_dynamic_address_is_valid((uint64_t)table_key << 21);
}

#define MICROS_VM_PROT_NONE UINT32_C(0x00000000)
#define MICROS_VM_PROT_READ UINT32_C(0x00000001)
#define MICROS_VM_PROT_WRITE UINT32_C(0x00000002)
#define MICROS_VM_PROT_EXEC UINT32_C(0x00000004)
#define MICROS_VM_PROT_DEFINED_MASK \
    (MICROS_VM_PROT_READ | MICROS_VM_PROT_WRITE | MICROS_VM_PROT_EXEC)

#define MICROS_VM_MAP_PRIVATE UINT32_C(0x00000001)
#define MICROS_VM_MAP_ANONYMOUS UINT32_C(0x00000002)
#define MICROS_VM_MAP_FIXED UINT32_C(0x00000004)
#define MICROS_VM_MAP_POPULATE UINT32_C(0x00000008)
#define MICROS_VM_MAP_SHARED UINT32_C(0x00000010)
#define MICROS_VM_MAP_FIXED_REPLACE UINT32_C(0x00000020)
#define MICROS_VM_MAP_DEFINED_MASK \
    ( \
        MICROS_VM_MAP_PRIVATE \
        | MICROS_VM_MAP_ANONYMOUS \
        | MICROS_VM_MAP_FIXED \
        | MICROS_VM_MAP_POPULATE \
        | MICROS_VM_MAP_SHARED \
        | MICROS_VM_MAP_FIXED_REPLACE \
    )

#define MICROS_VM_POPULATE_OVERWRITE UINT32_C(0x00000001)

#define MICROS_VM_MCL_CURRENT UINT32_C(0x00000001)
#define MICROS_VM_MCL_FUTURE UINT32_C(0x00000002)
#define MICROS_VM_MCL_DEFINED_MASK (MICROS_VM_MCL_CURRENT | MICROS_VM_MCL_FUTURE)

#define MICROS_VM_DYNAMIC_MAP_ZERO_NEW UINT32_C(0)
#define MICROS_VM_DYNAMIC_MAP_RESTORE_HIDDEN UINT32_C(1)
#define MICROS_VM_DYNAMIC_MAP_SHARED_NEW UINT32_C(2)
#define MICROS_VM_DYNAMIC_MAP_SHARED_ATTACH UINT32_C(3)
#define MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE UINT32_C(4)
#define MICROS_VM_DYNAMIC_MAP_LOAD_SHARED UINT32_C(5)
#define MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED UINT32_C(6)

#define MICROS_VM_DYNAMIC_UNMAP_MAPPED UINT32_C(0)
#define MICROS_VM_DYNAMIC_UNMAP_HIDDEN UINT32_C(1)

#define MICROS_VM_DYNAMIC_EVICT_MAPPED UINT32_C(0)
#define MICROS_VM_DYNAMIC_EVICT_HIDDEN UINT32_C(1)

#define MICROS_VM_DYNAMIC_PROTECT_NORMAL UINT32_C(0)
#define MICROS_VM_DYNAMIC_PROTECT_RECLAIM UINT32_C(1)

#define MICROS_VM_DYNAMIC_FORK_SHARE_MAPPED UINT32_C(0)
#define MICROS_VM_DYNAMIC_FORK_SHARE_HIDDEN UINT32_C(1)

#define MICROS_VM_DYNAMIC_COW_FROM_MAPPED UINT32_C(0)
#define MICROS_VM_DYNAMIC_COW_FROM_HIDDEN UINT32_C(1)

#define MICROS_VM_MESSAGE_MMAP UINT32_C(0x00050010)
#define MICROS_VM_MESSAGE_MUNMAP UINT32_C(0x00050011)
#define MICROS_VM_MESSAGE_MPROTECT UINT32_C(0x00050012)
#define MICROS_VM_MESSAGE_USER_RESULT UINT32_C(0x00050013)
#define MICROS_VM_MESSAGE_POPULATE_PAGE UINT32_C(0x00050014)
#define MICROS_VM_MESSAGE_MSYNC_CHECK UINT32_C(0x00050015)
#define MICROS_VM_MESSAGE_AUTHORIZE_SHARED UINT32_C(0x00050016)
#define MICROS_VM_MESSAGE_MLOCK UINT32_C(0x00050017)
#define MICROS_VM_MESSAGE_MUNLOCK UINT32_C(0x00050018)
#define MICROS_VM_MESSAGE_MLOCKALL UINT32_C(0x00050019)
#define MICROS_VM_MESSAGE_MUNLOCKALL UINT32_C(0x0005001a)
#define MICROS_VM_MESSAGE_QUERY_STATS UINT32_C(0x0005001b)
#define MICROS_VM_MESSAGE_QUERY_MAPS UINT32_C(0x0005001c)
#define MICROS_VM_MESSAGE_ASLR_CTL UINT32_C(0x0005001d)
#define MICROS_VM_MESSAGE_SWAP_CTL UINT32_C(0x0005001e)

#define MICROS_VM_ASLR_CTL_GET UINT32_C(0)
#define MICROS_VM_ASLR_CTL_SET UINT32_C(1)

#define MICROS_VM_SWAP_CTL_ON UINT32_C(1)
#define MICROS_VM_SWAP_CTL_OFF UINT32_C(2)
#define MICROS_VM_SWAP_CTL_GET_LIMIT UINT32_C(3)
#define MICROS_VM_SWAP_CTL_SET_LIMIT UINT32_C(4)
#define MICROS_VM_SWAP_CTL_LOAD_CHUNK UINT32_C(5)
#define MICROS_VM_SWAP_CTL_ACTIVATE UINT32_C(6)
#define MICROS_VM_SWAP_CTL_ABORT UINT32_C(7)

#define MICROS_VM_SWAP_LEGACY_MAX_SLOTS 512U
#define MICROS_VM_SWAP_CHUNK_MAX_SLOTS 1024U
#define MICROS_VM_SWAP_MAX_SLOTS 16384U
#define MICROS_VM_SWAP_HEADER_VERSION UINT32_C(1)
#define MICROS_VM_SWAP_MAGIC "MICROSSWP1"
#define MICROS_VM_SWAP_MAGIC_OFFSET 4086U
#define MICROS_VM_SWAP_MAGIC_LEN 10U

struct micros_vm_swap_on_req {
    uint32_t version;
    uint32_t page_count;
    uint32_t disk_blocks[MICROS_VM_SWAP_LEGACY_MAX_SLOTS];
};

_Static_assert(
    sizeof(struct micros_vm_swap_on_req) == 8U + MICROS_VM_SWAP_LEGACY_MAX_SLOTS * 4U,
    "VM swap_on_req ABI changed"
);

struct micros_vm_swap_chunk_desc {
    const uint32_t *disk_blocks;
    uint32_t slot_count;
    uint32_t start_slot;
    uint32_t total_slots;
};

#define MICROS_VM_MAPS_VERSION UINT32_C(1)
#define MICROS_VM_MAPS_MAX_ENTRIES 64U

#define MICROS_VM_MAP_ENTRY_KIND_IMAGE UINT32_C(1)
#define MICROS_VM_MAP_ENTRY_KIND_STACK UINT32_C(2)
#define MICROS_VM_MAP_ENTRY_KIND_ANON UINT32_C(3)
#define MICROS_VM_MAP_ENTRY_KIND_FILE UINT32_C(4)
#define MICROS_VM_MAP_ENTRY_KIND_GUARD UINT32_C(5)

enum micros_vm_dynamic_kernel_command {
    MICROS_VM_DYNAMIC_FAULT_DEQUEUE = 1,
    MICROS_VM_DYNAMIC_FAULT_RESUME = 2,
    MICROS_VM_DYNAMIC_FAULT_KILL = 3,
    MICROS_VM_DYNAMIC_INSTALL_TABLE = 4,
    MICROS_VM_DYNAMIC_REMOVE_TABLE = 5,
    MICROS_VM_DYNAMIC_MAP_PAGE = 6,
    MICROS_VM_DYNAMIC_PROTECT_PAGE = 7,
    MICROS_VM_DYNAMIC_UNMAP_PAGE = 8,
    MICROS_VM_DYNAMIC_EXIT_UNMAP_PAGE = 9,
    MICROS_VM_DYNAMIC_EXIT_REMOVE_TABLE = 10,
    MICROS_VM_DYNAMIC_FORK_INSTALL_TABLE = 11,
    MICROS_VM_DYNAMIC_FORK_SHARE_PAGE = 12,
    MICROS_VM_DYNAMIC_COW_SPLIT = 13,
    MICROS_VM_DYNAMIC_RELEASE_SHARED_FRAME = 14,
    MICROS_VM_DYNAMIC_READ_ENTROPY = 15,
    MICROS_VM_DYNAMIC_EVICT_PAGE = 16,
};

enum micros_vm_user_result {
    MICROS_VM_USER_RESULT_OK = 0,
    MICROS_VM_USER_RESULT_BAD_TYPE = -1,
    MICROS_VM_USER_RESULT_BAD_VERSION = -2,
    MICROS_VM_USER_RESULT_MALFORMED = -3,
    MICROS_VM_USER_RESULT_CALLER = -4,
    MICROS_VM_USER_RESULT_STATE = -5,
    MICROS_VM_USER_RESULT_RANGE = -6,
    MICROS_VM_USER_RESULT_ACCESS = -7,
    MICROS_VM_USER_RESULT_NO_SPACE = -8,
    MICROS_VM_USER_RESULT_EXISTS = -9,
    MICROS_VM_USER_RESULT_NOT_MAPPED = -10,
    MICROS_VM_USER_RESULT_SANDBOX = -11,
};

struct micros_vm_page_fault_info {
    uint32_t version;
    uint32_t size;
    micros_endpoint_t endpoint;
    uint32_t cause;
    uint64_t fault_token;
    uint64_t fault_address;
    uint64_t fault_pc;
};

_Static_assert(
    sizeof(struct micros_vm_page_fault_info) == MICROS_VM_PAGE_FAULT_INFO_SIZE,
    "VM page-fault info ABI changed"
);
_Static_assert(
    offsetof(struct micros_vm_page_fault_info, version) == 0
        && offsetof(struct micros_vm_page_fault_info, size) == 4
        && offsetof(struct micros_vm_page_fault_info, endpoint) == 8
        && offsetof(struct micros_vm_page_fault_info, cause) == 12
        && offsetof(struct micros_vm_page_fault_info, fault_token) == 16
        && offsetof(struct micros_vm_page_fault_info, fault_address) == 24
        && offsetof(struct micros_vm_page_fault_info, fault_pc) == 32,
    "VM page-fault info field offsets changed"
);

struct micros_vm_map_entry {
    uint64_t start;
    uint64_t end;
    uint64_t offset;
    uint32_t prot;
    uint32_t flags;
    uint32_t kind;
    uint32_t reserved;
};

struct micros_vm_maps_snapshot {
    uint32_t version;
    uint32_t size;
    uint32_t entry_count;
    uint32_t total_count;
    uint32_t aslr_mode;
    uint32_t reserved;
    struct micros_vm_map_entry entries[MICROS_VM_MAPS_MAX_ENTRIES];
};

#define MICROS_VM_MAPS_SNAPSHOT_SIZE ((uint32_t)sizeof(struct micros_vm_maps_snapshot))

_Static_assert(
    sizeof(struct micros_vm_map_entry) == 40U,
    "VM map entry ABI changed"
);
_Static_assert(
    sizeof(struct micros_vm_maps_snapshot) == 24U + MICROS_VM_MAPS_MAX_ENTRIES * 40U,
    "VM maps snapshot ABI changed"
);

struct micros_vm_user_request {
    uint32_t type;
    uint32_t prot;
    uint32_t flags;
    uint32_t reserved;
    uint64_t address;
    uint64_t length;
    uint64_t backing_key;
    uint64_t object_page_offset;
};

struct micros_vm_user_reply {
    uint32_t command;
    enum micros_vm_user_result result;
    uint64_t address;
};

bool micros_vm_prot_is_valid(uint32_t prot);

void micros_vm_user_encode_mmap(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_mmap_backing(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t object_page_offset,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_munmap(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_mprotect(
    uint64_t address,
    uint64_t length,
    uint32_t prot,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_populate_page(
    uint64_t virtual_address,
    uint32_t grant,
    uint32_t flags,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_populate_page_for(
    micros_endpoint_t target_endpoint,
    uint64_t virtual_address,
    uint32_t grant,
    uint32_t flags,
    uint64_t backing_key,
    uint64_t file_page_index,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_msync_check(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_authorize_shared(
    micros_endpoint_t caller_endpoint,
    uint64_t backing_key,
    uint32_t max_prot,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_mlock(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_munlock(
    uint64_t address,
    uint64_t length,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_mlockall(
    uint32_t flags,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_munlockall(
    struct micros_ipc_message *message
);

void micros_vm_user_encode_query_maps(
    micros_endpoint_t target_endpoint,
    uint32_t grant,
    uint32_t snapshot_size,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_aslr_ctl(
    uint32_t op,
    uint32_t mode,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_swap_ctl(
    uint32_t op,
    uint32_t grant_or_val,
    uint32_t length,
    struct micros_ipc_message *message
);

void micros_vm_user_encode_swap_ctl_chunk(
    uint32_t grant,
    uint32_t byte_length,
    uint32_t start_slot,
    uint32_t total_slots,
    struct micros_ipc_message *message
);

enum micros_vm_user_result micros_vm_user_decode_request(
    const struct micros_ipc_message *message,
    struct micros_vm_user_request *request
);

void micros_vm_user_encode_reply(
    uint32_t command,
    enum micros_vm_user_result result,
    uint64_t address,
    struct micros_ipc_message *message
);

bool micros_vm_user_decode_reply(
    const struct micros_ipc_message *message,
    struct micros_vm_user_reply *reply
);

#endif
