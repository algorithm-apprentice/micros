#include "lib/tty/tty_ldisc.h"

#include "micros/tty.h"

static void ld_zero(void *dst, size_t len)
{
    uint8_t *p = (uint8_t *)dst;

    for (size_t i = 0; i < len; ++i) {
        p[i] = 0;
    }
}

static size_t ld_idx(const struct micros_tty_ldisc *ld, size_t offset)
{
    return ((size_t)ld->input_head + offset) % MICROS_TTY_LDISC_INPUT_CAPACITY;
}

static bool ld_is_canon(const struct micros_tty_ldisc *ld)
{
    return (ld->termios.c_lflag & MICROS_TERMIOS_ICANON) != 0;
}

static uint32_t supported_flags(uint32_t old, uint32_t requested, uint32_t mask)
{
    return (old & ~mask) | (requested & mask);
}

static void ld_recompute_lines(struct micros_tty_ldisc *ld)
{
    uint16_t completed = 0;
    uint16_t current = 0;

    for (uint16_t i = 0; i < ld->input_count; ++i) {
        const struct micros_tty_ldisc_entry *e = &ld->input[ld_idx(ld, i)];

        if ((e->flags & (MICROS_TTY_LDISC_FLAG_EOL | MICROS_TTY_LDISC_FLAG_EOF)) != 0) {
            ++completed;
            current = 0;
        } else {
            ++current;
        }
    }
    ld->completed_line_count = completed;
    ld->current_line_length = current;
}

void micros_tty_termios_init_default(struct micros_termios_wire *t)
{
    if (t == NULL) {
        return;
    }
    ld_zero(t, sizeof(*t));
    t->c_iflag = MICROS_TERMIOS_ICRNL;
    t->c_oflag = MICROS_TERMIOS_DEFAULT_OFLAG;
    t->c_cflag = MICROS_TERMIOS_CS8 | MICROS_TERMIOS_CREAD | MICROS_TERMIOS_CLOCAL;
    t->c_lflag = MICROS_TERMIOS_ISIG
        | MICROS_TERMIOS_ICANON
        | MICROS_TERMIOS_ECHO
        | MICROS_TERMIOS_ECHOE
        | MICROS_TERMIOS_ECHOK;
    t->c_ispeed = MICROS_TERMIOS_B38400;
    t->c_ospeed = MICROS_TERMIOS_B38400;
    t->c_cc[MICROS_TERMIOS_VEOF] = 0x04U;   /* Ctrl-D */
    t->c_cc[MICROS_TERMIOS_VEOL] = MICROS_TERMIOS_VDISABLE;
    t->c_cc[MICROS_TERMIOS_VERASE] = 0x7fU; /* DEL */
    t->c_cc[MICROS_TERMIOS_VINTR] = 0x03U;  /* Ctrl-C */
    t->c_cc[MICROS_TERMIOS_VKILL] = 0x15U;  /* Ctrl-U */
    t->c_cc[MICROS_TERMIOS_VMIN] = 1U;
    t->c_cc[MICROS_TERMIOS_VQUIT] = 0x1cU;  /* Ctrl-\ */
    t->c_cc[MICROS_TERMIOS_VSTART] = 0x11U; /* Ctrl-Q */
    t->c_cc[MICROS_TERMIOS_VSTOP] = 0x13U;  /* Ctrl-S */
    t->c_cc[MICROS_TERMIOS_VSUSP] = 0x1aU;  /* Ctrl-Z */
    t->c_cc[MICROS_TERMIOS_VTIME] = 0U;
}

void micros_tty_winsize_init_default(struct micros_winsize_wire *ws)
{
    if (ws == NULL) {
        return;
    }
    ws->ws_row = 24U;
    ws->ws_col = 80U;
    ws->ws_xpixel = 0U;
    ws->ws_ypixel = 0U;
}

void micros_tty_ldisc_init(struct micros_tty_ldisc *ld)
{
    if (ld == NULL) {
        return;
    }
    ld_zero(ld, sizeof(*ld));
    micros_tty_termios_init_default(&ld->termios);
    micros_tty_winsize_init_default(&ld->winsize);
}

bool micros_tty_ldisc_validate_metadata(const struct micros_tty_ldisc *ld)
{
    return ld != NULL
        && ld->input_head < MICROS_TTY_LDISC_INPUT_CAPACITY
        && ld->input_count <= MICROS_TTY_LDISC_INPUT_CAPACITY
        && ld->current_line_length <= ld->input_count
        && ld->completed_line_count <= ld->input_count - ld->current_line_length
        && (ld->completed_line_count == 0 ? ld->current_line_length == ld->input_count : ld_is_canon(ld));
}

bool micros_tty_ldisc_validate(const struct micros_tty_ldisc *ld)
{
    uint16_t completed = 0;
    uint16_t current = 0;

    if (!micros_tty_ldisc_validate_metadata(ld)) {
        return false;
    }
    for (uint16_t i = 0; i < ld->input_count; ++i) {
        const struct micros_tty_ldisc_entry *e = &ld->input[ld_idx(ld, i)];

        if ((e->flags != 0 && !ld_is_canon(ld))
            || (e->flags != 0 && e->flags != MICROS_TTY_LDISC_FLAG_EOL
                && (e->flags != MICROS_TTY_LDISC_FLAG_EOF || e->byte != 0))) {
            return false;
        }
        if ((e->flags & (MICROS_TTY_LDISC_FLAG_EOL | MICROS_TTY_LDISC_FLAG_EOF)) != 0) {
            ++completed;
            current = 0;
        } else {
            ++current;
        }
    }
    return completed == ld->completed_line_count && current == ld->current_line_length;
}

void micros_tty_ldisc_flush_input(struct micros_tty_ldisc *ld)
{
    if (ld == NULL) {
        return;
    }
    ld_zero(ld->input, sizeof(ld->input));
    ld->input_head = 0;
    ld->input_count = 0;
    ld->current_line_length = 0;
    ld->completed_line_count = 0;
}

void micros_tty_ldisc_set_termios(
    struct micros_tty_ldisc *ld,
    const struct micros_termios_wire *t,
    bool flush_input
)
{
    bool was_canon;
    bool now_canon;

    if (ld == NULL || t == NULL) {
        return;
    }
    was_canon = ld_is_canon(ld);
    ld->termios.c_iflag = supported_flags(ld->termios.c_iflag, t->c_iflag,
        MICROS_TERMIOS_ISTRIP | MICROS_TERMIOS_IGNCR | MICROS_TERMIOS_ICRNL | MICROS_TERMIOS_INLCR
        | MICROS_TERMIOS_IXON | MICROS_TERMIOS_IXANY);
    ld->termios.c_oflag = supported_flags(ld->termios.c_oflag, t->c_oflag,
        MICROS_TERMIOS_OPOST | MICROS_TERMIOS_ONLCR | MICROS_TERMIOS_OCRNL);
    ld->termios.c_lflag = supported_flags(ld->termios.c_lflag, t->c_lflag,
        MICROS_TERMIOS_ISIG | MICROS_TERMIOS_ICANON | MICROS_TERMIOS_ECHO | MICROS_TERMIOS_ECHOE
        | MICROS_TERMIOS_ECHOK | MICROS_TERMIOS_ECHONL | MICROS_TERMIOS_NOFLSH | MICROS_TERMIOS_TOSTOP);
    ld->termios.c_ispeed = t->c_ispeed;
    ld->termios.c_ospeed = t->c_ospeed;
    for (size_t i = MICROS_TERMIOS_VEOF; i <= MICROS_TERMIOS_VTIME; ++i) {
        ld->termios.c_cc[i] = t->c_cc[i];
    }
    now_canon = ld_is_canon(ld);
    if (flush_input) {
        micros_tty_ldisc_flush_input(ld);
    } else if (was_canon != now_canon) {
        /* Clear EOF markers when leaving canonical mode so raw reads don't stall on zero-byte markers. */
        if (!now_canon) {
            uint16_t write_pos = 0;

            for (uint16_t i = 0; i < ld->input_count; ++i) {
                struct micros_tty_ldisc_entry e = ld->input[ld_idx(ld, i)];

                if ((e.flags & MICROS_TTY_LDISC_FLAG_EOF) != 0) {
                    continue;
                }
                e.flags = 0;
                ld->input[ld_idx(ld, write_pos++)] = e;
            }
            ld->input_count = write_pos;
        } else {
            /* Entering canonical mode: mark any existing '\n' or VEOL as EOL delimiters. */
            uint8_t veol = ld->termios.c_cc[MICROS_TERMIOS_VEOL];

            for (uint16_t i = 0; i < ld->input_count; ++i) {
                struct micros_tty_ldisc_entry *e = &ld->input[ld_idx(ld, i)];

                if (e->byte == '\n' || (veol != MICROS_TERMIOS_VDISABLE && e->byte == veol)) {
                    e->flags = MICROS_TTY_LDISC_FLAG_EOL;
                } else {
                    e->flags = 0;
                }
            }
        }
        ld_recompute_lines(ld);
    }
}

static bool ld_cc_matches(const struct micros_tty_ldisc *ld, size_t idx, uint8_t byte)
{
    uint8_t cc = ld->termios.c_cc[idx];

    return cc != MICROS_TERMIOS_VDISABLE && byte == cc;
}

static bool ld_translate_byte(uint32_t iflag, uint8_t *byte)
{
    if ((iflag & MICROS_TERMIOS_ISTRIP) != 0) {
        *byte &= 0x7fU;
    }
    if (*byte == '\r') {
        if ((iflag & MICROS_TERMIOS_IGNCR) != 0) {
            return false;
        }
        if ((iflag & MICROS_TERMIOS_ICRNL) != 0) {
            *byte = '\n';
        }
    } else if (*byte == '\n' && (iflag & MICROS_TERMIOS_INLCR) != 0) {
        *byte = '\r';
    }
    return true;
}

static uint8_t ld_signal(const struct micros_tty_ldisc *ld, uint8_t byte)
{
    if ((ld->termios.c_lflag & MICROS_TERMIOS_ISIG) != 0) {
        if (ld_cc_matches(ld, MICROS_TERMIOS_VINTR, byte)) {
            return MICROS_TTY_EVENT_SIGINT;
        }
        if (ld_cc_matches(ld, MICROS_TERMIOS_VQUIT, byte)) {
            return MICROS_TTY_EVENT_SIGQUIT;
        }
        if (ld_cc_matches(ld, MICROS_TERMIOS_VSUSP, byte)) {
            return MICROS_TTY_EVENT_SIGTSTP;
        }
    }
    return 0;
}

uint8_t micros_tty_ldisc_signal_character(const struct micros_tty_ldisc *ld, uint8_t byte)
{
    return ld_translate_byte(ld->termios.c_iflag, &byte) ? ld_signal(ld, byte) : 0;
}

bool micros_tty_ldisc_is_immediate_control(const struct micros_tty_ldisc *ld, uint8_t byte)
{
    if (!ld_translate_byte(ld->termios.c_iflag, &byte)) {
        return false;
    }
    if ((ld->termios.c_iflag & MICROS_TERMIOS_IXON) != 0
        && (ld_cc_matches(ld, MICROS_TERMIOS_VSTOP, byte)
            || ld_cc_matches(ld, MICROS_TERMIOS_VSTART, byte))) {
        return true;
    }
    return ld_signal(ld, byte) != 0;
}

static bool ld_push_entry(
    struct micros_tty_ldisc *ld,
    uint8_t byte,
    uint8_t flags,
    struct micros_tty_ldisc_effects *effects,
    bool stream
)
{
    size_t tail;

    if (stream && ld_is_canon(ld) && ld->current_line_length >= MICROS_TTY_LDISC_INPUT_CAPACITY - 1) {
        if (flags == 0) {
            /* Discard excess input up to the delimiter of an overlong line. */
            return false;
        }
        if (ld->current_line_length == MICROS_TTY_LDISC_INPUT_CAPACITY) {
            /* A switch from raw mode can leave a completely full unfinished line. */
            --ld->current_line_length;
            --ld->input_count;
        }
    }
    if (ld->input_count >= MICROS_TTY_LDISC_INPUT_CAPACITY) {
        effects->input_dropped = true;
        return false;
    }
    tail = ld_idx(ld, ld->input_count);
    ld->input[tail].byte = byte;
    ld->input[tail].flags = flags;
    ++ld->input_count;
    if ((flags & (MICROS_TTY_LDISC_FLAG_EOL | MICROS_TTY_LDISC_FLAG_EOF)) != 0) {
        ++ld->completed_line_count;
        ld->current_line_length = 0;
    } else {
        ++ld->current_line_length;
    }
    return true;
}

static bool ld_erase(struct micros_tty_ldisc *ld, uint16_t count)
{
    size_t new_count = ld->input_count - count;

    for (size_t i = new_count; i < ld->input_count; ++i) {
        if (ld->input[ld_idx(ld, i)].flags != 0) {
            return false;
        }
    }
    for (size_t i = new_count; i < ld->input_count; ++i) {
        ld->input[ld_idx(ld, i)] = (struct micros_tty_ldisc_entry){0};
    }
    ld->input_count = (uint16_t)new_count;
    ld->current_line_length -= count;
    return true;
}

static bool ld_input_byte(
    struct micros_tty_ldisc *ld,
    uint8_t byte,
    struct micros_tty_ldisc_effects *effects,
    bool stream
)
{
    uint32_t iflag;
    uint32_t lflag;
    bool echo;

    if (!micros_tty_ldisc_validate_metadata(ld) || effects == NULL) {
        return false;
    }
    ld_zero(effects, sizeof(*effects));
    iflag = ld->termios.c_iflag;
    lflag = ld->termios.c_lflag;
    echo = (lflag & MICROS_TERMIOS_ECHO) != 0;

    if (!ld_translate_byte(iflag, &byte)) {
        return true;
    }

    /* Software output flow control (IXON/IXANY), checked before ISIG per MINIX baseline. */
    if ((iflag & MICROS_TERMIOS_IXON) != 0) {
        if (ld_cc_matches(ld, MICROS_TERMIOS_VSTOP, byte)) {
            if (!ld->output_stopped) {
                ld->output_stopped = true;
                effects->output_flow_changed = true;
            }
            return true;
        }
        if (ld_cc_matches(ld, MICROS_TERMIOS_VSTART, byte)) {
            if (ld->output_stopped) {
                ld->output_stopped = false;
                effects->output_flow_changed = true;
            }
            return true;
        }
        if (ld->output_stopped && (iflag & MICROS_TERMIOS_IXANY) != 0) {
            ld->output_stopped = false;
            effects->output_flow_changed = true;
        }
    }

    /* ISIG signal characters (active in both canonical and noncanonical modes if ISIG is set). */
    uint8_t sig = ld_signal(ld, byte);
    if (sig != 0) {
        if ((lflag & MICROS_TERMIOS_NOFLSH) == 0) {
            if (stream) {
                micros_tty_ldisc_flush_input(ld);
            } else if (!ld_erase(ld, ld->current_line_length)) {
                return false;
            }
        }
        effects->signal_event = sig;
        if (echo) {
            if (byte < 0x20U || byte == 0x7fU) {
                effects->echo[0] = '^';
                effects->echo[1] = byte ^ 0x40U;
                effects->echo_count = 2;
            } else {
                effects->echo[effects->echo_count++] = byte;
            }
            effects->echo[effects->echo_count++] = '\n';
        }
        return true;
    }

    if ((lflag & MICROS_TERMIOS_ICANON) == 0) {
        /* Noncanonical / raw mode: queue every byte immediately. */
        if (ld_push_entry(ld, byte, 0, effects, stream) && echo) {
            effects->echo[0] = byte;
            effects->echo_count = 1;
        }
        return true;
    }

    /* Canonical mode line editing */
    if (
        ld_cc_matches(ld, MICROS_TERMIOS_VERASE, byte)
        || (ld->termios.c_cc[MICROS_TERMIOS_VERASE] == 0x7fU && byte == '\b')
    ) {
        if (ld->current_line_length != 0) {
            if (!ld_erase(ld, 1)) {
                return false;
            }
            if (echo && (lflag & MICROS_TERMIOS_ECHOE) != 0) {
                effects->echo[0] = '\b';
                effects->echo[1] = ' ';
                effects->echo[2] = '\b';
                effects->echo_count = 3;
            } else if (echo) {
                effects->echo[0] = byte;
                effects->echo_count = 1;
            }
        }
        return true;
    }

    if (ld_cc_matches(ld, MICROS_TERMIOS_VKILL, byte)) {
        if (ld->current_line_length != 0) {
            if (!ld_erase(ld, ld->current_line_length)) {
                return false;
            }
            if (echo && (lflag & MICROS_TERMIOS_ECHOK) != 0) {
                effects->echo[0] = '\n';
                effects->echo_count = 1;
            }
        }
        return true;
    }

    if (ld_cc_matches(ld, MICROS_TERMIOS_VEOF, byte)) {
        /* Mark EOF delimiter (zero data bytes yielded if at start of line, or flushes line). */
        ld_push_entry(ld, 0, MICROS_TTY_LDISC_FLAG_EOF, effects, stream);
        return true;
    }

    if (byte == '\n' || ld_cc_matches(ld, MICROS_TERMIOS_VEOL, byte)) {
        if (ld_push_entry(ld, byte, MICROS_TTY_LDISC_FLAG_EOL, effects, stream)
            && (echo || (byte == '\n' && (lflag & MICROS_TERMIOS_ECHONL) != 0))) {
            effects->echo[0] = byte;
            effects->echo_count = 1;
        }
        return true;
    }

    /* PTYs pass ordinary bytes; preserve the legacy UART console filter. */
    if (stream || byte == '\t' || byte == '\r' || byte >= 0x20U) {
        if (ld_push_entry(ld, byte, 0, effects, stream) && echo) {
            effects->echo[0] = byte;
            effects->echo_count = 1;
        }
    }
    return true;
}

bool micros_tty_ldisc_input_byte(
    struct micros_tty_ldisc *ld, uint8_t byte, struct micros_tty_ldisc_effects *effects
)
{
    return ld_input_byte(ld, byte, effects, false);
}

bool micros_tty_ldisc_stream_byte(
    struct micros_tty_ldisc *ld, uint8_t byte, struct micros_tty_ldisc_effects *effects
)
{
    return ld_input_byte(ld, byte, effects, true);
}

bool micros_tty_ldisc_read_ready(
    const struct micros_tty_ldisc *ld,
    size_t requested,
    bool *timed_wait_out,
    uint8_t *vmin_out,
    uint8_t *vtime_out
)
{
    uint8_t vmin;
    uint8_t vtime;
    size_t target;

    if (timed_wait_out != NULL) *timed_wait_out = false;
    if (vmin_out != NULL) *vmin_out = 0;
    if (vtime_out != NULL) *vtime_out = 0;
    if (ld == NULL) {
        return false;
    }
    if (requested == 0) {
        return true;
    }
    if (ld_is_canon(ld)) {
        return ld->completed_line_count != 0;
    }
    vmin = ld->termios.c_cc[MICROS_TERMIOS_VMIN];
    vtime = ld->termios.c_cc[MICROS_TERMIOS_VTIME];
    if (vmin_out != NULL) *vmin_out = vmin;
    if (vtime_out != NULL) *vtime_out = vtime;

    if (vmin == 0 && vtime == 0) {
        return true;
    }
    if (vmin == 0 && vtime > 0) {
        if (ld->input_count > 0) {
            return true;
        }
        if (timed_wait_out != NULL) {
            *timed_wait_out = true;
        }
        return false;
    }
    /* vmin > 0 */
    target = requested < (size_t)vmin ? requested : (size_t)vmin;
    if (vtime == 0) {
        return ld->input_count >= target;
    }
    /* vmin > 0 && vtime > 0: block until >= 1 byte, then caller may run inter-byte timer if < target */
    return ld->input_count >= 1U;
}

bool micros_tty_ldisc_read_stage(
    const struct micros_tty_ldisc *ld,
    uint8_t *out,
    size_t requested,
    size_t *staged_bytes_out,
    size_t *consume_entries_out
)
{
    size_t bytes = 0;
    size_t entries = 0;

    if (!micros_tty_ldisc_validate_metadata(ld) || staged_bytes_out == NULL || consume_entries_out == NULL) {
        return false;
    }
    if (requested > 0 && out == NULL) {
        return false;
    }
    if (requested != 0 && ld_is_canon(ld)) {
        bool delimiter = false;

        if (ld->completed_line_count == 0) {
            return false;
        }
        while (entries < ld->input_count) {
            const struct micros_tty_ldisc_entry *e = &ld->input[ld_idx(ld, entries)];

            if (bytes == requested && e->flags != MICROS_TTY_LDISC_FLAG_EOF) {
                break;
            }
            if (e->flags != 0 && e->flags != MICROS_TTY_LDISC_FLAG_EOL
                && (e->flags != MICROS_TTY_LDISC_FLAG_EOF || e->byte != 0)) {
                return false;
            }
            ++entries;
            if ((e->flags & MICROS_TTY_LDISC_FLAG_EOF) != 0) {
                delimiter = true;
                break;
            }
            ++bytes;
            if ((e->flags & MICROS_TTY_LDISC_FLAG_EOL) != 0) {
                delimiter = true;
                break;
            }
        }
        size_t remaining = ld->input_count - entries;
        size_t completed = ld->completed_line_count - (delimiter ? 1U : 0U);

        if (remaining < ld->current_line_length
            || completed > remaining - ld->current_line_length
            || (completed == 0 && remaining != ld->current_line_length)) {
            return false;
        }
    } else {
        bytes = requested < ld->input_count ? requested : ld->input_count;
        entries = bytes;
        for (size_t i = 0; i < bytes; ++i) {
            if (ld->input[ld_idx(ld, i)].flags != 0) {
                return false;
            }
        }
    }
    for (size_t i = 0; i < bytes; ++i) {
        out[i] = ld->input[ld_idx(ld, i)].byte;
    }
    *staged_bytes_out = bytes;
    *consume_entries_out = entries;
    return true;
}

void micros_tty_ldisc_read_commit(
    struct micros_tty_ldisc *ld,
    size_t consume_entries
)
{
    if (ld == NULL || consume_entries == 0) {
        return;
    }
    if (consume_entries > ld->input_count) {
        consume_entries = ld->input_count;
    }
    for (size_t i = 0; i < consume_entries; ++i) {
        size_t pos = ld_idx(ld, 0);
        uint8_t flags = ld->input[pos].flags;

        ld->input[pos].byte = 0;
        ld->input[pos].flags = 0;
        ld->input_head = (uint16_t)((ld->input_head + 1U) % MICROS_TTY_LDISC_INPUT_CAPACITY);
        --ld->input_count;
        if ((flags & (MICROS_TTY_LDISC_FLAG_EOL | MICROS_TTY_LDISC_FLAG_EOF)) != 0) {
            if (ld->completed_line_count > 0) {
                --ld->completed_line_count;
            }
        }
    }
    if (ld->input_count == 0) {
        ld->current_line_length = 0;
        ld->completed_line_count = 0;
    } else if (ld->completed_line_count == 0) {
        ld->current_line_length = ld->input_count;
    }
}

void micros_tty_ldisc_output_bytes(
    const struct micros_tty_ldisc *ld,
    const uint8_t *in,
    size_t in_len,
    uint8_t *out,
    size_t out_cap,
    size_t *in_consumed_out,
    size_t *out_written_out
)
{
    size_t consumed = 0;
    size_t written = 0;
    bool opost = ld != NULL && (ld->termios.c_oflag & MICROS_TERMIOS_OPOST) != 0;
    bool onlcr = opost && (ld->termios.c_oflag & MICROS_TERMIOS_ONLCR) != 0;
    bool ocrnl = opost && (ld->termios.c_oflag & MICROS_TERMIOS_OCRNL) != 0;

    while (consumed < in_len && written < out_cap) {
        uint8_t ch = in[consumed];

        if (ch == '\n' && onlcr) {
            if (written + 2U > out_cap) {
                break;
            }
            out[written++] = '\r';
            out[written++] = '\n';
            ++consumed;
        } else if (ch == '\r' && ocrnl) {
            out[written++] = '\n';
            ++consumed;
        } else {
            out[written++] = ch;
            ++consumed;
        }
    }
    if (in_consumed_out != NULL) *in_consumed_out = consumed;
    if (out_written_out != NULL) *out_written_out = written;
}
