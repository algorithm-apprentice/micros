#include "micros/goldfish_rtc.h"

#include <stddef.h>

bool goldfish_rtc_read_ns(const struct goldfish_rtc_ops *ops, uint64_t *ns_out)
{
    uint32_t low;
    uint32_t high;

    if (ops == NULL || ops->read32 == NULL || ns_out == NULL) {
        return false;
    }
    /* TIME_LOW read MUST precede TIME_HIGH so hardware latches high bits atomically. */
    low = ops->read32(ops->context, GOLDFISH_RTC_REG_TIME_LOW);
    high = ops->read32(ops->context, GOLDFISH_RTC_REG_TIME_HIGH);
    *ns_out = ((uint64_t)high << 32) | (uint64_t)low;
    return true;
}

bool goldfish_rtc_write_ns(const struct goldfish_rtc_ops *ops, uint64_t ns)
{
    if (ops == NULL || ops->write32 == NULL) {
        return false;
    }
    ops->write32(ops->context, GOLDFISH_RTC_REG_TIME_HIGH, (uint32_t)(ns >> 32));
    ops->write32(ops->context, GOLDFISH_RTC_REG_TIME_LOW, (uint32_t)(ns & UINT32_C(0xffffffff)));
    return true;
}

bool goldfish_rtc_disable_alarm(const struct goldfish_rtc_ops *ops)
{
    if (ops == NULL || ops->write32 == NULL) {
        return false;
    }
    ops->write32(ops->context, GOLDFISH_RTC_REG_IRQ_ENABLED, 0U);
    ops->write32(ops->context, GOLDFISH_RTC_REG_CLEAR_ALARM, 1U);
    ops->write32(ops->context, GOLDFISH_RTC_REG_CLEAR_INTERRUPT, 1U);
    return true;
}

bool goldfish_rtc_alarm_active(const struct goldfish_rtc_ops *ops, bool *active_out)
{
    uint32_t st;

    if (ops == NULL || ops->read32 == NULL || active_out == NULL) {
        return false;
    }
    st = ops->read32(ops->context, GOLDFISH_RTC_REG_ALARM_STATUS);
    *active_out = (st & 1U) != 0U;
    return true;
}
