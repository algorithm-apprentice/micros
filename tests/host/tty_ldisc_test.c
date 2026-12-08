#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/tty/tty_ldisc.h"
#include "micros/tty.h"

#define EXPECT_TRUE(cond) \
    do { \
        if (!(cond)) { \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            return false; \
        } \
    } while (0)

static bool test_canonical_editing_eof_and_signals(void)
{
    struct micros_tty_ldisc ld;
    struct micros_tty_ldisc_effects fx;
    uint8_t buf[64];
    size_t bytes = 0;
    size_t entries = 0;

    micros_tty_ldisc_init(&ld);
    EXPECT_TRUE(micros_tty_ldisc_validate(&ld));
    EXPECT_TRUE(!micros_tty_ldisc_read_ready(&ld, 16, NULL, NULL, NULL));

    /* Type "ab\x7fc\r" -> erase 'b', CR->NL, ready line "ac\n" */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'a', &fx) && fx.echo_count == 1 && fx.echo[0] == 'a');
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'b', &fx) && fx.echo_count == 1 && fx.echo[0] == 'b');
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x7f, &fx) && fx.echo_count == 3 && memcmp(fx.echo, "\b \b", 3) == 0);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'c', &fx) && fx.echo_count == 1 && fx.echo[0] == 'c');
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '\r', &fx) && fx.echo_count == 1 && fx.echo[0] == '\n');
    EXPECT_TRUE(micros_tty_ldisc_validate(&ld));
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 16, NULL, NULL, NULL));
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, sizeof(buf), &bytes, &entries));
    EXPECT_TRUE(bytes == 3 && entries == 3 && memcmp(buf, "ac\n", 3) == 0);
    micros_tty_ldisc_read_commit(&ld, entries);
    EXPECT_TRUE(micros_tty_ldisc_validate(&ld) && ld.input_count == 0);

    /* VKILL (^U) clears current line and echoes '\n' */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'x', &fx));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'y', &fx));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x15, &fx) && fx.echo_count == 1 && fx.echo[0] == '\n');
    EXPECT_TRUE(micros_tty_ldisc_validate(&ld) && ld.input_count == 0);

    /* VEOF (^D) at start of line yields 0 bytes; after chars yields buffered chars without newline */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x04, &fx) && fx.echo_count == 0);
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 16, NULL, NULL, NULL));
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, sizeof(buf), &bytes, &entries));
    EXPECT_TRUE(bytes == 0 && entries == 1);
    micros_tty_ldisc_read_commit(&ld, entries);
    EXPECT_TRUE(micros_tty_ldisc_validate(&ld) && ld.input_count == 0);

    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'h', &fx));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'i', &fx));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x04, &fx));
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, 2, &bytes, &entries));
    EXPECT_TRUE(bytes == 2 && entries == 3 && memcmp(buf, "hi", 2) == 0);
    micros_tty_ldisc_read_commit(&ld, entries);
    EXPECT_TRUE(micros_tty_ldisc_validate(&ld) && ld.input_count == 0);

    /* ISIG (^C, ^\, ^Z) flushes input unless NOFLSH */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'q', &fx));
    EXPECT_TRUE(
        micros_tty_ldisc_input_byte(&ld, 0x03, &fx)
        && fx.signal_event == MICROS_TTY_EVENT_SIGINT
        && fx.echo_count == 3 && memcmp(fx.echo, "^C\n", 3) == 0
    );
    EXPECT_TRUE(ld.input_count == 0 && micros_tty_ldisc_validate(&ld));

    ld.termios.c_lflag |= MICROS_TERMIOS_NOFLSH;
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'q', &fx));
    EXPECT_TRUE(
        micros_tty_ldisc_input_byte(&ld, 0x1a, &fx)
        && fx.signal_event == MICROS_TTY_EVENT_SIGTSTP
    );
    EXPECT_TRUE(ld.input_count == 1 && micros_tty_ldisc_validate(&ld));
    return true;
}

static bool test_noncanonical_vmin_vtime_and_output(void)
{
    struct micros_tty_ldisc ld;
    struct micros_termios_wire raw;
    struct micros_tty_ldisc_effects fx;
    uint8_t buf[32];
    size_t bytes = 0, entries = 0, in_c = 0, out_w = 0;
    bool timed = false;
    uint8_t vmin = 0, vtime = 0;

    micros_tty_ldisc_init(&ld);
    raw = ld.termios;
    raw.c_iflag &= ~(MICROS_TERMIOS_ICRNL | MICROS_TERMIOS_IGNCR | MICROS_TERMIOS_INLCR);
    raw.c_oflag &= ~MICROS_TERMIOS_OPOST;
    raw.c_lflag &= ~(MICROS_TERMIOS_ICANON | MICROS_TERMIOS_ECHO | MICROS_TERMIOS_ISIG);

    /* Case 1: VMIN=0, VTIME=0 -> always ready, returns 0 if empty */
    raw.c_cc[MICROS_TERMIOS_VMIN] = 0;
    raw.c_cc[MICROS_TERMIOS_VTIME] = 0;
    micros_tty_ldisc_set_termios(&ld, &raw, true);
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime) && !timed);
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, 8, &bytes, &entries) && bytes == 0 && entries == 0);

    /* Raw passes ^C and \r verbatim without signal or CR->NL or echo */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x03, &fx) && fx.signal_event == 0 && fx.echo_count == 0);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '\r', &fx) && fx.echo_count == 0);
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, 8, &bytes, &entries));
    EXPECT_TRUE(bytes == 2 && buf[0] == 0x03 && buf[1] == '\r');
    micros_tty_ldisc_read_commit(&ld, entries);

    /* Case 2: VMIN=3, VTIME=0 -> blocks until 3 bytes (or requested count if smaller) */
    raw.c_cc[MICROS_TERMIOS_VMIN] = 3;
    raw.c_cc[MICROS_TERMIOS_VTIME] = 0;
    micros_tty_ldisc_set_termios(&ld, &raw, true);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '1', &fx));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '2', &fx));
    EXPECT_TRUE(!micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime) && !timed);
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 2, &timed, &vmin, &vtime));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '3', &fx));
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime));
    micros_tty_ldisc_flush_input(&ld);

    /* Case 3: VMIN=0, VTIME=2 -> timed_wait when empty, ready when >= 1 byte */
    raw.c_cc[MICROS_TERMIOS_VMIN] = 0;
    raw.c_cc[MICROS_TERMIOS_VTIME] = 2;
    micros_tty_ldisc_set_termios(&ld, &raw, true);
    EXPECT_TRUE(!micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime) && timed && vtime == 2);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'x', &fx));
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime) && !timed);
    micros_tty_ldisc_flush_input(&ld);

    /* Case 4: VMIN=4, VTIME=2 -> not ready when empty (blocking wait for byte 1), ready at 1 byte */
    raw.c_cc[MICROS_TERMIOS_VMIN] = 4;
    raw.c_cc[MICROS_TERMIOS_VTIME] = 2;
    micros_tty_ldisc_set_termios(&ld, &raw, true);
    EXPECT_TRUE(!micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime) && !timed);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'z', &fx));
    EXPECT_TRUE(micros_tty_ldisc_read_ready(&ld, 8, &timed, &vmin, &vtime) && vmin == 4 && vtime == 2);

    /* Output OPOST|ONLCR vs raw */
    {
        const uint8_t msg[] = "a\nb\n";

        micros_tty_ldisc_output_bytes(&ld, msg, 4, buf, sizeof(buf), &in_c, &out_w);
        EXPECT_TRUE(in_c == 4 && out_w == 4 && memcmp(buf, "a\nb\n", 4) == 0);

        raw.c_oflag = MICROS_TERMIOS_OPOST | MICROS_TERMIOS_ONLCR;
        micros_tty_ldisc_set_termios(&ld, &raw, false);
        micros_tty_ldisc_output_bytes(&ld, msg, 4, buf, sizeof(buf), &in_c, &out_w);
        EXPECT_TRUE(in_c == 4 && out_w == 6 && memcmp(buf, "a\r\nb\r\n", 6) == 0);

        /* Must not split \r\n across small out_cap=2 */
        micros_tty_ldisc_output_bytes(&ld, msg, 4, buf, 2, &in_c, &out_w);
        EXPECT_TRUE(in_c == 1 && out_w == 1 && buf[0] == 'a');
    }
    return true;
}

static bool test_canonical_carriage_return(void)
{
    struct micros_tty_ldisc ld;
    struct micros_tty_ldisc_effects effects;
    uint8_t buffer[4];
    size_t bytes, entries;

    micros_tty_ldisc_init(&ld);
    struct micros_termios_wire settings = ld.termios;

    settings.c_iflag = MICROS_TERMIOS_INLCR;
    settings.c_lflag |= MICROS_TERMIOS_TOSTOP | MICROS_TERMIOS_IEXTEN;
    settings.c_cc[MICROS_TERMIOS_VEOL] = '|';
    micros_tty_ldisc_set_termios(&ld, &settings, false);
    EXPECT_TRUE((ld.termios.c_lflag & MICROS_TERMIOS_TOSTOP) != 0);
    EXPECT_TRUE((ld.termios.c_lflag & MICROS_TERMIOS_IEXTEN) == 0);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '\n', &effects));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '\r', &effects));
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '|', &effects));
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buffer, sizeof(buffer), &bytes, &entries));
    EXPECT_TRUE(bytes == 3 && entries == 3 && memcmp(buffer, "\r\r|", bytes) == 0);
    return true;
}

static bool test_randomized_ldisc_model(void)
{
    struct micros_tty_ldisc ld;
    struct micros_tty_ldisc_effects fx;
    uint8_t buf[64];
    uint64_t seed = UINT64_C(0x5454594c44495343);
    uint64_t rng = seed;

    micros_tty_ldisc_init(&ld);
    for (size_t step = 0; step < 2000; ++step) {
        unsigned int op;

        rng = rng * UINT64_C(6364136223846793005) + UINT64_C(1442695040888963407);
        op = (unsigned int)((rng >> 32) % 10U);
        if (op < 6U) {
            static const uint8_t interesting[] = {
                'a', 'b', '\r', '\n', '\b', 0x7f, 0x03, 0x04, 0x15, 0x1a, 0x1c, 0x00, 0x80
            };
            uint8_t byte = interesting[(rng >> 16) % sizeof(interesting)];

            EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, byte, &fx));
        } else if (op < 8U) {
            size_t req = 1U + (size_t)((rng >> 16) % 32U);

            if (micros_tty_ldisc_read_ready(&ld, req, NULL, NULL, NULL)) {
                size_t bytes = 0, entries = 0;

                EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, req, &bytes, &entries));
                micros_tty_ldisc_read_commit(&ld, entries);
            }
        } else if (op == 8U) {
            struct micros_termios_wire t = ld.termios;

            t.c_lflag ^= MICROS_TERMIOS_ICANON;
            t.c_cc[MICROS_TERMIOS_VMIN] = (uint8_t)((rng >> 16) % 5U);
            t.c_cc[MICROS_TERMIOS_VTIME] = (uint8_t)((rng >> 24) % 3U);
            micros_tty_ldisc_set_termios(&ld, &t, (rng & 1U) != 0);
        } else {
            micros_tty_ldisc_flush_input(&ld);
        }
        if (!micros_tty_ldisc_validate(&ld)) {
            fprintf(stderr, "LDISC MODEL FAIL seed=0x%" PRIx64 " step=%zu\n", seed, step);
            return false;
        }
    }
    return true;
}

static bool test_software_flow_control_and_tostop(void)
{
    struct micros_tty_ldisc ld;
    struct micros_tty_ldisc_effects fx;
    uint8_t buf[8];
    size_t bytes = 0, entries = 0;

    micros_tty_ldisc_init(&ld);
    struct micros_termios_wire t = ld.termios;

    t.c_iflag |= MICROS_TERMIOS_IXON;
    t.c_lflag |= MICROS_TERMIOS_TOSTOP;
    t.c_cc[MICROS_TERMIOS_VSTOP] = 0x13;
    t.c_cc[MICROS_TERMIOS_VSTART] = 0x11;
    micros_tty_ldisc_set_termios(&ld, &t, false);
    EXPECT_TRUE((ld.termios.c_iflag & MICROS_TERMIOS_IXON) != 0
                && (ld.termios.c_lflag & MICROS_TERMIOS_TOSTOP) != 0
                && ld.termios.c_cc[MICROS_TERMIOS_VSTOP] == 0x13
                && ld.termios.c_cc[MICROS_TERMIOS_VSTART] == 0x11
                && !ld.output_stopped
                && micros_tty_ldisc_is_immediate_control(&ld, 0x13)
                && micros_tty_ldisc_is_immediate_control(&ld, 0x11)
                && !micros_tty_ldisc_is_immediate_control(&ld, 'a'));

    /* VSTOP suspends output without echoing or queueing; repeated VSTOP is idempotent. */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x13, &fx)
                && ld.output_stopped && fx.output_flow_changed
                && fx.echo_count == 0 && ld.input_count == 0);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x13, &fx)
                && ld.output_stopped && !fx.output_flow_changed
                && fx.echo_count == 0 && ld.input_count == 0);
    /* Ordinary character without IXANY does not resume output. */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 'x', &fx)
                && ld.output_stopped && !fx.output_flow_changed
                && fx.echo_count == 1 && fx.echo[0] == 'x' && ld.input_count == 1);
    /* VSTART resumes output without echoing or queueing. */
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x11, &fx)
                && !ld.output_stopped && fx.output_flow_changed
                && fx.echo_count == 0 && ld.input_count == 1);

    /* With IXANY, any ordinary byte resumes output and is still processed normally. */
    t = ld.termios;
    t.c_iflag |= MICROS_TERMIOS_IXANY;
    micros_tty_ldisc_set_termios(&ld, &t, false);
    EXPECT_TRUE((ld.termios.c_iflag & MICROS_TERMIOS_IXANY) != 0);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, 0x13, &fx)
                && ld.output_stopped && fx.output_flow_changed);
    EXPECT_TRUE(micros_tty_ldisc_input_byte(&ld, '\n', &fx)
                && !ld.output_stopped && fx.output_flow_changed
                && fx.echo_count == 1 && fx.echo[0] == '\n');
    EXPECT_TRUE(micros_tty_ldisc_read_stage(&ld, buf, sizeof(buf), &bytes, &entries)
                && bytes == 2 && entries == 2 && memcmp(buf, "x\n", 2) == 0);
    micros_tty_ldisc_read_commit(&ld, entries);

    /* Clearing IXON treats VSTOP/VSTART as ordinary characters on stream/raw inputs. */
    t = ld.termios;
    t.c_iflag &= ~(MICROS_TERMIOS_IXON | MICROS_TERMIOS_IXANY);
    micros_tty_ldisc_set_termios(&ld, &t, false);
    EXPECT_TRUE(!micros_tty_ldisc_is_immediate_control(&ld, 0x13)
                && micros_tty_ldisc_stream_byte(&ld, 0x13, &fx)
                && !ld.output_stopped && !fx.output_flow_changed && ld.input_count == 1);
    return true;
}

int main(void)
{
    if (
        !test_canonical_editing_eof_and_signals()
        || !test_canonical_carriage_return()
        || !test_noncanonical_vmin_vtime_and_output()
        || !test_software_flow_control_and_tostop()
        || !test_randomized_ldisc_model()
    ) {
        return 1;
    }
    puts("TTY line discipline tests passed");
    return 0;
}
