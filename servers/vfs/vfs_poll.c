#include "servers/vfs/vfs_internal.h"

struct poll_masks {
    uint32_t got_in;
    uint32_t got_out;
    uint32_t got_hup;
    uint32_t got_err;
    uint32_t got_nval;
    bool watches_console_in;
};

static bool poll_query_console_in(const struct micros_vfs_io *io, bool *ready_out)
{
    struct micros_vfs_tty_request req = {
        .operation = MICROS_VFS_TTY_POLL,
        .request_id = UINT64_MAX,
    };
    struct micros_vfs_tty_response resp = {0};

    if (io == NULL || io->tty_call == NULL) {
        *ready_out = false;
        return true;
    }
    if (vfs_console_call(io, &req, &resp) != MICROS_VFS_CORE_OK
        || resp.request_id != UINT64_MAX
        || resp.result != MICROS_TTY_RESULT_OK
        || resp.transferred_count > 1) {
        return false;
    }
    *ready_out = resp.transferred_count != 0;
    return true;
}

static bool poll_evaluate_process(
    struct micros_vfs_state *state, size_t process_slot,
    uint32_t want_in, uint32_t want_out, uint32_t check_valid,
    const struct micros_vfs_io *io, struct poll_masks *out
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    bool console_queried = false;
    bool console_readable = false;
    bool net_queried = false;

    vfs_zero_bytes(out, sizeof(*out));
    for (uint32_t fd = 0; fd < MICROS_VFS_DESCRIPTOR_CAPACITY; ++fd) {
        uint32_t bit = UINT32_C(1) << fd;

        if ((check_valid & bit) == 0) {
            continue;
        }
        uint16_t ref = proc->descriptors[fd];

        if (ref == 0) {
            out->got_nval |= bit;
            continue;
        }
        const struct micros_vfs_open_file *file = &state->open_files[ref - 1];

        switch ((enum micros_vfs_object_kind)file->kind) {
        case MICROS_VFS_OBJECT_RAMFS:
            if ((want_in & bit) != 0) {
                out->got_in |= bit;
            }
            if ((want_out & bit) != 0) {
                out->got_out |= bit;
            }
            break;
        case MICROS_VFS_OBJECT_PIPE: {
            const struct micros_vfs_pipe *pipe = &state->pipes[file->pipe - 1];

            if ((file->access & MICROS_VFS_ACCESS_READ) != 0) {
                if (pipe->count != 0 && (want_in & bit) != 0) {
                    out->got_in |= bit;
                }
                if (pipe->writer_count == 0) {
                    out->got_hup |= bit;
                }
            }
            if ((file->access & MICROS_VFS_ACCESS_WRITE) != 0) {
                if (pipe->reader_count == 0) {
                    out->got_err |= bit;
                } else if (pipe->count < MICROS_VFS_PIPE_BUF && (want_out & bit) != 0) {
                    out->got_out |= bit;
                }
            }
            break;
        }
        case MICROS_VFS_OBJECT_PTY_MASTER: {
            const struct micros_vfs_pty *pty = &state->ptys[file->pty - 1];
            bool hung_up = pty->slave_closed && pty->slave_refs == 0;

            if (!pty->line.output_stopped && pty->output_count != 0 && (want_in & bit) != 0) {
                out->got_in |= bit;
            }
            if (hung_up) {
                out->got_hup |= bit;
            } else if (pty->line.input_count < MICROS_TTY_LDISC_INPUT_CAPACITY
                       && (want_out & bit) != 0) {
                out->got_out |= bit;
            }
            break;
        }
        case MICROS_VFS_OBJECT_PTY_SLAVE: {
            const struct micros_vfs_pty *pty = &state->ptys[file->pty - 1];

            if (!pty->master_open) {
                out->got_hup |= bit;
                if ((want_in & bit) != 0
                    && ((pty->line.termios.c_lflag & MICROS_TERMIOS_ICANON) != 0
                        ? pty->line.completed_line_count != 0
                        : pty->line.input_count != 0)) {
                    out->got_in |= bit;
                }
                break;
            }
            if ((want_in & bit) != 0
                && micros_tty_ldisc_read_ready(&pty->line, 1, NULL, NULL, NULL)) {
                out->got_in |= bit;
            }
            if ((want_out & bit) != 0 && pty->output_count < MICROS_VFS_PTY_OUTPUT_CAPACITY) {
                out->got_out |= bit;
            }
            break;
        }
        case MICROS_VFS_OBJECT_CONSOLE:
            if ((file->access & MICROS_VFS_ACCESS_WRITE) != 0 && (want_out & bit) != 0) {
                out->got_out |= bit;
            }
            if ((file->access & MICROS_VFS_ACCESS_READ) != 0 && (want_in & bit) != 0) {
                out->watches_console_in = true;
                if (!console_queried) {
                    if (!poll_query_console_in(io, &console_readable)) {
                        return false;
                    }
                    console_queried = true;
                }
                if (console_readable) {
                    out->got_in |= bit;
                }
            }
            break;
        case MICROS_VFS_OBJECT_SOCKET: {
            bool gi = false;
            bool go = false;
            bool gh = false;
            bool ge = false;

            if (!net_queried && state->sockets[file->socket - 1].net_handle != 0U) {
                vfs_net_refresh_poll_masks(state, io);
                net_queried = true;
            }
            vfs_socket_poll_masks(
                state, file->socket, (want_in & bit) != 0, (want_out & bit) != 0,
                &gi, &go, &gh, &ge
            );
            if (gi) {
                out->got_in |= bit;
            }
            if (go) {
                out->got_out |= bit;
            }
            if (gh) {
                out->got_hup |= bit;
            }
            if (ge) {
                out->got_err |= bit;
            }
            break;
        }
        case MICROS_VFS_OBJECT_CHARDEV:
            if ((file->access & MICROS_VFS_ACCESS_READ) != 0 && (want_in & bit) != 0) {
                out->got_in |= bit;
            }
            if ((file->access & MICROS_VFS_ACCESS_WRITE) != 0 && (want_out & bit) != 0) {
                out->got_out |= bit;
            }
            break;
        case MICROS_VFS_OBJECT_VIRTUAL:
            if ((want_in & bit) != 0) {
                out->got_in |= bit;
            }
            break;
        case MICROS_VFS_OBJECT_NONE:
            return false;
        }
    }
    return true;
}

static bool poll_masks_ready(const struct poll_masks *m)
{
    return (m->got_in | m->got_out | m->got_hup | m->got_err | m->got_nval) != 0;
}

static uint64_t poll_pack_position(const struct poll_masks *m)
{
    return (uint64_t)m->got_in | ((uint64_t)m->got_out << 32);
}

static uint64_t poll_pack_count(const struct poll_masks *m)
{
    return (uint64_t)m->got_hup | ((uint64_t)m->got_err << 32);
}

enum micros_vfs_core_error vfs_poll_handle(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t want_in = request->command;
    uint32_t want_out = request->argument;
    uint32_t check_valid = request->count;
    struct poll_masks masks;

    if (request->descriptor != 0 || request->target_descriptor != 0
        || request->grant != 0 || request->grant_offset != 0 || request->seek_offset != 0
        || request->lock_length != 0 || request->path_length != 0 || request->open_flags != 0
        || request->mode != 0
        || (request->flags & ~MICROS_VFS_POLL_BLOCK) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (((want_in | want_out) & ~check_valid) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_MALFORMED, action);
        return MICROS_VFS_CORE_OK;
    }
    if (check_valid == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        return MICROS_VFS_CORE_OK;
    }
    if (!poll_evaluate_process(state, process_slot, want_in, want_out, check_valid, io, &masks)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    if (poll_masks_ready(&masks) || (request->flags & MICROS_VFS_POLL_BLOCK) == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
        action->position = poll_pack_position(&masks);
        action->transferred_count = poll_pack_count(&masks);
        action->mode = masks.got_nval;
        return MICROS_VFS_CORE_OK;
    }
    if (masks.watches_console_in) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
        return MICROS_VFS_CORE_OK;
    }
    if (state->pending.endpoint == request->source) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_BUSY, action);
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->reply_application == NULL
        || proc->waiter_kind != MICROS_VFS_WAITER_NONE
        || state->poll_waiter_count >= MICROS_VFS_PROCESS_CAPACITY) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    state->waiters[process_slot].poll = (struct micros_vfs_poll_waiter){
        .reply_token = request->reply_token,
        .endpoint = request->source,
        .want_in = want_in,
        .want_out = want_out,
        .check_valid = check_valid,
    };
    proc->waiter_kind = MICROS_VFS_WAITER_POLL;
    ++state->poll_waiter_count;
    vfs_zero_bytes(action, sizeof(*action));
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_poll_wake(
    struct micros_vfs_state *state, const struct micros_vfs_io *io
)
{
    if (state->poll_waiter_count == 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (io == NULL || io->reply_application == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    for (size_t p = 0; p < MICROS_VFS_PROCESS_CAPACITY && state->poll_waiter_count != 0; ++p) {
        if (state->processes[p].state != MICROS_VFS_PROCESS_ACTIVE
            || state->processes[p].waiter_kind != MICROS_VFS_WAITER_POLL) {
            continue;
        }
        struct micros_vfs_poll_waiter w = state->waiters[p].poll;
        struct poll_masks masks;

        if (!poll_evaluate_process(state, p, w.want_in, w.want_out, w.check_valid, NULL, &masks)) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        if (!poll_masks_ready(&masks)) {
            continue;
        }
        struct micros_vfs_result_action reply = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_POLL,
            .reply_token = w.reply_token,
            .result = MICROS_VFS_RESULT_OK,
            .mode = masks.got_nval,
            .transferred_count = poll_pack_count(&masks),
            .position = poll_pack_position(&masks),
        };

        vfs_zero_bytes(&state->waiters[p], sizeof(state->waiters[p]));
        state->processes[p].waiter_kind = MICROS_VFS_WAITER_NONE;
        --state->poll_waiter_count;
        if (io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_poll_cancel_waiter(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_io *io,
    bool notify_interrupted
)
{
    if (state->processes[process_slot].waiter_kind != MICROS_VFS_WAITER_POLL) {
        return MICROS_VFS_CORE_OK;
    }
    if (state->poll_waiter_count == 0) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_poll_waiter w = state->waiters[process_slot].poll;

    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->processes[process_slot].waiter_kind = MICROS_VFS_WAITER_NONE;
    --state->poll_waiter_count;
    if (notify_interrupted) {
        struct micros_vfs_result_action reply = {
            .active = true,
            .request_type = MICROS_VFS_MESSAGE_POLL,
            .reply_token = w.reply_token,
            .result = MICROS_VFS_RESULT_INTERRUPTED,
        };

        if (io == NULL || io->reply_application == NULL
            || io->reply_application(io->context, &reply) != MICROS_VFS_BACKEND_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
    }
    return MICROS_VFS_CORE_OK;
}

bool vfs_poll_state_is_valid(const struct micros_vfs_state *state)
{
    size_t count = 0;

    for (size_t p = 0; p < MICROS_VFS_PROCESS_CAPACITY; ++p) {
        const struct micros_vfs_process_record *proc = &state->processes[p];

        if (proc->state != MICROS_VFS_PROCESS_ACTIVE || proc->waiter_kind != MICROS_VFS_WAITER_POLL) {
            continue;
        }
        const struct micros_vfs_poll_waiter *w = &state->waiters[p].poll;

        if (w->reply_token == 0 || w->endpoint != proc->endpoint
            || state->pending.endpoint == proc->endpoint
            || w->check_valid == 0
            || ((w->want_in | w->want_out) & ~w->check_valid) != 0
            || !vfs_bytes_are_zero(w->reserved1, sizeof(w->reserved1))) {
            return false;
        }
        ++count;
    }
    return count == state->poll_waiter_count;
}
