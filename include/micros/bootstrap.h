#ifndef BOOTSTRAP_H
#define BOOTSTRAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/endpoint.h"
#include "micros/user_address_space.h"

enum {
    MICROS_BOOTSTRAP_MANIFEST_VERSION = 1,
    MICROS_BOOTSTRAP_SERVICE_CAPACITY = 12,
    BOOTSTRAP_SERVICE_ID_LIMIT = 63,
    MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE = 64,
    MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE = 192,
    MICROS_BOOTSTRAP_MANIFEST_SIZE =
        MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE
        + MICROS_BOOTSTRAP_SERVICE_CAPACITY
            * MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,
    BOOTSTRAP_NAME_SIZE = 32,
    MICROS_BOOTSTRAP_IMAGE_VERSION = 1,
};

#define MICROS_BOOTSTRAP_MANIFEST_MAGIC UINT32_C(0x3153424d)
#define KERNEL_OPERATION_BOOTSTRAP_CONTROL UINT64_C(0x1)
#define KERNEL_OPERATION_VM_HANDOFF UINT64_C(0x2)
#define KERNEL_OPERATION_PM_CONTROL UINT64_C(0x4)
#define KERNEL_OPERATION_TTY_CONTROL UINT64_C(0x8)
#define KERNEL_OPERATION_SCHED_CONTROL UINT64_C(0x10)
#define KERNEL_OPERATION_BLK_CONTROL UINT64_C(0x20)
#define KERNEL_OPERATION_VM_FILE UINT64_C(0x40)
#define KERNEL_OPERATION_IRQ_CONTROL UINT64_C(0x80)
#define KERNEL_OPERATION_IRQ_POLICY UINT64_C(0x100)
#define KERNEL_OPERATION_GRANT_MAGIC UINT64_C(0x200)
#define KERNEL_OPERATION_GRANT_WILDCARD UINT64_C(0x400)
#define KERNEL_OPERATION_NET_CONTROL UINT64_C(0x800)
#define KERNEL_OPERATION_PLATFORM_CONTROL UINT64_C(0x1000)
#define KERNEL_OPERATION_DEVICE_CONTROL UINT64_C(0x2000)
#define KERNEL_OPERATION_DEVICE_POLICY UINT64_C(0x4000)
#define IRQ_VIRTIO_MASK UINT32_C(0x000001fe)
#define MICROS_BOOTSTRAP_ROLE_CONTROLLER UINT32_C(0x00000001)
#define MICROS_BOOTSTRAP_ROLE_VM UINT32_C(0x00000002)
#define MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER UINT32_C(0x00000004)
#define MICROS_BOOTSTRAP_ROLE_PM UINT32_C(0x00000008)
#define MICROS_BOOTSTRAP_ROLE_DEFINED_MASK \
    ( \
        MICROS_BOOTSTRAP_ROLE_CONTROLLER \
        | MICROS_BOOTSTRAP_ROLE_VM \
        | MICROS_BOOTSTRAP_ROLE_CONSOLE_OWNER \
        | MICROS_BOOTSTRAP_ROLE_PM \
    )
#define KERNEL_EVENT_BOOTSTRAP_SEALED UINT64_C(0x1)
#define KERNEL_EVENT_CONSOLE_MAP_REQUEST UINT64_C(0x2)
#define KERNEL_EVENT_CONSOLE_MAPPED UINT64_C(0x4)
#define KERNEL_EVENT_TTY_IRQ UINT64_C(0x8)
#define KERNEL_EVENT_SCHED_NO_QUANTUM UINT64_C(0x10)
#define KERNEL_EVENT_SCHED_BALANCE UINT64_C(0x20)
#define KERNEL_EVENT_VM_PAGEFAULT UINT64_C(0x40)
#define KERNEL_EVENT_PM_FAULT_EXIT UINT64_C(0x80)
#define KERNEL_EVENT_PM_TIMER UINT64_C(0x100)
#define KERNEL_EVENT_IPC_ALARM UINT64_C(0x200)
#define KERNEL_EVENT_IRQ_SHIFT 16U
#define KERNEL_EVENT_IRQ_MASK (UINT64_C(0xffffffff) << KERNEL_EVENT_IRQ_SHIFT)
#define BOOTSTRAP_MANIFEST_VIEW UINT64_C(0x000000007fffe000)
#define BOOTSTRAP_UART_BASE UINT64_C(0x0000000010000000)
#define BOOTSTRAP_UART_LENGTH UINT64_C(0x0000000000001000)
#define BOOTSTRAP_UART_IRQ UINT32_C(10)
#define BOOTSTRAP_CONFIG_FLAG_REINCARNATED UINT64_C(0x1)

struct bootstrap_manifest_header {
    uint32_t magic;
    uint16_t version;
    uint16_t header_size;
    uint16_t entry_size;
    uint16_t entry_capacity;
    uint16_t entry_count;
    uint16_t reserved0;
    uint32_t total_user_page_limit;
    uint32_t flags;
    uint32_t manifest_size;
    uint32_t reserved1;
    uint64_t reserved2[4];
};

struct bootstrap_manifest_entry {
    uint32_t service_id;
    uint32_t image_id;
    uint16_t process_slot;
    uint16_t stack_page_count;
    uint8_t profile_id;
    uint8_t reserved0[3];
    char service_name[BOOTSTRAP_NAME_SIZE];
    char profile_name[BOOTSTRAP_NAME_SIZE];
    uint64_t prerequisites;
    uint64_t ready_timeout_counter_ticks;
    uint32_t user_page_limit;
    uint32_t role_flags;
    uint64_t device_base;
    uint64_t device_length;
    uint32_t irq_source;
    uint32_t reserved1;
    uint64_t reserved2[8];
};

struct micros_bootstrap_manifest {
    struct bootstrap_manifest_header header;
    struct bootstrap_manifest_entry
        entries[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
};

struct micros_bootstrap_expected_service {
    uint32_t service_id;
    uint32_t image_id;
    uint16_t process_slot;
    uint8_t profile_id;
    uint8_t reserved;
    char service_name[BOOTSTRAP_NAME_SIZE];
    char profile_name[BOOTSTRAP_NAME_SIZE];
    uint64_t prerequisites;
    uint32_t call_targets;
    uint32_t role_flags;
    uint32_t irq_source;
    uint64_t device_base;
    uint64_t device_length;
};

struct bootstrap_image_info {
    uint32_t version;
    uint32_t image_id;
    uint64_t entry;
    uint64_t config_address;
    uint32_t config_size;
    uint32_t page_count;
    uint64_t image_end;
    uint64_t vm_boot_info_address;
    uint32_t vm_boot_info_size;
    bool config_initially_zero;
    bool vm_boot_info_initially_zero;
};

struct bootstrap_manifest_plan {
    uint16_t entry_count;
    uint16_t reserved;
    uint32_t total_user_page_limit;
    uint32_t controller_service_id;
    uint32_t vm_service_id;
    uint32_t console_service_id;
    uint32_t pm_service_id;
    uint32_t ordered_service_ids[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
    uint16_t ordered_manifest_indices[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
};

enum bootstrap_error {
    BOOTSTRAP_OK = 0,
    BOOTSTRAP_ERROR_ARGUMENT,
    BOOTSTRAP_ERROR_SHAPE,
    BOOTSTRAP_ERROR_CAPACITY,
    BOOTSTRAP_ERROR_IDENTITY,
    BOOTSTRAP_ERROR_PROFILE,
    BOOTSTRAP_ERROR_IMAGE,
    BOOTSTRAP_ERROR_RANGE,
    BOOTSTRAP_ERROR_ROLE,
    BOOTSTRAP_ERROR_TOPOLOGY,
    BOOTSTRAP_ERROR_STATE,
    BOOTSTRAP_ERROR_INVARIANT,
};

enum bootstrap_diagnostic_reason {
    BOOTSTRAP_DIAGNOSTIC_MANIFEST_HEADER = 1,
    BOOTSTRAP_DIAGNOSTIC_MANIFEST_ENTRY,
    BOOTSTRAP_DIAGNOSTIC_MANIFEST_PROFILE,
    BOOTSTRAP_DIAGNOSTIC_MANIFEST_IMAGE,
    BOOTSTRAP_DIAGNOSTIC_MANIFEST_CYCLE,
    BOOTSTRAP_DIAGNOSTIC_PREPARE,
    BOOTSTRAP_DIAGNOSTIC_RELEASE_ORDER,
    BOOTSTRAP_DIAGNOSTIC_RELEASE_TRANSITION,
    BOOTSTRAP_DIAGNOSTIC_READY_MALFORMED,
    BOOTSTRAP_DIAGNOSTIC_READY_FOREIGN,
    BOOTSTRAP_DIAGNOSTIC_READY_EARLY,
    BOOTSTRAP_DIAGNOSTIC_READY_DUPLICATE,
    BOOTSTRAP_DIAGNOSTIC_READY_ROLE_GATE,
    BOOTSTRAP_DIAGNOSTIC_READY_TIMEOUT,
    BOOTSTRAP_DIAGNOSTIC_SERVICE_FAULT,
    BOOTSTRAP_DIAGNOSTIC_AUTHORITY,
    BOOTSTRAP_DIAGNOSTIC_COMPLETION,
    BOOTSTRAP_DIAGNOSTIC_CONSOLE_MAP_GATE,
    BOOTSTRAP_DIAGNOSTIC_CONSOLE_PROTOCOL,
};

struct bootstrap_diagnostic {
    enum bootstrap_diagnostic_reason reason;
    uint32_t service_id;
    endpoint_t endpoint;
    uint64_t detail;
};

enum micros_bootstrap_phase {
    BOOTSTRAP_PHASE_UNINITIALIZED = 0,
    BOOTSTRAP_PHASE_PREPARING,
    BOOTSTRAP_PHASE_RUNNING,
    BOOTSTRAP_PHASE_SEALED,
    BOOTSTRAP_PHASE_FAILED,
};

enum bootstrap_service_state {
    BOOTSTRAP_SERVICE_PREPARED = 1,
    BOOTSTRAP_SERVICE_STARTING,
    BOOTSTRAP_SERVICE_READY,
};

enum bootstrap_endpoint_state {
    BOOTSTRAP_ENDPOINT_RESERVED = 1,
    BOOTSTRAP_ENDPOINT_ACTIVE,
    BOOTSTRAP_ENDPOINT_SOURCE_ONLY,
};

enum bootstrap_ready_class {
    BOOTSTRAP_READY_ACCEPT = 0,
    BOOTSTRAP_READY_MALFORMED,
    BOOTSTRAP_READY_FOREIGN,
    BOOTSTRAP_READY_EARLY,
    BOOTSTRAP_READY_DUPLICATE,
};

struct bootstrap_runtime_entry {
    uint32_t service_id;
    uint64_t prerequisites;
    uint64_t ready_timeout_counter_ticks;
    uint64_t ready_deadline;
    enum bootstrap_service_state state;
    enum bootstrap_endpoint_state endpoint_state;
    bool profile_installed;
    bool scheduler_assigned;
};

struct micros_bootstrap_runtime {
    enum micros_bootstrap_phase phase;
    uint16_t entry_count;
    uint16_t next_order_index;
    uint32_t controller_service_id;
    uint32_t starting_service_id;
    struct bootstrap_runtime_entry
        entries[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
    uint32_t ordered_service_ids[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
    uint8_t service_slots[BOOTSTRAP_SERVICE_ID_LIMIT + 1];
};

enum bootstrap_error bootstrap_manifest_validate(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_expected_service *expected_services,
    size_t expected_service_count,
    const struct bootstrap_image_info *images,
    size_t image_count,
    const struct micros_privilege_profile *profiles,
    size_t profile_count,
    uint64_t available_user_pages,
    struct bootstrap_manifest_plan *plan
);

enum bootstrap_error bootstrap_manifest_validate_detailed(
    const struct micros_bootstrap_manifest *manifest,
    const struct micros_bootstrap_expected_service *expected_services,
    size_t expected_service_count,
    const struct bootstrap_image_info *images,
    size_t image_count,
    const struct micros_privilege_profile *profiles,
    size_t profile_count,
    uint64_t available_user_pages,
    struct bootstrap_manifest_plan *plan,
    struct bootstrap_diagnostic *diagnostic
);

enum bootstrap_error bootstrap_runtime_initialize(
    const struct micros_bootstrap_manifest *manifest,
    const struct bootstrap_manifest_plan *plan,
    struct micros_bootstrap_runtime *runtime
);

enum bootstrap_error bootstrap_runtime_release(
    struct micros_bootstrap_runtime *runtime,
    uint32_t service_id,
    uint64_t now
);

enum bootstrap_error
bootstrap_runtime_release_retaining_deadline(
    struct micros_bootstrap_runtime *runtime,
    uint32_t service_id,
    uint64_t now,
    uint64_t deadline
);

enum bootstrap_error bootstrap_runtime_accept_ready(
    struct micros_bootstrap_runtime *runtime,
    uint32_t service_id,
    uint64_t now
);

enum bootstrap_error bootstrap_runtime_complete(
    struct micros_bootstrap_runtime *runtime
);

enum bootstrap_ready_class bootstrap_classify_ready(
    const struct micros_bootstrap_runtime *runtime,
    uint32_t source_service_id,
    uint32_t payload_service_id,
    bool message_shape_valid
);

struct bootstrap_service_endpoint {
    uint32_t service_id;
    uint32_t endpoint;
};

struct micros_bootstrap_service_config {
    uint32_t version;
    uint32_t manifest_version;
    uint32_t service_id;
    uint32_t self_endpoint;
    uint32_t launcher_endpoint;
    uint32_t service_count;
    struct bootstrap_service_endpoint
        services[MICROS_BOOTSTRAP_SERVICE_CAPACITY];
    uint64_t manifest_view_address;
    uint64_t reserved[4];
};

_Static_assert(
    sizeof(struct bootstrap_manifest_header)
        == MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,
    "bootstrap manifest header ABI changed"
);
_Static_assert(
    offsetof(struct bootstrap_manifest_header, magic) == 0
        && offsetof(
            struct bootstrap_manifest_header,
            version
        ) == 4
        && offsetof(
            struct bootstrap_manifest_header,
            header_size
        ) == 6
        && offsetof(
            struct bootstrap_manifest_header,
            entry_size
        ) == 8
        && offsetof(
            struct bootstrap_manifest_header,
            entry_capacity
        ) == 10
        && offsetof(
            struct bootstrap_manifest_header,
            entry_count
        ) == 12
        && offsetof(
            struct bootstrap_manifest_header,
            reserved0
        ) == 14
        && offsetof(
            struct bootstrap_manifest_header,
            total_user_page_limit
        ) == 16
        && offsetof(
            struct bootstrap_manifest_header,
            flags
        ) == 20
        && offsetof(
            struct bootstrap_manifest_header,
            manifest_size
        ) == 24
        && offsetof(
            struct bootstrap_manifest_header,
            reserved1
        ) == 28
        && offsetof(
            struct bootstrap_manifest_header,
            reserved2
        ) == 32,
    "bootstrap manifest header offsets changed"
);
_Static_assert(
    sizeof(struct bootstrap_manifest_entry)
        == MICROS_BOOTSTRAP_MANIFEST_ENTRY_SIZE,
    "bootstrap manifest entry ABI changed"
);
_Static_assert(
    offsetof(struct bootstrap_manifest_entry, service_id) == 0
        && offsetof(
            struct bootstrap_manifest_entry,
            image_id
        ) == 4
        && offsetof(
            struct bootstrap_manifest_entry,
            process_slot
        ) == 8
        && offsetof(
            struct bootstrap_manifest_entry,
            stack_page_count
        ) == 10
        && offsetof(
            struct bootstrap_manifest_entry,
            profile_id
        ) == 12
        && offsetof(
            struct bootstrap_manifest_entry,
            reserved0
        ) == 13
        && offsetof(
            struct bootstrap_manifest_entry,
            service_name
        ) == 16
        && offsetof(
            struct bootstrap_manifest_entry,
            profile_name
        ) == 48
        && offsetof(
            struct bootstrap_manifest_entry,
            prerequisites
        ) == 80
        && offsetof(
            struct bootstrap_manifest_entry,
            ready_timeout_counter_ticks
        ) == 88
        && offsetof(
            struct bootstrap_manifest_entry,
            user_page_limit
        ) == 96
        && offsetof(
            struct bootstrap_manifest_entry,
            role_flags
        ) == 100
        && offsetof(
            struct bootstrap_manifest_entry,
            device_base
        ) == 104
        && offsetof(
            struct bootstrap_manifest_entry,
            device_length
        ) == 112
        && offsetof(
            struct bootstrap_manifest_entry,
            irq_source
        ) == 120
        && offsetof(
            struct bootstrap_manifest_entry,
            reserved1
        ) == 124
        && offsetof(
            struct bootstrap_manifest_entry,
            reserved2
        ) == 128,
    "bootstrap manifest entry offsets changed"
);
_Static_assert(
    sizeof(struct micros_bootstrap_manifest)
        == MICROS_BOOTSTRAP_MANIFEST_SIZE,
    "bootstrap manifest ABI changed"
);
_Static_assert(
    offsetof(struct micros_bootstrap_manifest, header) == 0
        && offsetof(struct micros_bootstrap_manifest, entries)
            == MICROS_BOOTSTRAP_MANIFEST_HEADER_SIZE,
    "bootstrap manifest offsets changed"
);
_Static_assert(
    sizeof(struct bootstrap_service_endpoint) == 8
        && offsetof(
            struct bootstrap_service_endpoint,
            service_id
        ) == 0
        && offsetof(
            struct bootstrap_service_endpoint,
            endpoint
        ) == 4,
    "bootstrap service endpoint ABI changed"
);
_Static_assert(
    sizeof(struct micros_bootstrap_service_config) == 160,
    "bootstrap service configuration ABI changed"
);
_Static_assert(
    offsetof(struct micros_bootstrap_service_config, version) == 0
        && offsetof(
            struct micros_bootstrap_service_config,
            manifest_version
        ) == 4
        && offsetof(
            struct micros_bootstrap_service_config,
            service_id
        ) == 8
        && offsetof(
            struct micros_bootstrap_service_config,
            self_endpoint
        ) == 12
        && offsetof(
            struct micros_bootstrap_service_config,
            launcher_endpoint
        ) == 16
        && offsetof(
            struct micros_bootstrap_service_config,
            service_count
        ) == 20
        && offsetof(
            struct micros_bootstrap_service_config,
            services
        ) == 24
        && offsetof(
            struct micros_bootstrap_service_config,
            manifest_view_address
        ) == 120
        && offsetof(
            struct micros_bootstrap_service_config,
            reserved
        ) == 128,
    "bootstrap service configuration offsets changed"
);

#endif
