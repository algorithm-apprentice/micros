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
    uint16_t index = pty_path(state->client_page, request->path_length);
    bool master = index == PTY_MASTER_PATH;
    struct micros_vfs_process_record *proc = &state->processes[process_slot];
    uint32_t flags = request->open_flags;
    uint32_t access = flags & MICROS_VFS_ACCESS_DEFINED_MASK;

    if (!master && !pty_slave_is_visible(&state->ptys[index - 1])) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_FOUND, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_DIRECTORY) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if ((flags & MICROS_VFS_OPEN_EXCLUSIVE) != 0) {
        vfs_prepare_result(request, MICROS_VFS_RESULT_EXISTS, action);
        return;
    }
    if (master) {
        for (index = 1; index <= MICROS_VFS_PTY_CAPACITY; ++index) {
            if (!state->ptys[index - 1].master_open && state->ptys[index - 1].slave_refs == 0) {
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

        if (!pair->unlocked || !vfs_cred_check_permission(proc, PTY_SLAVE_MODE, pair->uid, pair->gid, wanted, false)) {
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
    proc->descriptor_flags[descriptor] = (flags & MICROS_VFS_OPEN_CLOEXEC) != 0 ? MICROS_VFS_FD_CLOEXEC : 0;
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
    uint16_t index = pty_path(state->client_page, request->path_length);
    bool master = index == PTY_MASTER_PATH;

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
        bool allowed = vfs_cred_check_permission(&state->processes[process_slot], action->mode,
                                                  action->uid, action->gid, want, real);

        if (!master && want != 0 && !pair->unlocked) {
            allowed = false;
        }
        vfs_prepare_result(request, allowed ? MICROS_VFS_RESULT_OK : MICROS_VFS_RESULT_ACCESS, action);
    }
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
        pair->master_open = false;
        pair->output_head = 0;
        pair->output_count = 0;
    } else if (--pair->slave_refs == 0) {
        pair->slave_closed = true;
        micros_tty_ldisc_init(&pair->line);
    }
    enum micros_vfs_core_error error = vfs_pty_wake(state, file->pty, io);

    if (error == MICROS_VFS_CORE_OK && !pair->master_open && pair->slave_refs == 0) {
        vfs_zero_bytes(pair, sizeof(*pair));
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
    } else if ((attributes.c_lflag & MICROS_TERMIOS_ICANON) == 0 && attributes.c_cc[MICROS_TERMIOS_VTIME] != 0) {
        action->result = MICROS_VFS_RESULT_NOT_SUPPORTED;
    } else if (request->command != MICROS_VFS_TTY_IOCTL_TCSETS && !pty_output_drained(pair, master)) {
        action->result = MICROS_VFS_RESULT_TRY_DRAIN;
    } else {
        if (request->command == MICROS_VFS_TTY_IOCTL_TCSETSF) {
            pty_flush_queues(pair, master, MICROS_TERMIOS_TCIFLUSH);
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
    if (request->count != 0 || request->grant != 0
        || (request->command != MICROS_VFS_TTY_IOCTL_TCFLSH && request->grant_offset != 0)) {
        return MICROS_VFS_RESULT_MALFORMED;
    }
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
        if (request->grant_offset > MICROS_TERMIOS_TCIOFLUSH) {
            return MICROS_VFS_RESULT_MALFORMED;
        }
        pty_flush_queues(pair, pty_endpoint_is_master(file), request->grant_offset);
        return MICROS_VFS_RESULT_OK;
    case MICROS_VFS_TTY_IOCTL_TCGETSID:
        return MICROS_VFS_RESULT_NOT_TTY;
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
            pair->line.winsize = window;
        }
        break;
    }
    default:
        action->result = pty_scalar_ioctl(pair, &state->processes[process_slot], file, request);
        wake = request->command == MICROS_VFS_TTY_IOCTL_TCFLSH;
        break;
    }
    if (error != MICROS_VFS_CORE_OK || action->result != MICROS_VFS_RESULT_OK) {
        return error;
    }
    action->transferred_count = returned;
    return wake ? vfs_pty_wake(state, file->pty, io) : MICROS_VFS_CORE_OK;
}
