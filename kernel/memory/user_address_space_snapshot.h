#ifndef MICROS_KERNEL_USER_ADDRESS_SPACE_SNAPSHOT_H
#define MICROS_KERNEL_USER_ADDRESS_SPACE_SNAPSHOT_H

#include "micros/user_address_space.h"

/* Consume complete inventory preflight in the same SIE-clear epoch.
 * Visitors may access payload bytes, but must not mutate mapping/owner metadata. */
enum micros_user_address_space_error
micros_user_address_space_snapshot_visit_prevalidated(
    struct micros_process_handle process,
    uint64_t expected_root,
    size_t expected_mapping_count,
    micros_user_mapping_visitor visitor,
    void *context
);

#endif
