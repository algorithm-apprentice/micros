#ifndef MICROS_GOLDFISH_RTC_H
#define MICROS_GOLDFISH_RTC_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Portable google,goldfish-rtc MMIO register driver (ADR-0270).
 * Hardware contract (QEMU virt / Goldfish RTC):
 *   - Reading TIME_LOW (0x00) atomically latches the 64-bit nanosecond epoch
 *     counter so a subsequent TIME_HIGH (0x04) read is tear-free.
 *   - Writing TIME_HIGH (0x04) followed by TIME_LOW (0x00) updates the clock.
 */
enum {
    GOLDFISH_RTC_REG_TIME_LOW = 0x00U,
    GOLDFISH_RTC_REG_TIME_HIGH = 0x04U,
    GOLDFISH_RTC_REG_ALARM_LOW = 0x08U,
    GOLDFISH_RTC_REG_ALARM_HIGH = 0x0cU,
    GOLDFISH_RTC_REG_IRQ_ENABLED = 0x10U,
    GOLDFISH_RTC_REG_CLEAR_ALARM = 0x14U,
    GOLDFISH_RTC_REG_ALARM_STATUS = 0x18U,
    GOLDFISH_RTC_REG_CLEAR_INTERRUPT = 0x1cU,
};

struct goldfish_rtc_ops {
    void *context;
    uint32_t (*read32)(void *context, uint32_t offset);
    void (*write32)(void *context, uint32_t offset, uint32_t value);
};

bool goldfish_rtc_read_ns(const struct goldfish_rtc_ops *ops, uint64_t *ns_out);
bool goldfish_rtc_write_ns(const struct goldfish_rtc_ops *ops, uint64_t ns);
bool goldfish_rtc_disable_alarm(const struct goldfish_rtc_ops *ops);
bool goldfish_rtc_alarm_active(const struct goldfish_rtc_ops *ops, bool *active_out);

#endif
