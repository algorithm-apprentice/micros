#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kernel/platform/aia_core.h"

#define CHECK(expr)                                                           \
    do {                                                                      \
        if (!(expr)) {                                                        \
            fprintf(stderr, "aia_core_test FAIL %s:%d: %s\n",                 \
                    __FILE__, __LINE__, #expr);                               \
            return false;                                                     \
        }                                                                     \
    } while (false)

struct fake_aia_hw {
    uint32_t mmio[0x4000U / 4U];
    uint32_t pending_topei;
};

static uint32_t fake_claim_topei(void *ctx)
{
    struct fake_aia_hw *hw = (struct fake_aia_hw *)ctx;
    uint32_t val = hw->pending_topei;

    hw->pending_topei = 0U;
    return val;
}

static bool test_aia_lifecycle_and_wired_sources(void)
{
    static struct fake_aia_hw hw;
    struct aia_controller ctrl;
    struct aia_hart_descriptor harts[4] = {
        { .hart_id = 0U, .file_index = 0U, .imsic_pa = UINT64_C(0x28000000) },
        { .hart_id = 1U, .file_index = 1U, .imsic_pa = UINT64_C(0x28001000) },
        { .hart_id = 2U, .file_index = 2U, .imsic_pa = UINT64_C(0x28002000) },
        { .hart_id = 3U, .file_index = 3U, .imsic_pa = UINT64_C(0x28003000) },
    };
    struct aia_config cfg = {
        .aplic_base = hw.mmio,
        .aplic_size = sizeof(hw.mmio),
        .tty_source = 10U,
        .source_count = 96U,
        .imsic_num_ids = 255U,
        .hart_count = 4U,
        .harts = harts,
        .claim_topei = fake_claim_topei,
        .claim_topei_ctx = &hw,
    };
    struct plic_tty_enable_plan plan;
    uint32_t claimed = 0U;
    uint32_t target_hart = 0U;

    memset(&hw, 0, sizeof(hw));
    CHECK(aia_controller_initialize(&ctrl, &cfg) == PLIC_OK);
    CHECK(aia_controller_validate(&ctrl) == PLIC_OK);
    CHECK(ctrl.phase == PLIC_DISABLED);
    CHECK(!aia_controller_has_enabled_sources(&ctrl));
    CHECK(hw.mmio[APLIC_REG_DOMAINCFG / 4U] == APLIC_DOMAINCFG_MSI_ENABLED);

    /* TTY prepare + enable plan lifecycle. */
    CHECK(aia_controller_prepare_tty_enable(&ctrl, &plan) == PLIC_OK);
    aia_controller_commit_tty_prepare_prevalidated(&ctrl, &plan);
    CHECK(ctrl.phase == PLIC_PREPARED);
    CHECK(hw.mmio[(APLIC_REG_SOURCECFG_BASE + 9U * 4U) / 4U] == APLIC_SM_LEVEL1);
    CHECK(hw.mmio[(APLIC_REG_TARGET_BASE + 9U * 4U) / 4U] == 10U);
    aia_controller_commit_tty_enable_prevalidated(&ctrl, &plan);
    CHECK(ctrl.phase == PLIC_ENABLED);
    CHECK(aia_controller_has_enabled_sources(&ctrl));
    CHECK(hw.mmio[APLIC_REG_SETIENUM / 4U] == 10U);

    /* Claiming wired source 10 masks it in APLIC until complete(), then complete() unmasks + setipnum. */
    hw.pending_topei = 10U;
    hw.mmio[APLIC_REG_CLRIENUM / 4U] = 0U;
    CHECK(aia_controller_claim_on_hart(&ctrl, 0U, &claimed) == PLIC_OK && claimed == 10U);
    CHECK(hw.mmio[APLIC_REG_CLRIENUM / 4U] == 10U);
    CHECK(aia_controller_hart_claimed_count(&ctrl, 0U) == 1U);

    /* Duplicate in-flight MSI for an already-claimed wired source is absorbed as spurious (0). */
    hw.pending_topei = 10U;
    CHECK(aia_controller_claim_on_hart(&ctrl, 0U, &claimed) == PLIC_OK && claimed == 0U);

    hw.mmio[APLIC_REG_SETIENUM / 4U] = 0U;
    hw.mmio[APLIC_REG_SETIPNUM / 4U] = 0U;
    /* When rectified input line is low, complete() unmasks without spurious setipnum. */
    hw.mmio[APLIC_REG_IN_CLRIP_BASE / 4U] = 0U;
    CHECK(aia_controller_complete(&ctrl, 10U) == PLIC_OK);
    CHECK(hw.mmio[APLIC_REG_SETIENUM / 4U] == 10U);
    CHECK(hw.mmio[APLIC_REG_SETIPNUM / 4U] == 0U);
    /* When rectified input line is still high, complete() also re-triggers via setipnum. */
    hw.mmio[APLIC_REG_IN_CLRIP_BASE / 4U] = UINT32_C(1) << 10;
    CHECK(aia_controller_complete(&ctrl, 10U) == PLIC_OK);
    CHECK(hw.mmio[APLIC_REG_SETIPNUM / 4U] == 10U);
    hw.mmio[APLIC_REG_IN_CLRIP_BASE / 4U] = 0U;

    /* Configure wired device source 32 and migrate affinity to hart 2 (file_index = 2). */
    CHECK(aia_controller_configure_source(&ctrl, 32U, true) == PLIC_OK);
    CHECK(aia_controller_set_source_affinity(&ctrl, 32U, 2U) == PLIC_OK);
    CHECK(hw.mmio[(APLIC_REG_TARGET_BASE + 31U * 4U) / 4U] == ((2U << 18) | 32U));
    CHECK(aia_controller_source_target_hart(&ctrl, 32U, &target_hart) == PLIC_OK && target_hart == 2U);

    CHECK(aia_controller_mask_source(&ctrl, 32U) == PLIC_OK);
    CHECK(hw.mmio[APLIC_REG_CLRIENUM / 4U] == 32U);
    /* In-flight MSI for a masked wired source is absorbed as spurious without claiming it. */
    hw.pending_topei = 32U;
    CHECK(aia_controller_claim_on_hart(&ctrl, 2U, &claimed) == PLIC_OK && claimed == 0U);
    CHECK(aia_controller_unmask_source(&ctrl, 32U) == PLIC_OK);
    CHECK(hw.mmio[APLIC_REG_SETIENUM / 4U] == 32U);
    /* Claim source 32 then complete_masked while line is high: zero SETIPNUM/SETIENUM emitted. */
    hw.pending_topei = 32U;
    CHECK(aia_controller_claim_on_hart(&ctrl, 2U, &claimed) == PLIC_OK && claimed == 32U);
    hw.mmio[APLIC_REG_IN_CLRIP_BASE / 4U + 1U] = UINT32_C(1);
    hw.mmio[APLIC_REG_SETIENUM / 4U] = 0U;
    hw.mmio[APLIC_REG_SETIPNUM / 4U] = 0U;
    CHECK(aia_controller_complete_masked(&ctrl, 32U) == PLIC_OK);
    CHECK(hw.mmio[APLIC_REG_SETIENUM / 4U] == 0U && hw.mmio[APLIC_REG_SETIPNUM / 4U] == 0U);
    hw.mmio[APLIC_REG_IN_CLRIP_BASE / 4U + 1U] = 0U;
    CHECK(aia_controller_unconfigure_source(&ctrl, 32U) == PLIC_OK);
    CHECK(hw.mmio[(APLIC_REG_SOURCECFG_BASE + 31U * 4U) / 4U] == APLIC_SM_INACTIVE);
    /* In-flight MSI for an unconfigured wired source is absorbed as spurious (0). */
    hw.pending_topei = 32U;
    CHECK(aia_controller_claim_on_hart(&ctrl, 2U, &claimed) == PLIC_OK && claimed == 0U);

    CHECK(aia_controller_disable_tty(&ctrl) == PLIC_OK);
    CHECK(!aia_controller_has_enabled_sources(&ctrl));

    /* Wired source_count overlapping AIA_MSI_EIID_BASE is rejected cleanly. */
    cfg.source_count = AIA_MSI_EIID_BASE;
    CHECK(aia_controller_initialize(&ctrl, &cfg) == PLIC_ERROR_ARGUMENT);
    return true;
}

static bool test_aia_msi_allocation_claim_and_panic(void)
{
    static struct fake_aia_hw hw;
    struct aia_controller ctrl;
    struct aia_hart_descriptor harts[2] = {
        { .hart_id = 0U, .file_index = 0U, .imsic_pa = UINT64_C(0x28000000) },
        { .hart_id = 1U, .file_index = 1U, .imsic_pa = UINT64_C(0x28001000) },
    };
    struct aia_config cfg = {
        .aplic_base = hw.mmio,
        .aplic_size = sizeof(hw.mmio),
        .tty_source = 10U,
        .source_count = 96U,
        .imsic_num_ids = 255U,
        .hart_count = 2U,
        .harts = harts,
        .claim_topei = fake_claim_topei,
        .claim_topei_ctx = &hw,
    };
    uint32_t eiids[AIA_MSI_CAPACITY];
    uint64_t addr = 0U;
    uint32_t extra = 0U;
    uint32_t claimed = 0U;

    memset(&hw, 0, sizeof(hw));
    CHECK(aia_controller_initialize(&ctrl, &cfg) == PLIC_OK);

    /* Allocate all AIA_MSI_CAPACITY direct MSI-X identities on hart 1. */
    for (uint32_t i = 0U; i < AIA_MSI_CAPACITY; ++i) {
        CHECK(aia_controller_alloc_msi(&ctrl, 1U, &eiids[i], &addr) == PLIC_OK);
        CHECK(eiids[i] == AIA_MSI_EIID_BASE + i);
        CHECK(addr == UINT64_C(0x28001000));
    }
    CHECK(aia_controller_active_msi_count(&ctrl) == AIA_MSI_CAPACITY);
    CHECK(aia_controller_has_enabled_sources(&ctrl));
    /* Exhausted pool rejects cleanly. */
    CHECK(aia_controller_alloc_msi(&ctrl, 1U, &extra, &addr) == PLIC_ERROR_STATE);

    /* Claiming a direct MSI-X EIID on hart 1 never touches APLIC CLRIENUM. */
    hw.mmio[APLIC_REG_CLRIENUM / 4U] = 0U;
    hw.pending_topei = eiids[0];
    CHECK(aia_controller_claim_on_hart(&ctrl, 1U, &claimed) == PLIC_OK && claimed == eiids[0]);
    CHECK(hw.mmio[APLIC_REG_CLRIENUM / 4U] == 0U);
    CHECK(ctrl.msi_claimed_count == 1U);
    CHECK(aia_controller_hart_claimed_count(&ctrl, 1U) == 1U);
    CHECK(aia_controller_complete(&ctrl, eiids[0]) == PLIC_OK);

    /* Free and recycle slot 0 cleanly; double-free fails closed. */
    CHECK(aia_controller_free_msi(&ctrl, eiids[0]) == PLIC_OK);
    CHECK(aia_controller_free_msi(&ctrl, eiids[0]) == PLIC_ERROR_STATE);
    CHECK(aia_controller_active_msi_count(&ctrl) == AIA_MSI_CAPACITY - 1U);
    CHECK(aia_controller_alloc_msi(&ctrl, 0U, &extra, &addr) == PLIC_OK);
    CHECK(extra == AIA_MSI_EIID_BASE && addr == UINT64_C(0x28000000));

    /* Panic disable clears domaincfg and all active masks. */
    CHECK(aia_controller_panic_disable(&ctrl) == PLIC_OK);
    CHECK(hw.mmio[APLIC_REG_DOMAINCFG / 4U] == 0U);
    CHECK(!aia_controller_has_enabled_sources(&ctrl));
    CHECK(aia_controller_active_msi_count(&ctrl) == 0U);
    return true;
}

int main(void)
{
    if (!test_aia_lifecycle_and_wired_sources() || !test_aia_msi_allocation_claim_and_panic()) {
        return 1;
    }
    printf("aia_core_test: PASS\n");
    return 0;
}
