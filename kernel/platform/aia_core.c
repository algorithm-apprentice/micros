#include "kernel/platform/aia_core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AIA_CONTROLLER_MAGIC UINT64_C(0x4149414354524c31)
#define AIA_TTY_ENABLE_PLAN_MAGIC UINT64_C(0x4149415454595031)

static void aia_zero_bytes(void *dst, size_t len)
{
    uint8_t *b = (uint8_t *)dst;

    for (size_t i = 0U; i < len; ++i) {
        b[i] = 0U;
    }
}

static volatile uint32_t *aia_reg(const struct aia_controller *ctrl, uint32_t offset)
{
    return (volatile uint32_t *)((uintptr_t)ctrl->aplic_base + (uintptr_t)offset);
}

static void aia_write32(const struct aia_controller *ctrl, uint32_t offset, uint32_t value)
{
    *aia_reg(ctrl, offset) = value;
}

static bool aia_source_input_high(const struct aia_controller *ctrl, uint32_t source)
{
    uint32_t in_word = *aia_reg(ctrl, APLIC_REG_IN_CLRIP_BASE + (source / 32U) * 4U);

    return (in_word & (UINT32_C(1) << (source % 32U))) != 0U;
}

static uint32_t aia_make_target(uint32_t file_index, uint32_t eiid)
{
    return ((file_index & 0x3fffU) << 18) | (eiid & 0x7ffU);
}

static bool aia_mask_test(const uint32_t masks[PLIC_ENABLE_WORDS], uint32_t source)
{
    return (masks[source / 32U] & (UINT32_C(1) << (source % 32U))) != 0U;
}

static void aia_mask_set(uint32_t masks[PLIC_ENABLE_WORDS], uint32_t source)
{
    masks[source / 32U] |= UINT32_C(1) << (source % 32U);
}

static void aia_mask_clear(uint32_t masks[PLIC_ENABLE_WORDS], uint32_t source)
{
    masks[source / 32U] &= ~(UINT32_C(1) << (source % 32U));
}

static bool aia_source_valid(const struct aia_controller *ctrl, uint32_t source)
{
    return ctrl != NULL && source >= 1U && source <= ctrl->source_count;
}

enum plic_error aia_controller_initialize(
    struct aia_controller *controller,
    const struct aia_config *config
)
{
    if (
        controller == NULL
        || config == NULL
        || config->aplic_base == NULL
        || config->aplic_size < 0x4000U
        || config->source_count == 0U
        || config->source_count >= AIA_MSI_EIID_BASE
        || config->tty_source == 0U
        || config->tty_source > config->source_count
        || config->imsic_num_ids < config->source_count
        || config->imsic_num_ids > 2047U
        || config->hart_count == 0U
        || config->hart_count > PLIC_MAX_CONTEXTS
        || config->harts == NULL
        || config->claim_topei == NULL
    ) {
        return PLIC_ERROR_ARGUMENT;
    }
    if ((size_t)APLIC_REG_TARGET_BASE + (size_t)config->source_count * 4U > config->aplic_size) {
        return PLIC_ERROR_ARGUMENT;
    }

    for (uint32_t i = 0U; i < config->hart_count; ++i) {
        if (config->harts[i].imsic_pa == 0U || (config->harts[i].imsic_pa & 0xfffU) != 0U) {
            return PLIC_ERROR_ARGUMENT;
        }
        for (uint32_t j = 0U; j < i; ++j) {
            if (
                config->harts[j].hart_id == config->harts[i].hart_id
                || config->harts[j].file_index == config->harts[i].file_index
            ) {
                return PLIC_ERROR_ARGUMENT;
            }
        }
    }

    aia_zero_bytes(controller, sizeof(*controller));
    controller->magic = AIA_CONTROLLER_MAGIC;
    controller->phase = PLIC_DISABLED;
    controller->aplic_base = config->aplic_base;
    controller->aplic_size = config->aplic_size;
    controller->tty_source = config->tty_source;
    controller->source_count = config->source_count;
    controller->enable_word_count = (config->source_count / 32U) + 1U;
    controller->imsic_num_ids = config->imsic_num_ids;
    controller->hart_count = config->hart_count;
    controller->claim_topei = config->claim_topei;
    controller->claim_topei_ctx = config->claim_topei_ctx;
    for (uint32_t i = 0U; i < config->hart_count; ++i) {
        controller->harts[i] = config->harts[i];
    }

    /* Reset all wired sources cleanly before enabling MSI delivery mode (AIA Spec 4.5.9). */
    aia_write32(controller, APLIC_REG_DOMAINCFG, 0U);
    for (uint32_t s = 1U; s <= controller->source_count; ++s) {
        aia_write32(controller, APLIC_REG_SOURCECFG_BASE + (s - 1U) * 4U, APLIC_SM_INACTIVE);
        aia_write32(controller, APLIC_REG_CLRIENUM, s);
        aia_write32(controller, APLIC_REG_CLRIPNUM, s);
        controller->source_target_hart[s] = 0U;
    }
    aia_write32(controller, APLIC_REG_DOMAINCFG, APLIC_DOMAINCFG_MSI_ENABLED);
    return PLIC_OK;
}

enum plic_error aia_controller_validate(const struct aia_controller *controller)
{
    if (
        controller == NULL
        || controller->magic != AIA_CONTROLLER_MAGIC
        || controller->aplic_base == NULL
        || controller->hart_count == 0U
        || controller->hart_count > PLIC_MAX_CONTEXTS
        || controller->source_count == 0U
        || controller->source_count > PLIC_MAX_SOURCES
        || controller->claim_topei == NULL
    ) {
        return PLIC_ERROR_INVARIANT;
    }
    if (
        controller->phase != PLIC_DISABLED
        && controller->phase != PLIC_PREPARED
        && controller->phase != PLIC_ENABLED
    ) {
        return PLIC_ERROR_INVARIANT;
    }
    return PLIC_OK;
}

enum plic_error aia_controller_prepare_tty(struct aia_controller *controller)
{
    enum plic_error err = aia_controller_validate(controller);
    uint32_t tty;

    if (err != PLIC_OK) {
        return err;
    }
    tty = controller->tty_source;
    controller->source_target_hart[tty] = 0U;
    aia_mask_clear(controller->enabled_mask, tty);
    aia_mask_clear(controller->claimed_mask, tty);
    aia_write32(controller, APLIC_REG_CLRIENUM, tty);
    aia_write32(controller, APLIC_REG_SOURCECFG_BASE + (tty - 1U) * 4U, APLIC_SM_LEVEL1);
    aia_write32(
        controller,
        APLIC_REG_TARGET_BASE + (tty - 1U) * 4U,
        aia_make_target(controller->harts[0].file_index, tty)
    );
    controller->phase = PLIC_PREPARED;
    return PLIC_OK;
}

enum plic_error aia_controller_prepare_tty_enable(
    const struct aia_controller *controller,
    struct plic_tty_enable_plan *plan
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK || plan == NULL) {
        return err != PLIC_OK ? err : PLIC_ERROR_ARGUMENT;
    }
    if (controller->phase != PLIC_DISABLED && controller->phase != PLIC_PREPARED) {
        return PLIC_ERROR_STATE;
    }
    plan->validation_magic = AIA_TTY_ENABLE_PLAN_MAGIC;
    return PLIC_OK;
}

void aia_controller_commit_tty_prepare_prevalidated(
    struct aia_controller *controller,
    const struct plic_tty_enable_plan *plan
)
{
    if (
        controller == NULL
        || plan == NULL
        || plan->validation_magic != AIA_TTY_ENABLE_PLAN_MAGIC
    ) {
        return;
    }
    (void)aia_controller_prepare_tty(controller);
}

void aia_controller_commit_tty_enable_prevalidated(
    struct aia_controller *controller,
    struct plic_tty_enable_plan *plan
)
{
    if (
        controller == NULL
        || plan == NULL
        || plan->validation_magic != AIA_TTY_ENABLE_PLAN_MAGIC
    ) {
        return;
    }
    (void)aia_controller_enable_tty(controller);
    plan->validation_magic = 0U;
}

enum plic_error aia_controller_enable_tty(struct aia_controller *controller)
{
    enum plic_error err = aia_controller_validate(controller);
    uint32_t tty;

    if (err != PLIC_OK) {
        return err;
    }
    if (controller->phase != PLIC_PREPARED && controller->phase != PLIC_ENABLED) {
        return PLIC_ERROR_STATE;
    }
    tty = controller->tty_source;
    aia_mask_set(controller->enabled_mask, tty);
    aia_mask_clear(controller->claimed_mask, tty);
    if (aia_source_input_high(controller, tty)) {
        aia_write32(controller, APLIC_REG_SETIPNUM, tty);
    }
    aia_write32(controller, APLIC_REG_SETIENUM, tty);
    controller->phase = PLIC_ENABLED;
    return PLIC_OK;
}

enum plic_error aia_controller_disable_tty(struct aia_controller *controller)
{
    enum plic_error err = aia_controller_validate(controller);
    uint32_t tty;

    if (err != PLIC_OK) {
        return err;
    }
    tty = controller->tty_source;
    aia_mask_clear(controller->enabled_mask, tty);
    aia_mask_clear(controller->claimed_mask, tty);
    aia_write32(controller, APLIC_REG_CLRIENUM, tty);
    aia_write32(controller, APLIC_REG_CLRIPNUM, tty);
    controller->phase = PLIC_DISABLED;
    return PLIC_OK;
}

enum plic_error aia_controller_panic_disable(struct aia_controller *controller)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    aia_write32(controller, APLIC_REG_DOMAINCFG, 0U);
    for (uint32_t s = 1U; s <= controller->source_count; ++s) {
        aia_write32(controller, APLIC_REG_CLRIENUM, s);
        aia_write32(controller, APLIC_REG_CLRIPNUM, s);
    }
    for (uint32_t w = 0U; w < PLIC_ENABLE_WORDS; ++w) {
        controller->enabled_mask[w] = 0U;
        controller->claimed_mask[w] = 0U;
    }
    controller->msi_allocated_mask = 0U;
    controller->phase = PLIC_DISABLED;
    return PLIC_OK;
}

enum plic_error aia_controller_configure_source(
    struct aia_controller *controller,
    uint32_t source,
    bool enable
)
{
    enum plic_error err = aia_controller_validate(controller);
    uint32_t hart_idx;

    if (err != PLIC_OK) {
        return err;
    }
    if (!aia_source_valid(controller, source) || source == controller->tty_source) {
        return PLIC_ERROR_ARGUMENT;
    }
    hart_idx = controller->source_target_hart[source];
    if (hart_idx >= controller->hart_count) {
        hart_idx = 0U;
        controller->source_target_hart[source] = 0U;
    }
    aia_mask_clear(controller->claimed_mask, source);
    aia_write32(controller, APLIC_REG_CLRIENUM, source);
    aia_write32(controller, APLIC_REG_SOURCECFG_BASE + (source - 1U) * 4U, APLIC_SM_LEVEL1);
    aia_write32(
        controller,
        APLIC_REG_TARGET_BASE + (source - 1U) * 4U,
        aia_make_target(controller->harts[hart_idx].file_index, source)
    );
    if (enable) {
        aia_mask_set(controller->enabled_mask, source);
        if (aia_source_input_high(controller, source)) {
            aia_write32(controller, APLIC_REG_SETIPNUM, source);
        }
        aia_write32(controller, APLIC_REG_SETIENUM, source);
    } else {
        aia_mask_clear(controller->enabled_mask, source);
    }
    return PLIC_OK;
}

enum plic_error aia_controller_unconfigure_source(
    struct aia_controller *controller,
    uint32_t source
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    if (!aia_source_valid(controller, source) || source == controller->tty_source) {
        return PLIC_ERROR_ARGUMENT;
    }
    aia_mask_clear(controller->enabled_mask, source);
    aia_mask_clear(controller->claimed_mask, source);
    controller->source_target_hart[source] = 0U;
    aia_write32(controller, APLIC_REG_CLRIENUM, source);
    aia_write32(controller, APLIC_REG_CLRIPNUM, source);
    aia_write32(controller, APLIC_REG_SOURCECFG_BASE + (source - 1U) * 4U, APLIC_SM_INACTIVE);
    return PLIC_OK;
}

enum plic_error aia_controller_mask_source(
    struct aia_controller *controller,
    uint32_t source
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    if (!aia_source_valid(controller, source) || source == controller->tty_source) {
        return PLIC_ERROR_ARGUMENT;
    }
    aia_mask_clear(controller->enabled_mask, source);
    aia_write32(controller, APLIC_REG_CLRIENUM, source);
    return PLIC_OK;
}

enum plic_error aia_controller_unmask_source(
    struct aia_controller *controller,
    uint32_t source
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    if (!aia_source_valid(controller, source) || source == controller->tty_source) {
        return PLIC_ERROR_ARGUMENT;
    }
    aia_mask_set(controller->enabled_mask, source);
    if (!aia_mask_test(controller->claimed_mask, source)) {
        if (aia_source_input_high(controller, source)) {
            aia_write32(controller, APLIC_REG_SETIPNUM, source);
        }
        aia_write32(controller, APLIC_REG_SETIENUM, source);
    }
    return PLIC_OK;
}

bool aia_controller_has_enabled_sources(const struct aia_controller *controller)
{
    if (controller == NULL || controller->magic != AIA_CONTROLLER_MAGIC) {
        return false;
    }
    if (controller->msi_allocated_mask != 0U) {
        return true;
    }
    for (uint32_t w = 0U; w < controller->enable_word_count && w < PLIC_ENABLE_WORDS; ++w) {
        if (controller->enabled_mask[w] != 0U) {
            return true;
        }
    }
    return false;
}

bool aia_controller_find_hart_index(
    const struct aia_controller *controller,
    uint64_t hart_id,
    uint32_t *hart_index_out
)
{
    if (controller == NULL || controller->magic != AIA_CONTROLLER_MAGIC || hart_index_out == NULL) {
        return false;
    }
    for (uint32_t i = 0U; i < controller->hart_count; ++i) {
        if (controller->harts[i].hart_id == hart_id) {
            *hart_index_out = i;
            return true;
        }
    }
    return false;
}

enum plic_error aia_controller_claim_on_hart(
    struct aia_controller *controller,
    uint32_t hart_index,
    uint32_t *source_out
)
{
    enum plic_error err = aia_controller_validate(controller);
    uint32_t eiid;

    if (err != PLIC_OK || source_out == NULL || hart_index >= controller->hart_count) {
        return err != PLIC_OK ? err : PLIC_ERROR_ARGUMENT;
    }
    eiid = controller->claim_topei(controller->claim_topei_ctx);
    *source_out = eiid;
    if (eiid == 0U) {
        return PLIC_OK;
    }
    ++controller->hart_claimed_count[hart_index];
    if (aia_eiid_is_msi(eiid)) {
        ++controller->msi_claimed_count;
    } else if (eiid <= controller->source_count) {
        /* Mask wired APLIC source until complete() to match PLIC hardware claim-mask semantics. */
        aia_write32(controller, APLIC_REG_CLRIENUM, eiid);
        if (
            !aia_mask_test(controller->enabled_mask, eiid)
            || aia_mask_test(controller->claimed_mask, eiid)
        ) {
            /* Absorb an in-flight MSI for a masked/unconfigured or already-claimed wired source. */
            *source_out = 0U;
            return PLIC_OK;
        }
        aia_mask_set(controller->claimed_mask, eiid);
    }
    return PLIC_OK;
}

enum plic_error aia_controller_complete(
    struct aia_controller *controller,
    uint32_t source
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    if (aia_eiid_is_msi(source)) {
        /* Pure edge MSI-X was already atomically cleared by stopei on claim. */
        return PLIC_OK;
    }
    if (!aia_source_valid(controller, source)) {
        return PLIC_ERROR_ARGUMENT;
    }
    aia_mask_clear(controller->claimed_mask, source);
    if (aia_mask_test(controller->enabled_mask, source)) {
        /* Set pending while still masked (idempotent if already pending), then unmask once
         * so APLIC emits at most a single MSI even if the level line is still asserted. */
        if (aia_source_input_high(controller, source)) {
            aia_write32(controller, APLIC_REG_SETIPNUM, source);
        }
        aia_write32(controller, APLIC_REG_SETIENUM, source);
    }
    return PLIC_OK;
}

enum plic_error aia_controller_complete_masked(
    struct aia_controller *controller,
    uint32_t source
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    if (aia_eiid_is_msi(source)) {
        return PLIC_OK;
    }
    if (!aia_source_valid(controller, source) || source == controller->tty_source) {
        return PLIC_ERROR_ARGUMENT;
    }
    /* Clear claim and keep source strictly masked without writing SETIPNUM/SETIENUM. */
    aia_mask_clear(controller->enabled_mask, source);
    aia_mask_clear(controller->claimed_mask, source);
    aia_write32(controller, APLIC_REG_CLRIENUM, source);
    return PLIC_OK;
}

enum plic_error aia_controller_set_source_affinity(
    struct aia_controller *controller,
    uint32_t source,
    uint32_t hart_index
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK) {
        return err;
    }
    if (!aia_source_valid(controller, source) || hart_index >= controller->hart_count) {
        return PLIC_ERROR_ARGUMENT;
    }
    controller->source_target_hart[source] = (uint8_t)hart_index;
    aia_write32(
        controller,
        APLIC_REG_TARGET_BASE + (source - 1U) * 4U,
        aia_make_target(controller->harts[hart_index].file_index, source)
    );
    return PLIC_OK;
}

enum plic_error aia_controller_source_target_hart(
    const struct aia_controller *controller,
    uint32_t source,
    uint32_t *hart_index_out
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (err != PLIC_OK || hart_index_out == NULL || !aia_source_valid(controller, source)) {
        return err != PLIC_OK ? err : PLIC_ERROR_ARGUMENT;
    }
    *hart_index_out = controller->source_target_hart[source];
    return PLIC_OK;
}

uint64_t aia_controller_hart_claimed_count(
    const struct aia_controller *controller,
    uint32_t hart_index
)
{
    if (
        controller == NULL
        || controller->magic != AIA_CONTROLLER_MAGIC
        || hart_index >= controller->hart_count
    ) {
        return 0U;
    }
    return controller->hart_claimed_count[hart_index];
}

enum plic_error aia_controller_alloc_msi(
    struct aia_controller *controller,
    uint32_t hart_index,
    uint32_t *eiid_out,
    uint64_t *msi_address_out
)
{
    enum plic_error err = aia_controller_validate(controller);

    if (
        err != PLIC_OK
        || hart_index >= controller->hart_count
        || eiid_out == NULL
        || msi_address_out == NULL
    ) {
        return err != PLIC_OK ? err : PLIC_ERROR_ARGUMENT;
    }
    for (uint32_t slot = 0U; slot < AIA_MSI_CAPACITY; ++slot) {
        uint32_t bit = UINT32_C(1) << slot;
        uint32_t eiid = AIA_MSI_EIID_BASE + slot;

        if ((controller->msi_allocated_mask & bit) != 0U) {
            continue;
        }
        if (eiid > controller->imsic_num_ids) {
            return PLIC_ERROR_STATE;
        }
        controller->msi_allocated_mask |= bit;
        controller->msi_target_hart[slot] = (uint8_t)hart_index;
        *eiid_out = eiid;
        *msi_address_out = controller->harts[hart_index].imsic_pa;
        return PLIC_OK;
    }
    return PLIC_ERROR_STATE;
}

enum plic_error aia_controller_free_msi(
    struct aia_controller *controller,
    uint32_t eiid
)
{
    enum plic_error err = aia_controller_validate(controller);
    uint32_t slot;
    uint32_t bit;

    if (err != PLIC_OK || !aia_eiid_is_msi(eiid)) {
        return err != PLIC_OK ? err : PLIC_ERROR_ARGUMENT;
    }
    slot = eiid - AIA_MSI_EIID_BASE;
    bit = UINT32_C(1) << slot;
    if ((controller->msi_allocated_mask & bit) == 0U) {
        return PLIC_ERROR_STATE;
    }
    controller->msi_allocated_mask &= ~bit;
    controller->msi_target_hart[slot] = 0U;
    return PLIC_OK;
}

uint32_t aia_controller_active_msi_count(const struct aia_controller *controller)
{
    uint32_t mask;
    uint32_t count = 0U;

    if (controller == NULL || controller->magic != AIA_CONTROLLER_MAGIC) {
        return 0U;
    }
    mask = controller->msi_allocated_mask;
    while (mask != 0U) {
        count += mask & 1U;
        mask >>= 1;
    }
    return count;
}
