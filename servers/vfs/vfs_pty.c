#include "servers/vfs/vfs_internal.h"

enum {
    PTY_MASTER_PATH = MICROS_VFS_PTY_CAPACITY + 1,
    PTY_SLAVE_MODE = MICROS_VFS_MODE_CHAR | 0620,
    PTY_MASTER_MODE = MICROS_VFS_MODE_CHAR | 0666,
};

static bool pty_path_equals(const uint8_t *path, const char *name, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (path[i] != (uint8_t)name[i]) {
            return false;
        }
    }
    return true;
}

static uint16_t pty_path(const uint8_t *path, uint32_t length)
{
    static const char clone[] = "/dev/ptmx";
    static const char prefix[] = "/dev/pts/";

    if (path == NULL) {
        return 0;
    }
    if (length == sizeof(clone) && pty_path_equals(path, clone, sizeof(clone))) {
        return PTY_MASTER_PATH;
    }
    if (length == sizeof(prefix) + 1 && pty_path_equals(path, prefix, sizeof(prefix) - 1)
        && path[sizeof(prefix) - 1] >= '0'
        && path[sizeof(prefix) - 1] < '0' + MICROS_VFS_PTY_CAPACITY && path[sizeof(prefix)] == 0) {
        return (uint16_t)(path[sizeof(prefix) - 1] - '0' + 1);
    }
    return 0;
}

bool vfs_pty_path_is_selected(const uint8_t *path, uint32_t length)
{
    return pty_path(path, length) != 0;
}

bool vfs_ctty_path_is_selected(const uint8_t *path, uint32_t length)
{
    static const char name[] = "/dev/tty";

    return path != NULL && length == sizeof(name) && pty_path_equals(path, name, sizeof(name));
}

bool vfs_has_console(const struct micros_vfs_state *state, const struct micros_vfs_process_record *process)
{
    return process->has_ctty && state->ctty_sid != 0 && process->sid == state->ctty_sid;
}

bool vfs_is_background_tty(
    const struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];

    if (file->kind == MICROS_VFS_OBJECT_CONSOLE) {
        return vfs_has_console(state, proc) && proc->pgid != state->ctty_fg_pgid;
    }
    if (file->kind == MICROS_VFS_OBJECT_PTY_SLAVE) {
        const struct micros_vfs_pty *pair = &state->ptys[file->pty - 1];

        return pair->session != 0 && pair->session == proc->sid && proc->pgid != pair->foreground;
    }
    return false;
}

bool vfs_park_bg_job(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, bool is_ttou, const struct micros_vfs_io *io,
    enum micros_vfs_result *immediate_result
)
{
    struct micros_vfs_process_record *proc = &state->processes[process_slot];

    if (proc->waiter_kind != MICROS_VFS_WAITER_NONE || state->pending.endpoint == proc->endpoint) {
        *immediate_result = MICROS_VFS_RESULT_BUSY;
        return false;
    }
    if (io == NULL || io->notify_pm == NULL) {
        *immediate_result = MICROS_VFS_RESULT_IO;
        return false;
    }
    proc->bg_ttin_pending = true;
    proc->bg_ttin_reply_token = request->reply_token;
    proc->waiter_kind = MICROS_VFS_WAITER_BG_JOB;
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    state->waiters[process_slot].bg_job = (struct micros_vfs_bg_job){
        .grant_offset = request->grant_offset,
        .grant = request->grant,
        .count = request->count,
        .command = request->command,
        .type = request->type,
        .descriptor = (uint16_t)request->descriptor,
        .pty = file->kind == MICROS_VFS_OBJECT_PTY_SLAVE ? file->pty : 0,
        .is_ttou = is_ttou,
    };
    if (!io->notify_pm(io->context, MICROS_VFS_PM_EVENT_BG_TTIN)) {
        proc->bg_ttin_pending = false;
        proc->bg_ttin_reply_token = 0;
        proc->waiter_kind = MICROS_VFS_WAITER_NONE;
        vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
        *immediate_result = MICROS_VFS_RESULT_IO;
        return false;
    }
    *immediate_result = MICROS_VFS_RESULT_OK;
    return true;
}

bool vfs_pty_post_signal(struct micros_vfs_pty *pair, uint8_t signal_event, const struct micros_vfs_io *io)
{
    if (pair->session == 0 || signal_event == 0) {
        return true;
    }
    bool notify = pair->input_signals == 0;

    pair->input_signals |= signal_event;
    if (notify && (io == NULL || io->notify_pm == NULL || !io->notify_pm(io->context, MICROS_VFS_PM_EVENT_PTY))) {
        pair->input_signals = 0;
        return false;
    }
    return true;
}

uint16_t vfs_pty_for_session(const struct micros_vfs_state *state, uint64_t session)
{
    if (session != 0) {
        for (uint16_t i = 0; i < MICROS_VFS_PTY_CAPACITY; ++i) {
            if (state->ptys[i].session == session) {
                return (uint16_t)(i + 1);
            }
        }
    }
    return 0;
}

bool vfs_kind_is_pty(enum micros_vfs_object_kind kind)
{
    return kind == MICROS_VFS_OBJECT_PTY_MASTER || kind == MICROS_VFS_OBJECT_PTY_SLAVE;
}

static bool pty_endpoint_is_master(const struct micros_vfs_open_file *file)
{
    return file->kind == MICROS_VFS_OBJECT_PTY_MASTER;
}

static bool pty_slave_is_visible(const struct micros_vfs_pty *pair)
{
    return pair->master_open && pair->granted;
}

bool vfs_pty_file_is_valid(const struct micros_vfs_state *state, const struct micros_vfs_open_file *file)
{
    if (!vfs_reference_is_valid(file->pty, MICROS_VFS_PTY_CAPACITY)
        || file->vnode != 0 || file->position != 0
        || (file->open_flags & ~MICROS_VFS_STATUS_SETTABLE_MASK) != file->access) {
        return false;
    }
    const struct micros_vfs_pty *pair = &state->ptys[file->pty - 1];

    return pty_endpoint_is_master(file) ? pair->master_open : pair->slave_refs != 0;
}

void vfs_pty_open(
    struct micros_vfs_state *state, size_t process_slot, size_t descriptor, size_t file_slot,
    const struct micros_vfs_request *request, struct micros_vfs_result_action *action
)
{
    bool alias = vfs_ctty_path_is_selected(state->client_page, request->path_length);
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint16_t index = alias ? vfs_pty_for_session(state, proc->sid) : pty_path(state->client_page, request->path_length);
    bool master = index == PTY_MASTER_PATH;
    uint32_t flags = request->open_flags;
    uint32_t access = flags & MICROS_VFS_ACCESS_DEFINED_MASK;

    if (index == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
        return;
    }
    if (!master && !pty_slave_is_visible(&state->ptys[index - 1])) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_DIRECTORY) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_EXEC) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_EXCLUSIVE) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_EXISTS, action);
        return;
    }
    if (master) {
        for (index = 1; index <= MICROS_VFS_PTY_CAPACITY; ++index) {
            const struct micros_vfs_pty *pair = &state->ptys[index - 1];

            if (!pair->master_open && pair->slave_refs == 0 && pair->hangup_session == 0) {
                break;
            }
        }
        if (index > MICROS_VFS_PTY_CAPACITY) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_AGAIN, action);
            return;
        }
        struct micros_vfs_pty *pair = &state->ptys[index - 1];

        micros_tty_ldisc_init(&pair->line);
        pair->master_open = true;
    } else {
        struct micros_vfs_pty *pair = &state->ptys[index - 1];

        uint32_t wanted = ((access & MICROS_VFS_ACCESS_READ) != 0 ? MICROS_VFS_R_OK : 0)
            | ((access & MICROS_VFS_ACCESS_WRITE) != 0 ? MICROS_VFS_W_OK : 0);

        if (!pair->unlocked
            || (!alias && !vfs_cred_check_permission(proc, PTY_SLAVE_MODE, pair->uid, pair->gid, wanted, false))) {
            vfs_prepare_result(request, MICROS_VFS_RESULT_ACCESS, action);
            return;
        }
        ++pair->slave_refs;
        pair->slave_closed = false;
    }
    state->open_files[file_slot] = (struct micros_vfs_open_file){
        .state = MICROS_VFS_OPEN_FILE_ACTIVE, .reference_count = 1, .pty = index,
        .kind = master ? MICROS_VFS_OBJECT_PTY_MASTER : MICROS_VFS_OBJECT_PTY_SLAVE,
        .access = access, .open_flags = access | (flags & MICROS_VFS_STATUS_SETTABLE_MASK),
    };
    proc->descriptors[descriptor] = (uint16_t)(file_slot + 1);
    proc->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = master ? PTY_MASTER_MODE : PTY_SLAVE_MODE;
}

static void pty_metadata(
    const struct micros_vfs_pty *slave, uint16_t index, struct micros_vfs_result_action *action
)
{
    action->mode = slave == NULL ? PTY_MASTER_MODE : PTY_SLAVE_MODE;
    action->uid = slave == NULL ? 0 : slave->uid;
    action->gid = slave == NULL ? 0 : slave->gid;
    /* The console occupies 1 and anonymous pipes occupy 2 through capacity+1. */
    action->position = (uint64_t)index + MICROS_VFS_PIPE_CAPACITY + 1;
}

void vfs_pty_fstat(
    const struct micros_vfs_state *state, const struct micros_vfs_open_file *file,
    struct micros_vfs_result_action *action
)
{
    if (pty_endpoint_is_master(file)) {
        pty_metadata(NULL, PTY_MASTER_PATH, action);
    } else {
        pty_metadata(&state->ptys[file->pty - 1], file->pty, action);
    }
}

void vfs_pty_path_metadata(
    const struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_request *request,
    struct micros_vfs_result_action *action
)
{
    const struct micros_vfs_process_record *proc = &state->processes[process_slot];
    bool alias = vfs_ctty_path_is_selected(state->client_page, request->path_length);
    uint16_t index = alias ? vfs_pty_for_session(state, proc->sid) : pty_path(state->client_page, request->path_length);
    bool master = index == PTY_MASTER_PATH;

    if (alias && vfs_has_console(state, proc)) {
        enum micros_vfs_result result = request->type == MICROS_VFS_MESSAGE_ACCESS && (request->mode & MICROS_VFS_X_OK) != 0
            ? MICROS_VFS_RESULT_ACCESS : MICROS_VFS_RESULT_OK;

        vfs_prepare_result(request, result, action);
        if (request->type == MICROS_VFS_MESSAGE_STAT) {
            action->mode = MICROS_VFS_MODE_CHAR | 0600;
            action->position = 1;
        }
        return;
    }
    if (index == 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NO_DEVICE, action);
        return;
    }
    if (!master && !pty_slave_is_visible(&state->ptys[index - 1])) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
        return;
    }
    const struct micros_vfs_pty *pair = master ? NULL : &state->ptys[index - 1];
    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    pty_metadata(pair, index, action);
    if (request->type == MICROS_VFS_MESSAGE_ACCESS) {
        uint32_t want = request->mode & MICROS_VFS_ACCESS_MODE_MASK;
        bool real = (request->mode & MICROS_VFS_ACCESS_EACCESS) == 0;
        bool allowed = alias ? (want & MICROS_VFS_X_OK) == 0
            : vfs_cred_check_permission(proc, action->mode, action->uid, action->gid, want, real);

        if (!master && want != 0 && !pair->unlocked) {
            allowed = false;
        }
        vfs_prepare_result(request, allowed ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_ACCESS, action);
    }
}

enum micros_vfs_core_error vfs_pty_detach_session(
    struct micros_vfs_pty *pair, const struct micros_vfs_io *io, bool manager_closed
)
{
    if (pair->session == 0) {
        return MICROS_VFS_CORE_OK;
    }
    if (pair->foreground == 0 || pair->hangup_session != 0 || io == NULL || io->notify_pm == NULL) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    pair->hangup_session = pair->session;
    pair->hangup_group = manager_closed ? 0 : pair->foreground;
    uint64_t foreground = pair->foreground;

    if (pair->input_signals != 0) {
        pair->input_signal_group = foreground;
    }
    pair->session = 0;
    pair->foreground = 0;
    if (!io->notify_pm(io->context, MICROS_VFS_PM_EVENT_PTY)) {
        pair->session = pair->hangup_session;
        pair->foreground = foreground;
        pair->hangup_session = 0;
        pair->hangup_group = 0;
        pair->input_signal_group = 0;
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    return MICROS_VFS_CORE_OK;
}

static void pty_take_input_signals(struct micros_vfs_pty *pair, struct micros_vfs_control_result_action *action)
{
    if (pair->input_signals != 0) {
        action->descriptor_token = pair->session != 0 ? pair->session : pair->hangup_session;
        action->image_token = pair->session != 0 ? pair->foreground : pair->input_signal_group;
        action->signal_events = pair->input_signals;
        pair->input_signals = 0;
        pair->input_signal_group = 0;
    }
}

enum micros_vfs_core_error vfs_pty_job(
    struct micros_vfs_state *state, const struct micros_vfs_control_request *request,
    struct micros_vfs_control_result_action *action
)
{
    vfs_prepare_control_result(request, MICROS_VFS_CONTROL_RESULT_OK, action);
    if (state->phase != MICROS_VFS_PHASE_MOUNTED) {
        action->result = MICROS_VFS_CONTROL_RESULT_STATE;
        return MICROS_VFS_CORE_OK;
    }
    if (request->version != MICROS_VFS_PROTOCOL_VERSION || request->descriptor_token != 0 || request->extra != 0
        || request->parent_endpoint != 0 || request->request_grant != 0 || request->trusted_init) {
        action->result = MICROS_VFS_CONTROL_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (request->lifecycle_token == MICROS_VFS_PTY_POP_EVENT) {
        if (request->child_endpoint != 0 || request->request_size != 0 || request->semantic_pid != 0
            || request->image_token != 0) {
            action->result = MICROS_VFS_CONTROL_RESULT_MALFORMED;
            return MICROS_VFS_CORE_OK;
        }
        for (size_t i = 0; i < MICROS_VFS_PTY_CAPACITY; ++i) {
            struct micros_vfs_pty *pair = &state->ptys[i];

            if (pair->input_signals != 0) {
                pty_take_input_signals(pair, action);
                break;
            }
            if (pair->hangup_session != 0) {
                action->descriptor_token = pair->hangup_session;
                action->image_token = pair->hangup_group;
                pair->hangup_session = 0;
                pair->hangup_group = 0;
                break;
            }
        }
        return MICROS_VFS_CORE_OK;
    }
    if ((request->lifecycle_token != MICROS_VFS_PTY_ATTACH && request->lifecycle_token != MICROS_VFS_PTY_SET_FOREGROUND)
        || !vfs_endpoint_is_canonical(request->child_endpoint) || request->semantic_pid == 0 || request->image_token == 0) {
        action->result = MICROS_VFS_CONTROL_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    size_t process_slot;
    size_t file_slot;
    struct micros_vfs_open_file *file;

    if (!vfs_find_process(state, request->child_endpoint, &process_slot)) {
        action->result = MICROS_VFS_CONTROL_RESULT_STATE;
        return MICROS_VFS_CORE_OK;
    }
    if (vfs_resolve_descriptor(state, process_slot, request->request_size, &file_slot, &file) != MICROS_VFS_RESULT_OK) {
        action->result = MICROS_VFS_CONTROL_RESULT_DESCRIPTOR;
        return MICROS_VFS_CORE_OK;
    }
    if (file->kind != MICROS_VFS_OBJECT_PTY_SLAVE || !state->ptys[file->pty - 1].master_open) {
        action->result = MICROS_VFS_CONTROL_RESULT_STATE;
        return MICROS_VFS_CORE_OK;
    }
    struct micros_vfs_pty *pair = &state->ptys[file->pty - 1];
    const struct micros_vfs_process_record *process = &state->processes[process_slot];

    if (request->semantic_pid != process->sid) {
        action->result = MICROS_VFS_CONTROL_RESULT_STATE;
        return MICROS_VFS_CORE_OK;
    }
    if (request->lifecycle_token == MICROS_VFS_PTY_ATTACH) {
        if ((file->access & MICROS_VFS_ACCESS_READ) == 0 || pair->session != 0 || pair->hangup_session != 0
            || vfs_has_console(state, process)
            || vfs_pty_for_session(state, process->sid) != 0 || process->pgid != process->sid
            || request->image_token != process->pgid) {
            action->result = MICROS_VFS_CONTROL_RESULT_ACCESS;
            return MICROS_VFS_CORE_OK;
        }
        pair->session = process->sid;
    } else if (pair->session != process->sid) {
        action->result = MICROS_VFS_CONTROL_RESULT_STATE;
        return MICROS_VFS_CORE_OK;
    } else if (pair->foreground != request->image_token) {
        pty_take_input_signals(pair, action);
    }
    pair->foreground = request->image_token;
    return MICROS_VFS_CORE_OK;
}

enum micros_vfs_core_error vfs_pty_release(
    struct micros_vfs_state *state, const struct micros_vfs_open_file *file, const struct micros_vfs_io *io
)
{
    if (!vfs_pty_file_is_valid(state, file)) {
        return MICROS_VFS_CORE_ERROR_INVARIANT;
    }
    struct micros_vfs_pty *pair = &state->ptys[file->pty - 1];

    if (pty_endpoint_is_master(file)) {
        if (vfs_pty_detach_session(pair, io, true) != MICROS_VFS_CORE_OK) {
            return MICROS_VFS_CORE_ERROR_INVARIANT;
        }
        pair->master_open = false;
        pair->output_head = 0;
        pair->output_count = 0;
    } else if (--pair->slave_refs == 0) {
        pair->slave_closed = true;
        pair->tick_base = 0;
        vfs_zero_bytes(pair->input_tick_delta, sizeof(pair->input_tick_delta));
        micros_tty_ldisc_init(&pair->line);
    }
    enum micros_vfs_core_error error = vfs_pty_wake(state, file->pty, io);

    if (error == MICROS_VFS_CORE_OK && !pair->master_open && pair->slave_refs == 0) {
        size_t control_size = offsetof(struct micros_vfs_pty, master_open);

        vfs_zero_bytes((uint8_t *)pair + control_size, sizeof(*pair) - control_size);
    }
    return error;
}

static enum micros_vfs_core_error pty_ioctl_copy(
    const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    enum micros_vfs_client_direction direction, void *data, size_t size, struct micros_vfs_result_action *action
)
{
    if (request->count != size) {
        action->result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    return vfs_copy_tty_control_buffer(request, io, direction, data, size, action);
}

static enum micros_vfs_core_error pty_name(
    const struct micros_vfs_open_file *file, const struct micros_vfs_request *request,
    const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    char subsidiary[] = "/dev/pts/0";
    char manager[] = "/dev/ptmx";
    bool want_manager = pty_endpoint_is_master(file) && request->command == MICROS_VFS_TTY_IOCTL_TTYNAME;
    char *name = want_manager ? manager : subsidiary;
    size_t bytes = want_manager ? sizeof(manager) : sizeof(subsidiary);

    if (request->command == MICROS_VFS_TTY_IOCTL_PTSNAME && !pty_endpoint_is_master(file)) {
        action->result = MICROS_VFS_RESULT_MALFORMED;
        return MICROS_VFS_CORE_OK;
    }
    if (request->count < bytes) {
        action->result = MICROS_VFS_RESULT_RANGE;
        return MICROS_VFS_CORE_OK;
    }
    subsidiary[sizeof(subsidiary) - 2] = (char)('0' + file->pty - 1);
    enum micros_vfs_core_error error = vfs_copy_tty_control_buffer(
        request, io, MICROS_VFS_CLIENT_TO_APPLICATION, name, bytes, action
    );
    if (error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK) {
        action->transferred_count = bytes;
    }
    return error;
}

static bool pty_output_drained(const struct micros_vfs_pty *pair, bool master)
{
    /* Manager bytes in the line discipline have reached the slave. Only
     * a retained write has manager output still waiting to be transmitted. */
    return master ? pair->first_waiter[MICROS_VFS_PTY_MASTER_WRITE] == 0
        : pair->output_count == 0 && pair->first_waiter[MICROS_VFS_PTY_SLAVE_WRITE] == 0;
}

static void pty_flush_queues(struct micros_vfs_pty *pair, bool master, uint64_t selector)
{
    bool flush_input = selector != MICROS_TERMIOS_TCOFLUSH;
    bool flush_output = selector != MICROS_TERMIOS_TCIFLUSH;

    if (master ? flush_input : flush_output) {
        pair->output_head = pair->output_count = 0;
    }
    /* The manager has no output queue: its committed bytes are already
     * transmitted into the slave's input. A retained suffix is still in
     * the calling process's grant, not a write queued for transmission. */
    if (!master && flush_input) {
        pair->tick_base = 0;
        vfs_zero_bytes(pair->input_tick_delta, sizeof(pair->input_tick_delta));
        micros_tty_ldisc_flush_input(&pair->line);
    }
}

static enum micros_vfs_core_error pty_set_attributes(
    struct micros_vfs_pty *pair, bool master, const struct micros_vfs_request *request, const struct micros_vfs_io *io,
    struct micros_vfs_result_action *action
)
{
    struct micros_termios_wire attributes;
    enum micros_vfs_core_error error = pty_ioctl_copy(
        request, io, MICROS_VFS_CLIENT_FROM_APPLICATION, &attributes, sizeof(attributes), action
    );

    if (error != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    if (attributes.c_ispeed > MICROS_TERMIOS_B115200 || attributes.c_ospeed > MICROS_TERMIOS_B115200) {
        action->result = MICROS_VFS_RESULT_MALFORMED;
    } else if (request->command != MICROS_VFS_TTY_IOCTL_TCSETS && !pty_output_drained(pair, master)) {
        action->result = MICROS_VFS_RESULT_TRY_DRAIN;
    } else {
        bool flush = request->command == MICROS_VFS_TTY_IOCTL_TCSETSF;

        if (flush) {
            pty_flush_queues(pair, master, MICROS_TERMIOS_TCIFLUSH);
        }
        if (((pair->line.termios.c_lflag ^ attributes.c_lflag) & MICROS_TERMIOS_ICANON) != 0
            || (attributes.c_lflag & MICROS_TERMIOS_ICANON) != 0
            || attributes.c_cc[MICROS_TERMIOS_VTIME] == 0) {
            pair->tick_base = 0;
            vfs_zero_bytes(pair->input_tick_delta, sizeof(pair->input_tick_delta));
        }
        micros_tty_ldisc_set_termios(&pair->line, &attributes, false);
    }
    return MICROS_VFS_CORE_OK;
}

static enum micros_vfs_result pty_scalar_ioctl(
    struct micros_vfs_pty *pair, const struct micros_vfs_process_record *process,
    const struct micros_vfs_open_file *file, const struct micros_vfs_request *request
)
{
    switch ((enum micros_vfs_tty_ioctl_command)request->command) {
    case MICROS_VFS_TTY_IOCTL_GRANTPT:
        if (!pty_endpoint_is_master(file)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        pair->uid = process->ruid;
        pair->gid = process->egid;
        pair->granted = true;
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_TTY_IOCTL_UNLOCKPT:
        if (!pty_endpoint_is_master(file)) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        if ((file->access & MICROS_VFS_ACCESS_WRITE) == 0) {
            return MICROS_VFS_RESULT_DESCRIPTOR;
        }
        pair->unlocked = true;
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_TTY_IOCTL_TCDRAIN:
        return pty_output_drained(pair, pty_endpoint_is_master(file))
            ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_TRY_DRAIN;
    case MICROS_VFS_TTY_IOCTL_TCFLSH:
        pty_flush_queues(pair, pty_endpoint_is_master(file), request->grant_offset);
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_TTY_IOCTL_TCFLOW:
        if (request->grant_offset == MICROS_TERMIOS_TCOOFF) {
            pair->line.output_stopped = true;
        } else if (request->grant_offset == MICROS_TERMIOS_TCOON) {
            pair->line.output_stopped = false;
        }
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_TTY_IOCTL_TCSBRK:
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_TTY_IOCTL_TCGETSID:
        return !pty_endpoint_is_master(file) && pair->session != 0 && pair->session == process->sid
            ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_NOT_TTY;
    default:
        return MICROS_VFS_RESULT_NOT_SUPPORTED;
    }
}

enum micros_vfs_core_error vfs_pty_ioctl(
    struct micros_vfs_state *state, size_t process_slot, const struct micros_vfs_open_file *file,
    const struct micros_vfs_request *request, const struct micros_vfs_io *io, struct micros_vfs_result_action *action
)
{
    struct micros_vfs_pty *pair = &state->ptys[file->pty - 1];
    enum micros_vfs_core_error error = MICROS_VFS_CORE_OK;
    size_t returned = 0;
    bool wake = false;

    vfs_prepare_result(request, MICROS_VFS_RESULT_OK, action);
    switch ((enum micros_vfs_tty_ioctl_command)request->command) {
    case MICROS_VFS_TTY_IOCTL_TTYNAME:
    case MICROS_VFS_TTY_IOCTL_PTSNAME:
        return pty_name(file, request, io, action);
    case MICROS_VFS_TTY_IOCTL_TCGETS:
        returned = sizeof(pair->line.termios);
        error = pty_ioctl_copy(request, io, MICROS_VFS_CLIENT_TO_APPLICATION, &pair->line.termios, returned, action);
        break;
    case MICROS_VFS_TTY_IOCTL_TCSETS:
    case MICROS_VFS_TTY_IOCTL_TCSETSW:
    case MICROS_VFS_TTY_IOCTL_TCSETSF:
        error = pty_set_attributes(pair, pty_endpoint_is_master(file), request, io, action);
        if (error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK
            && pair->first_waiter[MICROS_VFS_PTY_MASTER_WRITE] != 0) {
            uint16_t waiter = pair->first_waiter[MICROS_VFS_PTY_MASTER_WRITE];

            if (!vfs_reference_is_valid(waiter, MICROS_VFS_PROCESS_CAPACITY)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
            /* The new settings can make the first unaccepted byte a signal. */
            state->waiters[waiter - 1].pty.waiting_for_input_space = false;
        }
        wake = true;
        break;
    case MICROS_VFS_TTY_IOCTL_TIOCGWINSZ:
        returned = sizeof(pair->line.winsize);
        error = pty_ioctl_copy(request, io, MICROS_VFS_CLIENT_TO_APPLICATION, &pair->line.winsize, returned, action);
        break;
    case MICROS_VFS_TTY_IOCTL_TIOCSWINSZ: {
        struct micros_winsize_wire window;

        error = pty_ioctl_copy(request, io, MICROS_VFS_CLIENT_FROM_APPLICATION, &window, sizeof(window), action);
        if (error == MICROS_VFS_CORE_OK && action->result == MICROS_VFS_RESULT_OK) {
            bool changed = micros_winsize_pack(&pair->line.winsize) != micros_winsize_pack(&window);

            pair->line.winsize = window;
            if (changed && !vfs_pty_post_signal(pair, (uint8_t)MICROS_TTY_EVENT_SIGWINCH, io)) {
                return MICROS_VFS_CORE_ERROR_INVARIANT;
            }
        }
        break;
    }
    default:
        action->result = pty_scalar_ioctl(pair, &state->processes[process_slot], file, request);
        wake = request->command == MICROS_VFS_TTY_IOCTL_TCFLSH
            || (request->command == MICROS_VFS_TTY_IOCTL_TCFLOW && request->grant_offset == MICROS_TERMIOS_TCOON);
        break;
    }
    if (error != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    action->transferred_count = returned;
    if (request->command == MICROS_VFS_TTY_IOCTL_TCGETSID) {
        action->position = pair->session;
    }
    return wake ? vfs_pty_wake(state, file->pty, io) : MICROS_VFS_CORE_OK;
}
