#ifndef KERNEL_AIA_CORE_H
#define KERNEL_AIA_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kernel/platform/plic_core.h"

enum {
    /* APLIC MMIO byte offsets (RISC-V AIA Spec v1.0 Section 4.5). */
    APLIC_REG_DOMAINCFG = 0x0000U,
    APLIC_REG_SOURCECFG_BASE = 0x0004U,
    APLIC_REG_SETIPNUM = 0x1cdcU,
    APLIC_REG_IN_CLRIP_BASE = 0x1d00U,
    APLIC_REG_CLRIPNUM = 0x1ddcU,
    APLIC_REG_SETIENUM = 0x1edcU,
    APLIC_REG_CLRIENUM = 0x1fdcU,
    APLIC_REG_GENMSI = 0x3000U,
    APLIC_REG_TARGET_BASE = 0x3004U,

    APLIC_DOMAINCFG_IE = 1U << 8,
    APLIC_DOMAINCFG_DM_MSI = 1U << 2,
    APLIC_DOMAINCFG_MSI_ENABLED = APLIC_DOMAINCFG_IE | APLIC_DOMAINCFG_DM_MSI,

    APLIC_SM_INACTIVE = 0U,
    APLIC_SM_DETACHED = 1U,
    APLIC_SM_EDGE1 = 4U,
    APLIC_SM_EDGE0 = 5U,
    APLIC_SM_LEVEL1 = 6U,
    APLIC_SM_LEVEL0 = 7U,

    /* Disjoint IMSIC identity range reserved for direct PCIe MSI-X vectors. */
    AIA_MSI_EIID_BASE = 128U,
    AIA_MSI_CAPACITY = 16U,
};

struct aia_hart_descriptor {
    uint64_t hart_id;
    uint32_t file_index;
    uint32_t reserved;
    uint64_t imsic_pa;
};

struct aia_config {
    volatile uint32_t *aplic_base;
    size_t aplic_size;
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t imsic_num_ids;
    uint32_t hart_count;
    const struct aia_hart_descriptor *harts;
    uint32_t (*claim_topei)(void *ctx);
    void *claim_topei_ctx;
};

struct aia_controller {
    uint64_t magic;
    enum plic_phase phase;
    volatile uint32_t *aplic_base;
    size_t aplic_size;
    uint32_t tty_source;
    uint32_t source_count;
    uint32_t enable_word_count;
    uint32_t imsic_num_ids;
    uint32_t hart_count;
    uint32_t enabled_mask[PLIC_ENABLE_WORDS];
    uint32_t claimed_mask[PLIC_ENABLE_WORDS];
    uint8_t source_target_hart[PLIC_MAX_SOURCES + 1U];
    uint32_t msi_allocated_mask;
    uint8_t msi_target_hart[AIA_MSI_CAPACITY];
    uint64_t hart_claimed_count[PLIC_MAX_CONTEXTS];
    uint64_t msi_claimed_count;
    struct aia_hart_descriptor harts[PLIC_MAX_CONTEXTS];
    uint32_t (*claim_topei)(void *ctx);
    void *claim_topei_ctx;
};

static inline bool aia_eiid_is_msi(uint32_t eiid)
{
    return eiid >= AIA_MSI_EIID_BASE
        && eiid < (AIA_MSI_EIID_BASE + AIA_MSI_CAPACITY);
}

enum plic_error aia_controller_initialize(
    struct aia_controller *controller,
    const struct aia_config *config
);

enum plic_error aia_controller_validate(
    const struct aia_controller *controller
);

enum plic_error aia_controller_prepare_tty(
    struct aia_controller *controller
);

enum plic_error aia_controller_prepare_tty_enable(
    const struct aia_controller *controller,
    struct plic_tty_enable_plan *plan
);

void aia_controller_commit_tty_prepare_prevalidated(
    struct aia_controller *controller,
    const struct plic_tty_enable_plan *plan
);

void aia_controller_commit_tty_enable_prevalidated(
    struct aia_controller *controller,
    struct plic_tty_enable_plan *plan
);

enum plic_error aia_controller_enable_tty(
    struct aia_controller *controller
);

enum plic_error aia_controller_disable_tty(
    struct aia_controller *controller
);

enum plic_error aia_controller_panic_disable(
    struct aia_controller *controller
);

enum plic_error aia_controller_configure_source(
    struct aia_controller *controller,
    uint32_t source,
    bool enable
);

enum plic_error aia_controller_unconfigure_source(
    struct aia_controller *controller,
    uint32_t source
);

enum plic_error aia_controller_mask_source(
    struct aia_controller *controller,
    uint32_t source
);

enum plic_error aia_controller_unmask_source(
    struct aia_controller *controller,
    uint32_t source
);

bool aia_controller_has_enabled_sources(
    const struct aia_controller *controller
);

bool aia_controller_find_hart_index(
    const struct aia_controller *controller,
    uint64_t hart_id,
    uint32_t *hart_index_out
);

enum plic_error aia_controller_claim_on_hart(
    struct aia_controller *controller,
    uint32_t hart_index,
    uint32_t *source_out
);

enum plic_error aia_controller_complete(
    struct aia_controller *controller,
    uint32_t source
);

enum plic_error aia_controller_complete_masked(
    struct aia_controller *controller,
    uint32_t source
);

enum plic_error aia_controller_set_source_affinity(
    struct aia_controller *controller,
    uint32_t source,
    uint32_t hart_index
);

enum plic_error aia_controller_source_target_hart(
    const struct aia_controller *controller,
    uint32_t source,
    uint32_t *hart_index_out
);

uint64_t aia_controller_hart_claimed_count(
    const struct aia_controller *controller,
    uint32_t hart_index
);

enum plic_error aia_controller_alloc_msi(
    struct aia_controller *controller,
    uint32_t hart_index,
    uint32_t *eiid_out,
    uint64_t *msi_address_out
);

enum plic_error aia_controller_free_msi(
    struct aia_controller *controller,
    uint32_t eiid
);

uint32_t aia_controller_active_msi_count(
    const struct aia_controller *controller
);

#endif
