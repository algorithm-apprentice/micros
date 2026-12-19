#ifndef MICROS_KERNEL_PLIC_H
#define MICROS_KERNEL_PLIC_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/platform/plic_core.h"

bool micros_plic_initialize(void);
bool micros_plic_prepare_tty(void);
bool micros_plic_enable_tty(void);
bool micros_plic_prepare_tty_enable(
    struct micros_plic_tty_enable_plan *plan
);
void micros_plic_commit_tty_prepare_prevalidated(
    const struct micros_plic_tty_enable_plan *plan
);
void micros_plic_commit_tty_enable_prevalidated(
    struct micros_plic_tty_enable_plan *plan
);
bool micros_plic_disable_tty(void);
bool micros_plic_panic_disable(void);
bool micros_plic_configure_source(uint32_t source, bool enable);
bool micros_plic_unconfigure_source(uint32_t source);
bool micros_plic_mask_source(uint32_t source);
bool micros_plic_unmask_source(uint32_t source);
bool micros_plic_has_enabled_sources(void);
bool micros_plic_claim(uint32_t *source);
bool micros_plic_claim_on_hart(uint64_t hart_id, uint32_t *source);
bool micros_plic_complete(uint32_t source);
bool micros_plic_set_source_affinity_hart(
    uint32_t source,
    uint64_t hart_id,
    uint32_t *plic_context_out
);
bool micros_plic_get_source_affinity_hart(
    uint32_t source,
    uint64_t *hart_id_out,
    uint32_t *plic_context_out
);
uint64_t micros_plic_hart_claimed_count(uint64_t hart_id);
bool micros_plic_validate(enum micros_plic_phase expected_phase);
bool micros_plic_runtime_run_self_test(void);

#endif
