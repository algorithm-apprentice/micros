#ifndef KERNEL_PLIC_H
#define KERNEL_PLIC_H

#include <stdbool.h>
#include <stdint.h>

#include "kernel/platform/plic_core.h"

bool plic_initialize(void);
void plic_init_secondary_hart(void);
bool plic_prepare_tty(void);
bool plic_enable_tty(void);
bool plic_prepare_tty_enable(
    struct plic_tty_enable_plan *plan
);
void plic_commit_tty_prepare_prevalidated(
    const struct plic_tty_enable_plan *plan
);
void plic_commit_tty_enable_prevalidated(
    struct plic_tty_enable_plan *plan
);
bool plic_disable_tty(void);
bool plic_panic_disable(void);
bool plic_configure_source(uint32_t source, bool enable);
bool plic_unconfigure_source(uint32_t source);
bool plic_mask_source(uint32_t source);
bool plic_unmask_source(uint32_t source);
bool plic_has_enabled_sources(void);
bool plic_claim(uint32_t *source);
bool plic_claim_on_hart(uint64_t hart_id, uint32_t *source);
bool plic_complete(uint32_t source);
bool plic_complete_masked(uint32_t source);
bool plic_set_source_affinity_hart(
    uint32_t source,
    uint64_t hart_id,
    uint32_t *plic_context_out
);
bool plic_get_source_affinity_hart(
    uint32_t source,
    uint64_t *hart_id_out,
    uint32_t *plic_context_out
);
uint64_t plic_hart_claimed_count(uint64_t hart_id);
bool plic_alloc_msi(
    uint64_t hart_id,
    uint32_t *eiid_out,
    uint64_t *msi_address_out
);
bool plic_free_msi(uint32_t eiid);
bool plic_validate(enum plic_phase expected_phase);
bool plic_runtime_run_self_test(void);

#endif
