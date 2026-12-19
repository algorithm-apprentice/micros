#ifndef VM_COMMAND_WORK_H
#define VM_COMMAND_WORK_H

#include "tests/qemu/vm_validation_work.h"

#if defined(MICROS_TEST_VM_COMMAND_COUNTS)
#include "kernel/vm/vm_handoff_syscall.h"

enum syscall_return micros_vm01_dispatch(
    struct micros_hart *hart,
    struct micros_trap_frame *frame,
    const struct syscall_context *context,
    const struct syscall_arguments *arguments
);
bool micros_vm01_work_finish(void);
bool micros_vm01_work_report(void);

#define VM01_DISPATCH micros_vm01_dispatch
#define VM01_FINISH() micros_vm01_work_finish()
#define VM01_REPORT() micros_vm01_work_report()
#else
#define VM01_DISPATCH vm_handoff_handle_captured_user_ecall
#define VM01_FINISH() true
#define VM01_REPORT() true
#endif

#endif
