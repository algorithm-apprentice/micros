#include "kernel/platform/plic_core.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

bool micros_plic_test_run(void);

#define EXPECT_TRUE(expression) \
    do { \
        if (!(expression)) { \
            fprintf( \
                stderr, \
                "%s:%d: expected %s\n", \
                __FILE__, \
                __LINE__, \
                #expression \
            ); \
            return false; \
        } \
    } while (false)

struct plic_fixture {
    uint32_t priority;
    uint32_t enable;
    uint32_t threshold;
    uint32_t claim_complete;
    struct micros_plic_controller controller;
};

static struct micros_plic_registers fixture_registers(
    struct plic_fixture *fixture
)
{
    return (struct micros_plic_registers){
        .priority = &fixture->priority,
        .enable = &fixture->enable,
        .threshold = &fixture->threshold,
        .claim_complete = &fixture->claim_complete,
    };
}

static bool initialize_fixture(struct plic_fixture *fixture)
{
    struct micros_plic_registers registers;

    memset(fixture, 0xa5, sizeof(*fixture));
    registers = fixture_registers(fixture);
    memset(&fixture->controller, 0, sizeof(fixture->controller));
    return (
        micros_plic_controller_initialize(
            &fixture->controller,
            &registers
        ) == MICROS_PLIC_OK
        && fixture->priority == 0
        && fixture->enable == 0
        && fixture->threshold == 0
        && fixture->claim_complete == UINT32_C(0xa5a5a5a5)
        && fixture->controller.phase == MICROS_PLIC_DISABLED
        && micros_plic_controller_validate(&fixture->controller)
            == MICROS_PLIC_OK
    );
}

static bool test_route_transitions(void)
{
    struct plic_fixture fixture;
    uint32_t source = UINT32_MAX;

    EXPECT_TRUE(initialize_fixture(&fixture));
    EXPECT_TRUE(
        micros_plic_controller_prepare_tty(&fixture.controller)
            == MICROS_PLIC_OK
        && fixture.priority == 1
        && fixture.enable == 0
        && fixture.threshold == 0
        && fixture.controller.phase == MICROS_PLIC_PREPARED
        && micros_plic_controller_enable_tty(&fixture.controller)
            == MICROS_PLIC_OK
        && fixture.priority == 1
        && fixture.enable
            == (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)
        && fixture.threshold == 0
        && fixture.controller.phase == MICROS_PLIC_ENABLED
    );

    fixture.claim_complete = 0;
    EXPECT_TRUE(
        micros_plic_controller_claim(&fixture.controller, &source)
            == MICROS_PLIC_OK
        && source == 0
        && fixture.claim_complete == 0
    );
    fixture.claim_complete = MICROS_TTY_UART_IRQ_SOURCE;
    source = UINT32_MAX;
    EXPECT_TRUE(
        micros_plic_controller_claim(&fixture.controller, &source)
            == MICROS_PLIC_OK
        && source == MICROS_TTY_UART_IRQ_SOURCE
        && fixture.claim_complete == MICROS_TTY_UART_IRQ_SOURCE
        && micros_plic_controller_complete(
            &fixture.controller,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == MICROS_PLIC_OK
        && fixture.claim_complete == MICROS_TTY_UART_IRQ_SOURCE
    );
    EXPECT_TRUE(
        micros_plic_controller_disable_tty(&fixture.controller)
            == MICROS_PLIC_OK
        && fixture.priority == 0
        && fixture.enable == 0
        && fixture.threshold == 0
        && fixture.controller.phase == MICROS_PLIC_DISABLED
        && micros_plic_controller_disable_tty(&fixture.controller)
            == MICROS_PLIC_OK
    );
    return true;
}

static bool test_prevalidated_enable_order(void)
{
    struct plic_fixture fixture;
    struct plic_fixture snapshot;
    struct micros_plic_tty_enable_plan plan;
    struct micros_plic_tty_enable_plan plan_sentinel;

    EXPECT_TRUE(initialize_fixture(&fixture));
    snapshot = fixture;
    memset(&plan_sentinel, 0xa5, sizeof(plan_sentinel));
    plan = plan_sentinel;
    EXPECT_TRUE(
        micros_plic_controller_prepare_tty_enable(
            &fixture.controller,
            &plan
        ) == MICROS_PLIC_OK
        && memcmp(&fixture, &snapshot, sizeof(fixture)) == 0
        && memcmp(&plan, &plan_sentinel, sizeof(plan)) != 0
    );
    micros_plic_controller_commit_tty_prepare_prevalidated(
        &fixture.controller,
        &plan
    );
    EXPECT_TRUE(
        fixture.priority == 1
        && fixture.enable == 0
        && fixture.threshold == 0
        && fixture.controller.phase == MICROS_PLIC_PREPARED
    );
    micros_plic_controller_commit_tty_enable_prevalidated(
        &fixture.controller,
        &plan
    );
    EXPECT_TRUE(
        fixture.priority == 1
        && fixture.enable
            == (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)
        && fixture.threshold == 0
        && fixture.controller.phase == MICROS_PLIC_ENABLED
    );
    snapshot = fixture;
    plan = plan_sentinel;
    EXPECT_TRUE(
        micros_plic_controller_prepare_tty_enable(
            &fixture.controller,
            &plan
        ) == MICROS_PLIC_ERROR_STATE
        && memcmp(&fixture, &snapshot, sizeof(fixture)) == 0
        && memcmp(&plan, &plan_sentinel, sizeof(plan)) == 0
    );
    return true;
}

static bool test_failure_preservation(void)
{
    struct plic_fixture fixture;
    struct plic_fixture snapshot;
    uint32_t source = UINT32_MAX;
    uint32_t source_sentinel = source;

    EXPECT_TRUE(initialize_fixture(&fixture));
    snapshot = fixture;
    EXPECT_TRUE(
        micros_plic_controller_enable_tty(&fixture.controller)
            == MICROS_PLIC_ERROR_STATE
        && memcmp(&fixture, &snapshot, sizeof(fixture)) == 0
        && micros_plic_controller_claim(
            &fixture.controller,
            &source
        ) == MICROS_PLIC_ERROR_STATE
        && source == source_sentinel
        && memcmp(&fixture, &snapshot, sizeof(fixture)) == 0
    );
    EXPECT_TRUE(
        micros_plic_controller_prepare_tty(&fixture.controller)
            == MICROS_PLIC_OK
        && micros_plic_controller_enable_tty(&fixture.controller)
            == MICROS_PLIC_OK
    );
    snapshot = fixture;
    EXPECT_TRUE(
        micros_plic_controller_complete(&fixture.controller, 9)
            == MICROS_PLIC_ERROR_ARGUMENT
        && memcmp(&fixture, &snapshot, sizeof(fixture)) == 0
    );
    fixture.enable |= UINT32_C(1) << 11;
    EXPECT_TRUE(
        micros_plic_controller_validate(&fixture.controller)
            == MICROS_PLIC_ERROR_INVARIANT
        && micros_plic_controller_disable_tty(&fixture.controller)
            == MICROS_PLIC_OK
        && micros_plic_controller_validate(&fixture.controller)
            == MICROS_PLIC_OK
    );
    return true;
}

static bool test_register_validation(void)
{
    struct plic_fixture fixture;
    struct micros_plic_registers registers;
    struct micros_plic_controller sentinel;
    struct micros_plic_controller controller;

    memset(&fixture, 0, sizeof(fixture));
    registers = fixture_registers(&fixture);
    memset(&sentinel, 0xa5, sizeof(sentinel));
    controller = sentinel;
    registers.priority = NULL;
    EXPECT_TRUE(
        micros_plic_controller_initialize(
            &controller,
            &registers
        ) == MICROS_PLIC_ERROR_ARGUMENT
        && memcmp(&controller, &sentinel, sizeof(controller)) == 0
    );
    return true;
}

static bool test_multi_source_routing(void)
{
    struct {
        uint32_t priorities[32];
        uint32_t enable;
        uint32_t threshold;
        uint32_t claim_complete;
        struct micros_plic_controller controller;
    } bank;
    struct micros_plic_registers regs;
    uint32_t claimed = 0;

    memset(&bank, 0xa5, sizeof(bank));
    memset(&bank.controller, 0, sizeof(bank.controller));
    regs = (struct micros_plic_registers){
        .priority = &bank.priorities[MICROS_TTY_UART_IRQ_SOURCE],
        .priority_base = bank.priorities,
        .enable = &bank.enable,
        .threshold = &bank.threshold,
        .claim_complete = &bank.claim_complete,
    };
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs) == MICROS_PLIC_OK
        && bank.enable == 0
        && bank.priorities[1] == 0
        && bank.priorities[MICROS_TTY_UART_IRQ_SOURCE] == 0
        && !micros_plic_controller_has_enabled_sources(&bank.controller)
    );

    /* Configure source 1 (enabled) and source 2 (masked) while TTY is disabled. */
    EXPECT_TRUE(
        micros_plic_controller_configure_source(&bank.controller, 0, true)
            == MICROS_PLIC_ERROR_ARGUMENT
        && micros_plic_controller_configure_source(&bank.controller, 32, true)
            == MICROS_PLIC_ERROR_ARGUMENT
        && micros_plic_controller_configure_source(&bank.controller, 1, true)
            == MICROS_PLIC_OK
        && micros_plic_controller_configure_source(&bank.controller, 2, false)
            == MICROS_PLIC_OK
        && bank.priorities[1] == 1
        && bank.priorities[2] == 1
        && bank.enable == (UINT32_C(1) << 1)
        && micros_plic_controller_has_enabled_sources(&bank.controller)
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
    );

    /* Coexist with TTY source 10; dynamic source 10 must be rejected while TTY owns it. */
    EXPECT_TRUE(
        micros_plic_controller_prepare_tty(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_enable_tty(&bank.controller) == MICROS_PLIC_OK
        && bank.enable == ((UINT32_C(1) << 1) | (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE))
        && micros_plic_controller_configure_source(
            &bank.controller, MICROS_TTY_UART_IRQ_SOURCE, true
        ) == MICROS_PLIC_ERROR_STATE
    );

    /* Claim, mask, unmask, complete on source 1 and source 2.
     * RISC-V PLIC Section 7 ignores completions while disabled, so complete
     * while masked must return ERROR_STATE and succeed once unmasked. */
    bank.claim_complete = 1;
    EXPECT_TRUE(
        micros_plic_controller_claim(&bank.controller, &claimed) == MICROS_PLIC_OK
        && claimed == 1
        && micros_plic_controller_mask_source(&bank.controller, 1) == MICROS_PLIC_OK
        && bank.enable == (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)
        && micros_plic_controller_complete(&bank.controller, 1) == MICROS_PLIC_ERROR_STATE
        && micros_plic_controller_unmask_source(&bank.controller, 1) == MICROS_PLIC_OK
        && micros_plic_controller_complete(&bank.controller, 1) == MICROS_PLIC_OK
        && bank.claim_complete == 1
        && micros_plic_controller_unmask_source(&bank.controller, 2) == MICROS_PLIC_OK
        && bank.enable == ((UINT32_C(1) << 1) | (UINT32_C(1) << 2)
                           | (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE))
        && micros_plic_controller_complete(&bank.controller, 3) == MICROS_PLIC_ERROR_ARGUMENT
    );

    /* Unconfiguring source 2 clears only source 2; panic_disable clears everything. */
    EXPECT_TRUE(
        micros_plic_controller_unconfigure_source(&bank.controller, 2) == MICROS_PLIC_OK
        && bank.priorities[2] == 0
        && bank.enable == ((UINT32_C(1) << 1) | (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE))
        && micros_plic_controller_panic_disable(&bank.controller) == MICROS_PLIC_OK
        && bank.enable == 0
        && bank.priorities[1] == 0
        && bank.priorities[MICROS_TTY_UART_IRQ_SOURCE] == 0
        && !micros_plic_controller_has_enabled_sources(&bank.controller)
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
    );
    return true;
}

static bool test_multi_word_and_custom_tty_source(void)
{
    struct {
        uint32_t priorities[MICROS_PLIC_MAX_SOURCES + 1];
        uint32_t enable[MICROS_PLIC_ENABLE_WORDS];
        uint32_t threshold;
        uint32_t claim_complete;
        struct micros_plic_controller controller;
    } bank;
    struct micros_plic_registers regs;
    uint32_t claimed = 0;

    /* Case 1: SiFive FU540 layout (ndev=53, tty_source=4). */
    memset(&bank, 0xa5, sizeof(bank));
    memset(&bank.controller, 0, sizeof(bank.controller));
    regs = (struct micros_plic_registers){
        .priority = &bank.priorities[4],
        .priority_base = bank.priorities,
        .enable = bank.enable,
        .threshold = &bank.threshold,
        .claim_complete = &bank.claim_complete,
        .tty_source = 4U,
        .source_count = 53U,
    };
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs) == MICROS_PLIC_OK
        && bank.enable[0] == 0U
        && bank.enable[1] == 0U
        && micros_plic_controller_prepare_tty(&bank.controller) == MICROS_PLIC_OK
        && bank.priorities[4] == 1U
        && micros_plic_controller_enable_tty(&bank.controller) == MICROS_PLIC_OK
        && bank.enable[0] == (UINT32_C(1) << 4)
        && bank.enable[1] == 0U
        && micros_plic_controller_configure_source(&bank.controller, 4U, true)
            == MICROS_PLIC_ERROR_STATE
        && micros_plic_controller_configure_source(&bank.controller, 53U, true)
            == MICROS_PLIC_OK
        && bank.enable[1] == (UINT32_C(1) << (53U - 32U))
        && micros_plic_controller_configure_source(&bank.controller, 54U, true)
            == MICROS_PLIC_ERROR_ARGUMENT
    );
    bank.claim_complete = 4U;
    EXPECT_TRUE(
        micros_plic_controller_claim(&bank.controller, &claimed) == MICROS_PLIC_OK
        && claimed == 4U
        && micros_plic_controller_complete(&bank.controller, 4U) == MICROS_PLIC_OK
    );
    /* Corrupted unused high bit (>53) in final enable word must fail validate(). */
    bank.controller.dynamic_priority_mask[1] |= UINT32_C(1) << (54U - 32U);
    EXPECT_TRUE(
        micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_ERROR_INVARIANT
    );
    bank.controller.dynamic_priority_mask[1] &= ~(UINT32_C(1) << (54U - 32U));
    EXPECT_TRUE(micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK);

    /* Case 2: High TTY IRQ source in enable word 1 (e.g., JH7110 IRQ 32, ndev=95). */
    memset(&bank, 0xa5, sizeof(bank));
    memset(&bank.controller, 0, sizeof(bank.controller));
    regs = (struct micros_plic_registers){
        .priority = &bank.priorities[32],
        .priority_base = bank.priorities,
        .enable = bank.enable,
        .threshold = &bank.threshold,
        .claim_complete = &bank.claim_complete,
        .tty_source = 32U,
        .source_count = 95U,
    };
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs) == MICROS_PLIC_OK
        && micros_plic_controller_prepare_tty(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_enable_tty(&bank.controller) == MICROS_PLIC_OK
        && bank.enable[0] == 0U
        && bank.enable[1] == UINT32_C(1)
        && bank.enable[2] == 0U
        && micros_plic_controller_configure_source(&bank.controller, 65U, true)
            == MICROS_PLIC_OK
        && bank.enable[2] == (UINT32_C(1) << 1)
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_panic_disable(&bank.controller) == MICROS_PLIC_OK
        && bank.enable[1] == 0U
        && bank.enable[2] == 0U
        && bank.priorities[32] == 0U
        && bank.priorities[65] == 0U
    );

    /* Case 3 (ADR-0263): Full 255-source PLIC across all 8 enable words
     * (PolarFire-style TTY IRQ 186 in word 5 + max dynamic source 255 in word 7). */
    memset(&bank, 0xa5, sizeof(bank));
    memset(&bank.controller, 0, sizeof(bank.controller));
    regs = (struct micros_plic_registers){
        .priority = &bank.priorities[186],
        .priority_base = bank.priorities,
        .enable = bank.enable,
        .threshold = &bank.threshold,
        .claim_complete = &bank.claim_complete,
        .tty_source = 186U,
        .source_count = 256U,
    };
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs)
        == MICROS_PLIC_ERROR_ARGUMENT
    );
    regs.source_count = MICROS_PLIC_MAX_SOURCES;
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs) == MICROS_PLIC_OK
        && micros_plic_controller_prepare_tty(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_enable_tty(&bank.controller) == MICROS_PLIC_OK
        && bank.enable[5] == (UINT32_C(1) << (186U - 160U))
        && bank.enable[7] == 0U
        && micros_plic_controller_configure_source(&bank.controller, 186U, true)
            == MICROS_PLIC_ERROR_STATE
        && micros_plic_controller_configure_source(&bank.controller, 255U, true)
            == MICROS_PLIC_OK
        && micros_plic_controller_configure_source(&bank.controller, 256U, true)
            == MICROS_PLIC_ERROR_ARGUMENT
        && bank.enable[7] == (UINT32_C(1) << 31)
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
    );
    bank.claim_complete = 255U;
    EXPECT_TRUE(
        micros_plic_controller_claim(&bank.controller, &claimed) == MICROS_PLIC_OK
        && claimed == 255U
        && micros_plic_controller_complete(&bank.controller, 255U) == MICROS_PLIC_OK
        && micros_plic_controller_panic_disable(&bank.controller) == MICROS_PLIC_OK
        && bank.enable[5] == 0U
        && bank.enable[7] == 0U
        && bank.priorities[186] == 0U
        && bank.priorities[255] == 0U
    );
    return true;
}

static bool test_multi_context_affinity_and_in_service_migration(void)
{
    struct {
        uint32_t priorities[32];
        uint32_t enable[4][1];
        uint32_t threshold[4];
        uint32_t claim_complete[4];
        struct micros_plic_controller controller;
    } bank;
    struct micros_plic_context_registers ctxs[4];
    struct micros_plic_registers regs;
    uint32_t ctx_idx = 99U;
    uint32_t claimed = 0U;

    memset(&bank, 0xa5, sizeof(bank));
    memset(&bank.controller, 0, sizeof(bank.controller));
    /* Non-zero boot hart ID (1) with non-contiguous secondary hart IDs (0, 2, 3). */
    ctxs[0] = (struct micros_plic_context_registers){
        .hart_id = 1U, .context_id = 3U,
        .enable = bank.enable[0], .threshold = &bank.threshold[0], .claim_complete = &bank.claim_complete[0],
    };
    ctxs[1] = (struct micros_plic_context_registers){
        .hart_id = 0U, .context_id = 1U,
        .enable = bank.enable[1], .threshold = &bank.threshold[1], .claim_complete = &bank.claim_complete[1],
    };
    ctxs[2] = (struct micros_plic_context_registers){
        .hart_id = 2U, .context_id = 5U,
        .enable = bank.enable[2], .threshold = &bank.threshold[2], .claim_complete = &bank.claim_complete[2],
    };
    ctxs[3] = (struct micros_plic_context_registers){
        .hart_id = 3U, .context_id = 7U,
        .enable = bank.enable[3], .threshold = &bank.threshold[3], .claim_complete = &bank.claim_complete[3],
    };
    regs = (struct micros_plic_registers){
        .priority = &bank.priorities[MICROS_TTY_UART_IRQ_SOURCE],
        .priority_base = bank.priorities,
        .enable = bank.enable[0],
        .threshold = &bank.threshold[0],
        .claim_complete = &bank.claim_complete[0],
        .tty_source = MICROS_TTY_UART_IRQ_SOURCE,
        .source_count = 31U,
        .context_count = 4U,
        .boot_hart_id = 1U,
        .boot_context_id = 3U,
        .contexts = ctxs,
    };

    /* Reject duplicate hart_id or duplicate context_id during initialize. */
    ctxs[2].hart_id = 1U;
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs)
        == MICROS_PLIC_ERROR_ARGUMENT
    );
    ctxs[2].hart_id = 2U;
    ctxs[3].context_id = 5U;
    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs)
        == MICROS_PLIC_ERROR_ARGUMENT
    );
    ctxs[3].context_id = 7U;

    EXPECT_TRUE(
        micros_plic_controller_initialize(&bank.controller, &regs) == MICROS_PLIC_OK
        && bank.enable[0][0] == 0U && bank.enable[1][0] == 0U
        && bank.enable[2][0] == 0U && bank.enable[3][0] == 0U
        && bank.threshold[0] == 0U && bank.threshold[1] == 0U
        && bank.threshold[2] == 0U && bank.threshold[3] == 0U
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_find_context_by_hart_id(&bank.controller, 1U, &ctx_idx)
        && ctx_idx == 0U
        && micros_plic_controller_find_context_by_hart_id(&bank.controller, 2U, &ctx_idx)
        && ctx_idx == 2U
        && !micros_plic_controller_find_context_by_hart_id(&bank.controller, 9U, &ctx_idx)
    );

    /* Enable TTY on boot context 0 and configure dynamic source 5 routed to context 2. */
    EXPECT_TRUE(
        micros_plic_controller_prepare_tty(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_enable_tty(&bank.controller) == MICROS_PLIC_OK
        && micros_plic_controller_set_source_affinity(&bank.controller, 5U, 2U)
            == MICROS_PLIC_OK
        && micros_plic_controller_configure_source(&bank.controller, 5U, true)
            == MICROS_PLIC_OK
        && bank.enable[0][0] == (UINT32_C(1) << MICROS_TTY_UART_IRQ_SOURCE)
        && bank.enable[1][0] == 0U
        && bank.enable[2][0] == (UINT32_C(1) << 5)
        && bank.enable[3][0] == 0U
        && micros_plic_controller_has_enabled_sources_for_context(&bank.controller, 0U)
        && !micros_plic_controller_has_enabled_sources_for_context(&bank.controller, 1U)
        && micros_plic_controller_has_enabled_sources_for_context(&bank.controller, 2U)
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
    );

    /* Claim source 5 on context 2, mask it (IN_SERVICE), then migrate affinity to context 3. */
    bank.claim_complete[2] = 5U;
    bank.claim_complete[3] = 0U;
    EXPECT_TRUE(
        micros_plic_controller_claim_on_context(&bank.controller, 2U, &claimed)
            == MICROS_PLIC_OK
        && claimed == 5U
        && micros_plic_controller_context_claimed_count(&bank.controller, 2U) == 1U
        && micros_plic_controller_mask_source(&bank.controller, 5U) == MICROS_PLIC_OK
        && bank.enable[2][0] == 0U
        && micros_plic_controller_set_source_affinity(&bank.controller, 5U, 3U)
            == MICROS_PLIC_OK
        && bank.enable[2][0] == 0U
        && bank.enable[3][0] == 0U
        && micros_plic_controller_unmask_source(&bank.controller, 5U) == MICROS_PLIC_OK
        && bank.enable[2][0] == 0U
        && bank.enable[3][0] == (UINT32_C(1) << 5)
    );

    /* Completing source 5 must write completion to claiming context 2 while leaving it armed on context 3! */
    bank.claim_complete[2] = 0U;
    bank.claim_complete[3] = 0xdeadbeefU;
    EXPECT_TRUE(
        micros_plic_controller_complete(&bank.controller, 5U) == MICROS_PLIC_OK
        && bank.claim_complete[2] == 5U
        && bank.claim_complete[3] == 0xdeadbeefU
        && bank.enable[2][0] == 0U
        && bank.enable[3][0] == (UINT32_C(1) << 5)
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
    );

    /* Migrating an already-armed source 5 from context 3 to context 1 moves the enable bit atomically. */
    EXPECT_TRUE(
        micros_plic_controller_set_source_affinity(&bank.controller, 5U, 1U)
            == MICROS_PLIC_OK
        && bank.enable[3][0] == 0U
        && bank.enable[1][0] == (UINT32_C(1) << 5)
        && micros_plic_controller_source_target_context(&bank.controller, 5U, &ctx_idx)
            == MICROS_PLIC_OK
        && ctx_idx == 1U
        && micros_plic_controller_set_source_affinity(&bank.controller, 5U, 4U)
            == MICROS_PLIC_ERROR_ARGUMENT
        && micros_plic_controller_panic_disable(&bank.controller) == MICROS_PLIC_OK
        && bank.enable[0][0] == 0U && bank.enable[1][0] == 0U
        && bank.enable[2][0] == 0U && bank.enable[3][0] == 0U
        && bank.threshold[2] == 0U
        && micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK
    );

    /* Validate catches corrupted self-pointer, context_enabled_mask bit 0, and claimed_context. */
    bank.controller.source_claimed_context[5] = 4U;
    EXPECT_TRUE(micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_ERROR_INVARIANT);
    bank.controller.source_claimed_context[5] = MICROS_PLIC_CONTEXT_NONE;
    bank.controller.context_enabled_mask[1][0] = 1U;
    EXPECT_TRUE(micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_ERROR_INVARIANT);
    bank.controller.context_enabled_mask[1][0] = 0U;
    bank.controller.registers.contexts = ctxs;
    EXPECT_TRUE(micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_ERROR_ARGUMENT);
    bank.controller.registers.contexts = bank.controller.contexts;
    EXPECT_TRUE(micros_plic_controller_validate(&bank.controller) == MICROS_PLIC_OK);
    return true;
}

bool micros_plic_test_run(void)
{
    return (
        test_route_transitions()
        && test_prevalidated_enable_order()
        && test_failure_preservation()
        && test_register_validation()
        && test_multi_source_routing()
        && test_multi_word_and_custom_tty_source()
        && test_multi_context_affinity_and_in_service_migration()
    );
}
