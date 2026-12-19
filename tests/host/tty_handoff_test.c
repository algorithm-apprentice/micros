#include "tty_handoff_test_internal.h"

static bool tty_handoff_test_advance_to_phase(
    enum tty_console_phase phase,
    struct tty_handoff *state
);

static bool tty_handoff_test_complete_handoff(void)
{
    struct tty_handoff state;

    EXPECT_TRUE(
        tty_handoff_initialize(&state)
            == TTY_HANDOFF_OK
        && tty_handoff_validate(&state)
            == TTY_HANDOFF_OK
        && state.console_phase == TTY_CONSOLE_EARLY
        && state.route_phase == TTY_ROUTE_DISABLED
        && !state.deadline_armed
    );
    EXPECT_TRUE(
        tty_handoff_begin(&state, 100, 50)
            == TTY_HANDOFF_OK
        && state.console_phase
            == TTY_CONSOLE_MAP_REQUESTED
        && state.deadline_armed
        && state.deadline == 150
        && !tty_handoff_deadline_expired(&state, 149)
        && tty_handoff_deadline_expired(&state, 150)
        && tty_handoff_mark_mapped(&state)
            == TTY_HANDOFF_OK
        && state.console_phase == TTY_CONSOLE_MAPPED
        && state.deadline == 150
        && tty_handoff_release(&state)
            == TTY_HANDOFF_OK
        && state.console_phase == TTY_CONSOLE_STARTING
        && state.deadline == 150
        && tty_handoff_commit(&state)
            == TTY_HANDOFF_OK
        && state.console_phase == TTY_CONSOLE_OWNED
        && state.route_phase == TTY_ROUTE_IDLE
        && state.deadline == 150
        && tty_handoff_claim(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_OK
        && state.route_phase == TTY_ROUTE_IN_SERVICE
        && state.claimed_source == MICROS_TTY_UART_IRQ_SOURCE
        && tty_handoff_complete(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_OK
        && state.route_phase == TTY_ROUTE_IDLE
        && state.claimed_source == 0
        && tty_handoff_accept_ready(&state, 149)
            == TTY_HANDOFF_OK
        && !state.deadline_armed
        && state.deadline == 0
        && tty_handoff_validate(&state)
            == TTY_HANDOFF_OK
    );
    return true;
}

static bool tty_handoff_test_deadline_covers_every_pre_ready_phase(void)
{
    const enum tty_console_phase phases[] = {
        TTY_CONSOLE_MAP_REQUESTED,
        TTY_CONSOLE_MAPPED,
        TTY_CONSOLE_STARTING,
        TTY_CONSOLE_OWNED,
    };
    size_t index;

    for (index = 0; index < sizeof(phases) / sizeof(phases[0]); ++index) {
        struct tty_handoff state;

        EXPECT_TRUE(
            tty_handoff_test_advance_to_phase(phases[index], &state)
            && state.deadline_armed
            && state.deadline == 20
            && !tty_handoff_deadline_expired(&state, 19)
            && tty_handoff_deadline_expired(&state, 20)
            && tty_handoff_deadline_expired(&state, 21)
        );
    }
    return true;
}

static bool tty_handoff_test_ready_preserves_retained_route(void)
{
    struct tty_handoff state;

    EXPECT_TRUE(
        tty_handoff_test_advance_to_phase(TTY_CONSOLE_OWNED, &state)
        && tty_handoff_claim(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_OK
    );
    EXPECT_TRUE(
        tty_handoff_accept_ready(&state, 19)
            == TTY_HANDOFF_OK
        && state.console_phase == TTY_CONSOLE_OWNED
        && state.route_phase == TTY_ROUTE_IN_SERVICE
        && state.claimed_source == MICROS_TTY_UART_IRQ_SOURCE
        && !state.deadline_armed
        && state.deadline == 0
        && tty_handoff_complete(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_OK
        && state.route_phase == TTY_ROUTE_IDLE
    );
    return true;
}

static bool tty_handoff_test_uart_console_ownership(void)
{
    struct micros_uart_console_state state;
    struct micros_uart_console_state snapshot;

    EXPECT_TRUE(
        micros_uart_console_initialize(&state)
            == MICROS_UART_CONSOLE_OK
        && micros_uart_console_validate(&state)
            == MICROS_UART_CONSOLE_OK
        && micros_uart_console_preflight_begin(&state)
            == MICROS_UART_CONSOLE_OK
        && micros_uart_console_output_allowed(&state)
    );
    EXPECT_TRUE(
        micros_uart_console_quiesce(&state)
            == MICROS_UART_CONSOLE_OK
        && state.owner == MICROS_UART_CONSOLE_OWNER_EARLY
        && state.quiesced
        && micros_uart_console_output_allowed(&state)
        && micros_uart_console_commit_handoff(&state)
            == MICROS_UART_CONSOLE_OK
        && state.owner == MICROS_UART_CONSOLE_OWNER_TTY
        && !micros_uart_console_output_allowed(&state)
    );
    snapshot = state;
    EXPECT_TRUE(
        micros_uart_console_preflight_begin(&state)
            == MICROS_UART_CONSOLE_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && micros_uart_console_panic(&state)
            == MICROS_UART_CONSOLE_OK
        && state.owner == MICROS_UART_CONSOLE_OWNER_PANIC
        && micros_uart_console_output_allowed(&state)
        && micros_uart_console_panic(&state)
            == MICROS_UART_CONSOLE_OK
        && micros_uart_console_validate(&state)
            == MICROS_UART_CONSOLE_OK
    );
    return true;
}

static bool tty_handoff_test_failure_preservation(void)
{
    struct tty_handoff state;
    struct tty_handoff snapshot;

    EXPECT_TRUE(
        tty_handoff_initialize(&state)
            == TTY_HANDOFF_OK
    );
    snapshot = state;
    EXPECT_TRUE(
        tty_handoff_mark_mapped(&state)
            == TTY_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_handoff_begin(&state, UINT64_MAX, 1)
            == TTY_HANDOFF_ERROR_RANGE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_handoff_begin(&state, 1, 0)
            == TTY_HANDOFF_ERROR_ARGUMENT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    EXPECT_TRUE(
        tty_handoff_begin(&state, 1, 10)
            == TTY_HANDOFF_OK
        && tty_handoff_mark_mapped(&state)
            == TTY_HANDOFF_OK
    );
    snapshot = state;
    EXPECT_TRUE(
        tty_handoff_mark_mapped(&state)
            == TTY_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_handoff_release(&state)
            == TTY_HANDOFF_OK
        && tty_handoff_commit(&state)
            == TTY_HANDOFF_OK
    );
    snapshot = state;
    EXPECT_TRUE(
        tty_handoff_claim(&state, 9)
            == TTY_HANDOFF_ERROR_ARGUMENT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_handoff_complete(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_handoff_accept_ready(&state, 11)
            == TTY_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    EXPECT_TRUE(
        tty_handoff_claim(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_OK
    );
    snapshot = state;
    EXPECT_TRUE(
        tty_handoff_claim(
            &state,
            MICROS_TTY_UART_IRQ_SOURCE
        ) == TTY_HANDOFF_ERROR_STATE
        && memcmp(&state, &snapshot, sizeof(state)) == 0
        && tty_handoff_complete(&state, 9)
            == TTY_HANDOFF_ERROR_ARGUMENT
        && memcmp(&state, &snapshot, sizeof(state)) == 0
    );
    return true;
}

static bool tty_handoff_test_advance_to_phase(
    enum tty_console_phase phase,
    struct tty_handoff *state
)
{
    if (
        tty_handoff_initialize(state)
            != TTY_HANDOFF_OK
        || phase == TTY_CONSOLE_EARLY
    ) {
        return phase == TTY_CONSOLE_EARLY;
    }
    if (
        tty_handoff_begin(state, 10, 10)
            != TTY_HANDOFF_OK
        || phase == TTY_CONSOLE_MAP_REQUESTED
    ) {
        return phase == TTY_CONSOLE_MAP_REQUESTED;
    }
    if (
        tty_handoff_mark_mapped(state)
            != TTY_HANDOFF_OK
        || phase == TTY_CONSOLE_MAPPED
    ) {
        return phase == TTY_CONSOLE_MAPPED;
    }
    if (
        tty_handoff_release(state)
            != TTY_HANDOFF_OK
        || phase == TTY_CONSOLE_STARTING
    ) {
        return phase == TTY_CONSOLE_STARTING;
    }
    return (
        tty_handoff_commit(state) == TTY_HANDOFF_OK
        && phase == TTY_CONSOLE_OWNED
    );
}

static bool tty_handoff_test_terminal_panic(void)
{
    const enum tty_console_phase phases[] = {
        TTY_CONSOLE_EARLY,
        TTY_CONSOLE_MAP_REQUESTED,
        TTY_CONSOLE_MAPPED,
        TTY_CONSOLE_STARTING,
        TTY_CONSOLE_OWNED,
    };
    size_t index;

    for (index = 0; index < sizeof(phases) / sizeof(phases[0]); ++index) {
        struct tty_handoff state;

        EXPECT_TRUE(
            tty_handoff_test_advance_to_phase(phases[index], &state)
            && tty_handoff_panic(&state)
                == TTY_HANDOFF_OK
            && state.console_phase == TTY_CONSOLE_PANIC
            && state.route_phase == TTY_ROUTE_PANIC
            && !state.deadline_armed
            && state.deadline == 0
            && state.claimed_source == 0
            && tty_handoff_panic(&state)
                == TTY_HANDOFF_OK
            && tty_handoff_begin(&state, 1, 1)
                == TTY_HANDOFF_ERROR_STATE
            && tty_handoff_validate(&state)
                == TTY_HANDOFF_OK
        );
    }
    return true;
}

static bool tty_handoff_test_invariant_rejection(void)
{
    struct tty_handoff state;

    EXPECT_TRUE(
        tty_handoff_initialize(&state)
            == TTY_HANDOFF_OK
    );
    state.route_phase = TTY_ROUTE_IDLE;
    EXPECT_TRUE(
        tty_handoff_validate(&state)
            == TTY_HANDOFF_ERROR_INVARIANT
        && tty_handoff_panic(&state)
            == TTY_HANDOFF_OK
        && tty_handoff_validate(&state)
            == TTY_HANDOFF_OK
    );
    return true;
}

bool tty_handoff_test_run(void)
{
    return (
        tty_handoff_test_complete_handoff()
        && tty_handoff_test_deadline_covers_every_pre_ready_phase()
        && tty_handoff_test_ready_preserves_retained_route()
        && tty_handoff_test_uart_console_ownership()
        && tty_handoff_test_failure_preservation()
        && tty_handoff_test_device_leaf_classification()
        && tty_handoff_test_runtime_lifecycle_validation()
        && tty_handoff_test_terminal_panic()
        && tty_handoff_test_invariant_rejection()
    );
}
