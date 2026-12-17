#ifndef MICROS_ARCH_RISCV64_PLATFORM_H
#define MICROS_ARCH_RISCV64_PLATFORM_H

#include <stdbool.h>
#include <stdint.h>

#include "micros/platform_info.h"

enum {
    MICROS_RISCV_PLIC_PRIORITY_PAGE_BASE = 0x0c000000,
    MICROS_RISCV_PLIC_UART0_PRIORITY = 0x0c000028,
    MICROS_RISCV_PLIC_SUPERVISOR_ENABLE_PAGE_BASE = 0x0c002000,
    MICROS_RISCV_PLIC_SUPERVISOR_ENABLE_WORD = 0x0c002080,
    MICROS_RISCV_PLIC_SUPERVISOR_CONTEXT_PAGE_BASE = 0x0c201000,
    MICROS_RISCV_PLIC_SUPERVISOR_THRESHOLD = 0x0c201000,
    MICROS_RISCV_PLIC_SUPERVISOR_CLAIM_COMPLETE = 0x0c201004,
    MICROS_RISCV_UART0_BASE = 0x10000000,
    MICROS_RISCV_VIRTIO_MMIO_BASE = 0x10001000,
    MICROS_RISCV_VIRTIO_MMIO_STRIDE = 0x00001000,
    MICROS_RISCV_VIRTIO_MMIO_SLOT_COUNT = 8,
    SBI_RESET_TYPE_SHUTDOWN = 0,
    SBI_RESET_TYPE_COLD_REBOOT = 1,
    SBI_RESET_TYPE_WARM_REBOOT = 2,
    SBI_RESET_REASON_NONE = 0,
    SBI_RESET_REASON_SYSTEM_FAILURE = 1,
};

void uart_configure_platform(const struct micros_platform_uart *uart);
bool uart_wait_transmitter_empty(uint64_t max_attempts);
void uart_write(const char *text);
void uart_write_hex64(uint64_t value);
void uart_flush(void);
intptr_t sbi_debug_console_write_byte(uint8_t byte);
bool uart_panic_seize(void);
bool uart_console_begin_preflight(void);
void uart_console_begin_quiesce_prevalidated(void);
void uart_console_handoff_commit_prevalidated(void);
bool uart_console_handoff_is_active(void);
bool uart_console_handoff_is_quiesced(void);
bool uart_console_panic_is_active(void);
intptr_t sbi_set_timer(uint64_t absolute_time);
intptr_t sbi_send_ipi(uint64_t hart_mask, uint64_t hart_mask_base);
intptr_t sbi_remote_fence_i(uint64_t hart_mask, uint64_t hart_mask_base);
intptr_t sbi_remote_sfence_vma(
    uint64_t hart_mask,
    uint64_t hart_mask_base,
    uint64_t start_addr,
    uint64_t size
);
intptr_t sbi_hart_start(
    uintptr_t hartid,
    uintptr_t start_addr,
    uintptr_t opaque
);
intptr_t sbi_hart_stop(void);
intptr_t sbi_hart_get_status(uintptr_t hartid, intptr_t *status_out);
intptr_t sbi_system_reset(uint32_t reset_type, uint32_t reset_reason);
uint64_t riscv_read_time(void);

#endif
