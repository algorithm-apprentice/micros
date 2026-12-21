#include "micros/goldfish_rtc.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "goldfish_rtc_test FAIL at %s:%d: %s\n",           \
                    __FILE__, __LINE__, #cond);                                \
            return false;                                                      \
        }                                                                      \
    } while (0)

struct mock_goldfish_rtc {
    uint64_t time_ns;
    uint32_t latched_high;
    bool advance_on_low_read;
    uint32_t irq_enabled;
    uint32_t alarm_status;
    uint32_t clear_alarm_calls;
    uint32_t clear_irq_calls;
    uint32_t last_write_seq[4];
    size_t write_seq_len;
};

static uint32_t mock_read32(void *ctx, uint32_t offset)
{
    struct mock_goldfish_rtc *m = (struct mock_goldfish_rtc *)ctx;

    if (offset == GOLDFISH_RTC_REG_TIME_LOW) {
        uint32_t lo = (uint32_t)(m->time_ns & UINT32_C(0xffffffff));

        m->latched_high = (uint32_t)(m->time_ns >> 32);
        if (m->advance_on_low_read) {
            /* Simulate carry across 32-bit boundary right after TIME_LOW read. */
            m->time_ns += UINT64_C(0x100000000);
        }
        return lo;
    }
    if (offset == GOLDFISH_RTC_REG_TIME_HIGH) {
        return m->latched_high;
    }
    if (offset == GOLDFISH_RTC_REG_ALARM_STATUS) {
        return m->alarm_status;
    }
    return 0U;
}

static void mock_write32(void *ctx, uint32_t offset, uint32_t value)
{
    struct mock_goldfish_rtc *m = (struct mock_goldfish_rtc *)ctx;

    if (m->write_seq_len < 4U) {
        m->last_write_seq[m->write_seq_len++] = offset;
    }
    if (offset == GOLDFISH_RTC_REG_TIME_HIGH) {
        m->time_ns = (m->time_ns & UINT64_C(0xffffffff)) | ((uint64_t)value << 32);
    } else if (offset == GOLDFISH_RTC_REG_TIME_LOW) {
        m->time_ns = (m->time_ns & UINT64_C(0xffffffff00000000)) | (uint64_t)value;
    } else if (offset == GOLDFISH_RTC_REG_IRQ_ENABLED) {
        m->irq_enabled = value;
    } else if (offset == GOLDFISH_RTC_REG_CLEAR_ALARM) {
        m->alarm_status = 0U;
        ++m->clear_alarm_calls;
    } else if (offset == GOLDFISH_RTC_REG_CLEAR_INTERRUPT) {
        ++m->clear_irq_calls;
    }
}

static bool test_latched_read_and_write(void)
{
    struct mock_goldfish_rtc m;
    struct goldfish_rtc_ops ops = {
        .context = &m,
        .read32 = mock_read32,
        .write32 = mock_write32,
    };
    /* 2026-12-22T00:00:00Z in nanoseconds (~1.7978976e18 ns) */
    const uint64_t sample_ns = UINT64_C(1797897600) * UINT64_C(1000000000) + UINT64_C(0xffffffff);
    uint64_t got = 0U;
    bool active = false;

    memset(&m, 0, sizeof(m));
    m.time_ns = sample_ns;
    m.advance_on_low_read = true;
    m.irq_enabled = 1U;
    m.alarm_status = 1U;

    /* Latched TIME_LOW -> TIME_HIGH must return exact pre-carry 64-bit timestamp. */
    CHECK(goldfish_rtc_read_ns(&ops, &got));
    CHECK(got == sample_ns);

    /* Next read observes the advanced counter cleanly. */
    m.advance_on_low_read = false;
    CHECK(goldfish_rtc_read_ns(&ops, &got));
    CHECK(got == sample_ns + UINT64_C(0x100000000));

    /* Write must program TIME_HIGH before TIME_LOW. */
    m.write_seq_len = 0U;
    CHECK(goldfish_rtc_write_ns(&ops, UINT64_C(1800000000123456789)));
    CHECK(m.write_seq_len == 2U);
    CHECK(m.last_write_seq[0] == GOLDFISH_RTC_REG_TIME_HIGH);
    CHECK(m.last_write_seq[1] == GOLDFISH_RTC_REG_TIME_LOW);
    CHECK(goldfish_rtc_read_ns(&ops, &got));
    CHECK(got == UINT64_C(1800000000123456789));

    /* Alarm status & disable */
    CHECK(goldfish_rtc_alarm_active(&ops, &active) && active);
    CHECK(goldfish_rtc_disable_alarm(&ops));
    CHECK(m.irq_enabled == 0U && m.clear_alarm_calls == 1U && m.clear_irq_calls == 1U);
    CHECK(goldfish_rtc_alarm_active(&ops, &active) && !active);

    /* Null argument guards */
    CHECK(!goldfish_rtc_read_ns(NULL, &got));
    CHECK(!goldfish_rtc_read_ns(&ops, NULL));
    CHECK(!goldfish_rtc_write_ns(NULL, 0U));
    CHECK(!goldfish_rtc_disable_alarm(NULL));
    CHECK(!goldfish_rtc_alarm_active(&ops, NULL));
    return true;
}

int main(void)
{
    if (!test_latched_read_and_write()) {
        return 1;
    }
    printf("goldfish_rtc_test: PASS\n");
    return 0;
}
