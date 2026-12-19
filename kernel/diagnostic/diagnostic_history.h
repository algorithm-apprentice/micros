#ifndef KERNEL_DIAGNOSTIC_HISTORY_H
#define KERNEL_DIAGNOSTIC_HISTORY_H

#include "kernel/diagnostic/diagnostic_history_core.h"

struct micros_hart;
struct micros_trap_frame;
struct micros_tty_control_request;
struct micros_tty_handoff_runtime_state;

const struct micros_diagnostic_history *diagnostic_history_state(void);
void diagnostic_record_byte(uint8_t byte);
void diagnostic_record_end(void);
void diagnostic_handoff(void);
bool diagnostic_handoff_cursor(uint32_t *cursor);
bool diagnostic_notification_pending(void);
void diagnostic_notification_committed(void);
uint64_t diagnostic_control_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct micros_tty_control_request *request,
    const struct micros_tty_handoff_runtime_state *state
);
void diagnostic_notify_pending(struct micros_hart *hart, struct micros_trap_frame *frame);
void diagnostic_control_reset_reader(void);
int32_t diagnostic_panic_size(void);
uint8_t diagnostic_panic_byte(uint32_t index);
void diagnostic_panic_report(void);

#endif
