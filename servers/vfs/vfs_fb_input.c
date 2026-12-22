#include "servers/vfs/vfs_virtual_internal.h"

#include "lib/tty/tty_ldisc.h"
#include "micros/fb.h"
#include "micros/input.h"
#include "micros/vt.h"

static void vt_ensure_init(struct vfs_state *state, uint8_t vt_num)
{
    struct vfs_vt *vt;

    if (vt_num < 1U || vt_num > VT_COUNT) {
        return;
    }
    if (state->active_vt == 0U) {
        state->active_vt = 1U;
        state->vt_generation = 1U;
    }
    vt = &state->vts[vt_num - 1U];
    if (!vt->initialized) {
        vfs_zero_bytes(vt, sizeof(*vt));
        tty_ldisc_init(&vt->line);
        vt->line.winsize.ws_row = VT_ROWS;
        vt->line.winsize.ws_col = VT_COLS;
        vt->initialized = true;
    }
}

static uint8_t vt_current_active(const struct vfs_state *state)
{
    if (state->active_vt >= 1U && state->active_vt <= VT_COUNT) {
        return state->active_vt;
    }
    return 1U;
}

static uint8_t special_to_vt_num(const struct vfs_state *state, uint16_t special, bool *is_master_out)
{
    if (special == VFS_VIRT_DEV_TTY0) {
        if (is_master_out != NULL) *is_master_out = false;
        return vt_current_active(state);
    }
    if (special >= VFS_VIRT_DEV_TTY1 && special <= VFS_VIRT_DEV_TTY4) {
        if (is_master_out != NULL) *is_master_out = false;
        return (uint8_t)(special - VFS_VIRT_DEV_TTY1 + 1U);
    }
    if (special == VFS_VIRT_DEV_VTM0) {
        if (is_master_out != NULL) *is_master_out = true;
        return vt_current_active(state);
    }
    if (special >= VFS_VIRT_DEV_VTM1 && special <= VFS_VIRT_DEV_VTM4) {
        if (is_master_out != NULL) *is_master_out = true;
        return (uint8_t)(special - VFS_VIRT_DEV_VTM1 + 1U);
    }
    return 0U;
}

bool vfs_fb_input_is_special(uint16_t special)
{
    return special >= VFS_VIRT_DEV_FB0 && special <= VFS_VIRT_PROC_INPUT_DRIVER;
}

static bool caller_is_host_root_admin(const struct vfs_state *state, size_t process_slot)
{
    const struct vfs_process_record *proc = &state->processes[process_slot];

    if (
        proc->euid != 0U
        || vfs_process_is_chrooted(state, process_slot)
        || state->container[process_slot].pid_ns != 0U
        || state->container[process_slot].net_ns != 0U
        || state->container[process_slot].mnt_ns != 0U
    ) {
        return false;
    }
    if (
        (state->sandbox[process_slot].flags & SANDBOX_FLAG_PLEDGE_ACTIVE) != 0U
        && (state->sandbox[process_slot].promises & SANDBOX_PLEDGE_ADMIN) == 0U
    ) {
        return false;
    }
    return true;
}

static void vt_out_append(struct vfs_vt *vt, const uint8_t *src, size_t len)
{
    for (size_t i = 0U; i < len; ++i) {
        if (vt->out_count >= VFS_VT_OUTPUT_CAPACITY) {
            vt->out_head = (uint16_t)((vt->out_head + 1U) % VFS_VT_OUTPUT_CAPACITY);
            --vt->out_count;
        }
        {
            uint16_t tail = (uint16_t)((vt->out_head + vt->out_count) % VFS_VT_OUTPUT_CAPACITY);

            vt->out_buf[tail] = src[i];
            ++vt->out_count;
        }
    }
}

static size_t vt_out_peek(const struct vfs_vt *vt, uint8_t *dst, size_t max_len)
{
    size_t n = 0U;
    uint16_t head = vt->out_head;

    while (n < max_len && n < vt->out_count) {
        dst[n++] = vt->out_buf[head];
        head = (uint16_t)((head + 1U) % VFS_VT_OUTPUT_CAPACITY);
    }
    return n;
}

static void vt_out_consume(struct vfs_vt *vt, size_t count)
{
    if (count > vt->out_count) {
        count = vt->out_count;
    }
    vt->out_head = (uint16_t)((vt->out_head + count) % VFS_VT_OUTPUT_CAPACITY);
    vt->out_count = (uint16_t)(vt->out_count - count);
}

static size_t input_ring_peek(const struct vfs_input_dev *in, uint8_t *dst, size_t max_ev)
{
    size_t n_ev = 0U;
    uint16_t head = in->head;

    while (n_ev < max_ev && n_ev < in->count) {
        vfs_copy_bytes(
            dst + n_ev * sizeof(struct input_event),
            &in->ring[head],
            sizeof(struct input_event)
        );
        head = (uint16_t)((head + 1U) % VFS_INPUT_RING_CAP);
        ++n_ev;
    }
    return n_ev;
}

static void input_ring_consume(struct vfs_input_dev *in, size_t count)
{
    if (count > in->count) {
        count = in->count;
    }
    in->head = (uint16_t)((in->head + count) % VFS_INPUT_RING_CAP);
    in->count = (uint16_t)(in->count - count);
}

static enum vfs_client_result dev_copy_to(
    const struct vfs_io *io,
    endpoint_t ep,
    grant_t grant,
    uint64_t off,
    const void *buf,
    size_t len
)
{
    return io->client_copy(
        io->context,
        VFS_CLIENT_TO_APPLICATION,
        ep,
        grant,
        off,
        (void *)(uintptr_t)buf,
        len
    );
}

static enum vfs_client_result dev_copy(
    const struct vfs_io *io,
    endpoint_t ep,
    grant_t grant,
    uint64_t off,
    void *buf,
    size_t len,
    bool to_app
)
{
    return io->client_copy(
        io->context,
        to_app ? VFS_CLIENT_TO_APPLICATION : VFS_CLIENT_FROM_APPLICATION,
        ep,
        grant,
        off,
        buf,
        len
    );
}

static enum vfs_core_error reply_waiter(
    struct vfs_state *state,
    size_t slot,
    enum vfs_result res,
    size_t transferred,
    const struct vfs_io *io
)
{
    struct vfs_dev_waiter w;
    struct vfs_result_action act;

    vfs_copy_bytes(&w, &state->waiters[slot].dev, sizeof(w));

    vfs_zero_bytes(&act, sizeof(act));
    act.active = true;
    act.reply_token = w.reply_token;
    act.request_type = w.req_type;
    act.result = res;
    act.transferred_count = transferred;
    state->processes[slot].waiter_kind = VFS_WAITER_NONE;
    vfs_zero_bytes(&state->waiters[slot], sizeof(state->waiters[slot]));
    if (io == NULL || io->reply_application == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    return io->reply_application(io->context, &act) == VFS_BACKEND_OK
        ? VFS_CORE_OK
        : VFS_CORE_ERROR_INVARIANT;
}

static enum vfs_core_error park_dev_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    const struct vfs_request *request,
    uint32_t fb_req_id,
    uint8_t fb_op,
    bool is_write,
    bool is_positional,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    struct vfs_dev_waiter *w;
    uint16_t of_ref = 0U;

    if (
        io == NULL
        || io->reply_application == NULL
        || state->processes[process_slot].waiter_kind != VFS_WAITER_NONE
    ) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (open_file != NULL) {
        of_ref = (uint16_t)((size_t)(open_file - state->open_files) + 1U);
    }
    w = &state->waiters[process_slot].dev;
    vfs_zero_bytes(w, sizeof(*w));
    w->reply_token = request->reply_token;
    w->grant_offset = request->grant_offset;
    w->endpoint = request->source;
    w->grant = request->grant;
    w->count = request->count;
    w->req_type = request->type;
    w->fb_req_id = fb_req_id;
    w->special = open_file != NULL ? open_file->special : 0U;
    w->open_file_ref = of_ref;
    w->is_write = is_write ? 1U : 0U;
    w->is_positional = is_positional ? 1U : 0U;
    w->fb_op = fb_op;
    state->processes[process_slot].waiter_kind = VFS_WAITER_DEV;
    vfs_zero_bytes(action, sizeof(*action));
    return VFS_CORE_OK;
}

static enum vfs_core_error wake_vt_readers(
    struct vfs_state *state,
    uint8_t vt_num,
    bool master_readers,
    const struct vfs_io *io
)
{
    struct vfs_vt *vt = &state->vts[vt_num - 1U];

    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        struct vfs_dev_waiter *w;
        bool is_m = false;
        uint8_t wvt;

        if (state->processes[p].state != VFS_PROCESS_ACTIVE
            || state->processes[p].waiter_kind != VFS_WAITER_DEV) {
            continue;
        }
        w = &state->waiters[p].dev;
        if (w->is_write != 0U || w->req_type == VFS_MESSAGE_TTY_IOCTL) {
            continue;
        }
        wvt = special_to_vt_num(state, w->special, &is_m);
        if (wvt != vt_num || is_m != master_readers) {
            continue;
        }
        if (master_readers) {
            size_t cap;
            size_t n;
            enum vfs_client_result cr;

            if (vt->out_count == 0U) {
                break;
            }
            cap = w->count > VFS_TRANSFER_MAX ? VFS_TRANSFER_MAX : (size_t)w->count;
            n = vt_out_peek(vt, state->client_page, cap);
            cr = dev_copy(io, w->endpoint, w->grant, w->grant_offset,
                                 state->client_page, n, true);
            if (cr != VFS_CLIENT_OK) {
                if (reply_waiter(state, p, VFS_RESULT_GRANT, 0U, io) != VFS_CORE_OK) {
                    return VFS_CORE_ERROR_INVARIANT;
                }
                continue;
            }
            vt_out_consume(vt, n);
            if (reply_waiter(state, p, VFS_RESULT_OK, n, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            size_t cap;
            size_t n = 0U;
            size_t consume = 0U;
            enum vfs_client_result cr;

            cap = w->count > VFS_TRANSFER_MAX ? VFS_TRANSFER_MAX : (size_t)w->count;
            if (!tty_ldisc_read_ready(&vt->line, cap, NULL, NULL, NULL)) {
                break;
            }
            if (!tty_ldisc_read_stage(&vt->line, state->client_page, cap, &n, &consume) || consume == 0U) {
                break;
            }
            if (n > 0U) {
                cr = dev_copy(io, w->endpoint, w->grant, w->grant_offset,
                                     state->client_page, n, true);
                if (cr != VFS_CLIENT_OK) {
                    if (reply_waiter(state, p, VFS_RESULT_GRANT, 0U, io) != VFS_CORE_OK) {
                        return VFS_CORE_ERROR_INVARIANT;
                    }
                    continue;
                }
            }
            tty_ldisc_read_commit(&vt->line, consume);
            if (reply_waiter(state, p, VFS_RESULT_OK, n, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return vfs_poll_wake(state, io);
}

static enum vfs_core_error wake_vt_waitactive(
    struct vfs_state *state,
    uint8_t active_vt,
    const struct vfs_io *io
)
{
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        struct vfs_dev_waiter *w;

        if (state->processes[p].state != VFS_PROCESS_ACTIVE
            || state->processes[p].waiter_kind != VFS_WAITER_DEV) {
            continue;
        }
        w = &state->waiters[p].dev;
        if (
            w->req_type == VFS_MESSAGE_TTY_IOCTL
            && w->special >= VFS_VIRT_DEV_TTY0
            && w->special <= VFS_VIRT_DEV_TTY4
            && w->fb_req_id == 0U
            && w->fb_op == active_vt
        ) {
            if (reply_waiter(state, p, VFS_RESULT_OK, 0U, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        }
    }
    return VFS_CORE_OK;
}

static enum vfs_core_error wake_input_readers(struct vfs_state *state, const struct vfs_io *io)
{
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY && state->input_dev.count > 0U; ++p) {
        struct vfs_dev_waiter *w;
        size_t max_ev;
        size_t n_ev = 0U;
        enum vfs_client_result cr;

        if (state->processes[p].state != VFS_PROCESS_ACTIVE
            || state->processes[p].waiter_kind != VFS_WAITER_DEV) {
            continue;
        }
        w = &state->waiters[p].dev;
        if (w->special != VFS_VIRT_DEV_INPUT0 || w->is_write != 0U) {
            continue;
        }
        max_ev = (size_t)w->count / sizeof(struct input_event);
        if (max_ev > VFS_TRANSFER_MAX / sizeof(struct input_event)) {
            max_ev = VFS_TRANSFER_MAX / sizeof(struct input_event);
        }
        if (max_ev == 0U) {
            if (reply_waiter(state, p, VFS_RESULT_MALFORMED, 0U, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        n_ev = input_ring_peek(&state->input_dev, state->client_page, max_ev);
        cr = dev_copy(io, w->endpoint, w->grant, w->grant_offset,
                             state->client_page, n_ev * sizeof(struct input_event), true);
        if (cr == VFS_CLIENT_OK) {
            input_ring_consume(&state->input_dev, n_ev);
        }
        if (reply_waiter(state, p, cr == VFS_CLIENT_OK ? VFS_RESULT_OK : VFS_RESULT_GRANT,
                         cr == VFS_CLIENT_OK ? n_ev * sizeof(struct input_event) : 0U, io)
            != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return vfs_poll_wake(state, io);
}

static enum vfs_core_error wake_fb_driver_readers(struct vfs_state *state, const struct vfs_io *io)
{
    if (!state->fb_dev.req_active || state->fb_dev.req_dispatched) {
        return vfs_poll_wake(state, io);
    }
    for (size_t p = 0U; p < VFS_PROCESS_CAPACITY; ++p) {
        struct vfs_dev_waiter *w;
        enum vfs_client_result cr;

        if (state->processes[p].state != VFS_PROCESS_ACTIVE
            || state->processes[p].waiter_kind != VFS_WAITER_DEV) {
            continue;
        }
        w = &state->waiters[p].dev;
        if (w->special != VFS_VIRT_PROC_FB_DRIVER || w->is_write != 0U) {
            continue;
        }
        if (w->count < sizeof(struct fb_driver_req)) {
            if (reply_waiter(state, p, VFS_RESULT_MALFORMED, 0U, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            continue;
        }
        cr = dev_copy(io, w->endpoint, w->grant, w->grant_offset,
                             &state->fb_dev.req, sizeof(struct fb_driver_req), true);
        if (cr == VFS_CLIENT_OK) {
            state->fb_dev.req_dispatched = true;
            if (reply_waiter(state, p, VFS_RESULT_OK, sizeof(struct fb_driver_req), io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            break;
        }
        if (reply_waiter(state, p, VFS_RESULT_GRANT, 0U, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    return vfs_poll_wake(state, io);
}

static enum vfs_core_error fail_pending_fb_client(struct vfs_state *state, const struct vfs_io *io)
{
    if (state->fb_dev.req_active && state->fb_dev.req_waiter_slot != 0U) {
        size_t slot = (size_t)(state->fb_dev.req_waiter_slot - 1U);
        uint32_t req_id = state->fb_dev.req.req_id;

        state->fb_dev.req_active = false;
        state->fb_dev.req_dispatched = false;
        state->fb_dev.req_waiter_slot = 0U;
        if (slot < VFS_PROCESS_CAPACITY
            && state->processes[slot].state == VFS_PROCESS_ACTIVE
            && state->processes[slot].waiter_kind == VFS_WAITER_DEV
            && state->waiters[slot].dev.special == VFS_VIRT_DEV_FB0
            && state->waiters[slot].dev.fb_req_id == req_id) {
            return reply_waiter(state, slot, VFS_RESULT_IO, 0U, io);
        }
    }
    state->fb_dev.req_active = false;
    state->fb_dev.req_dispatched = false;
    state->fb_dev.req_waiter_slot = 0U;
    return VFS_CORE_OK;
}

void vfs_fb_input_open(
    struct vfs_state *state,
    size_t process_slot,
    size_t descriptor,
    size_t open_file_slot,
    uint16_t special,
    uint32_t mode,
    const struct vfs_request *request,
    struct vfs_result_action *action
)
{
    struct vfs_process_record *proc = &state->processes[process_slot];
    uint32_t flags = request->open_flags;
    uint16_t acc = (uint16_t)(flags & VFS_ACCESS_DEFINED_MASK);

    if ((flags & VFS_OPEN_DIRECTORY) != 0U) {
        vfs_prepare_result(request, VFS_RESULT_NOT_DIRECTORY, action);
        return;
    }
    if (special == VFS_VIRT_PROC_VT) {
        if ((flags & (VFS_OPEN_WRITE | VFS_OPEN_TRUNC)) != 0U) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return;
        }
        acc = VFS_ACCESS_READ;
    } else if (
        special == VFS_VIRT_PROC_FB_DRIVER
        || special == VFS_VIRT_PROC_INPUT_DRIVER
        || (special >= VFS_VIRT_DEV_VTM0 && special <= VFS_VIRT_DEV_VTM4)
    ) {
        if (!caller_is_host_root_admin(state, process_slot)) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            return;
        }
        if ((acc & (VFS_ACCESS_READ | VFS_ACCESS_WRITE)) == 0U) {
            acc = VFS_ACCESS_READ | VFS_ACCESS_WRITE;
        }
        if (special >= VFS_VIRT_DEV_VTM1 && special <= VFS_VIRT_DEV_VTM4) {
            vt_ensure_init(state, (uint8_t)(special - VFS_VIRT_DEV_VTM1 + 1U));
        } else if (special == VFS_VIRT_DEV_VTM0) {
            vt_ensure_init(state, vt_current_active(state));
        }
    } else if (special == VFS_VIRT_DEV_FB0) {
        if (vfs_mount_is_nodev(state, 0U)) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            return;
        }
        if (!caller_is_host_root_admin(state, process_slot)) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            return;
        }
        if (!state->fb_dev.registered) {
            vfs_prepare_result(request, VFS_RESULT_NO_DEVICE, action);
            return;
        }
        if ((acc & (VFS_ACCESS_READ | VFS_ACCESS_WRITE)) == 0U) {
            acc = VFS_ACCESS_READ;
        }
    } else if (special == VFS_VIRT_DEV_INPUT0) {
        if (vfs_mount_is_nodev(state, 0U)) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            return;
        }
        if (!caller_is_host_root_admin(state, process_slot)) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            return;
        }
        if ((flags & (VFS_OPEN_WRITE | VFS_OPEN_TRUNC)) != 0U) {
            vfs_prepare_result(request, VFS_RESULT_READ_ONLY, action);
            return;
        }
        acc = VFS_ACCESS_READ;
    } else {
        /* /dev/tty0..tty4 */
        if (vfs_mount_is_nodev(state, 0U)) {
            vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
            return;
        }
        vt_ensure_init(state, special_to_vt_num(state, special, NULL));
        if ((acc & (VFS_ACCESS_READ | VFS_ACCESS_WRITE)) == 0U) {
            acc = VFS_ACCESS_READ | VFS_ACCESS_WRITE;
        }
    }

    state->open_files[open_file_slot] = (struct vfs_open_file){
        .state = VFS_OPEN_FILE_ACTIVE,
        .kind = VFS_OBJECT_VIRTUAL,
        .virt_subkind = VFS_VIRT_SUB_NONE,
        .special = special,
        .access = acc,
        .open_flags = (uint16_t)(acc | (flags & VFS_STATUS_SETTABLE_MASK)),
        .reference_count = 1U,
    };
    proc->descriptors[descriptor] = (uint16_t)(open_file_slot + 1U);
    proc->descriptor_flags[descriptor] = vfs_open_flags_to_fd_flags(flags);
    vfs_prepare_result(request, VFS_RESULT_OK, action);
    action->descriptor = (uint32_t)descriptor;
    action->mode = mode;
}

static enum vfs_core_error submit_fb_bridge_req(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *open_file,
    uint32_t op,
    uint32_t offset,
    uint32_t len,
    const struct fb_var_screeninfo *var,
    const uint8_t *write_data,
    bool is_write,
    bool is_positional,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    if (!state->fb_dev.registered) {
        vfs_prepare_result(request, VFS_RESULT_IO, action);
        return VFS_CORE_OK;
    }
    if (state->fb_dev.req_active) {
        vfs_prepare_result(request, VFS_RESULT_BUSY, action);
        return VFS_CORE_OK;
    }
    ++state->fb_dev.next_req_id;
    if (state->fb_dev.next_req_id == 0U) {
        state->fb_dev.next_req_id = 1U;
    }
    vfs_zero_bytes(&state->fb_dev.req, sizeof(state->fb_dev.req));
    state->fb_dev.req.req_id = state->fb_dev.next_req_id;
    state->fb_dev.req.op = op;
    state->fb_dev.req.offset = offset;
    state->fb_dev.req.length = len;
    if (var != NULL) {
        vfs_copy_bytes(&state->fb_dev.req.var, var, sizeof(*var));
    }
    if (write_data != NULL && len > 0U) {
        vfs_copy_bytes(state->fb_dev.req.data, write_data, len);
    }
    state->fb_dev.req_active = true;
    state->fb_dev.req_dispatched = false;
    state->fb_dev.req_waiter_slot = (uint16_t)(process_slot + 1U);
    if (
        park_dev_waiter(
            state, process_slot, open_file, request,
            state->fb_dev.req.req_id, (uint8_t)op, is_write, is_positional, io, action
        ) != VFS_CORE_OK
    ) {
        state->fb_dev.req_active = false;
        state->fb_dev.req_waiter_slot = 0U;
        return VFS_CORE_ERROR_INVARIANT;
    }
    return wake_fb_driver_readers(state, io);
}

enum vfs_core_error vfs_fb_input_transfer(
    struct vfs_state *state,
    size_t process_slot,
    struct vfs_open_file *open_file,
    bool is_write,
    bool is_positional,
    uint64_t explicit_offset,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    uint16_t sp = open_file->special;
    bool nonblock = (open_file->open_flags & VFS_OPEN_NONBLOCK) != 0U;

    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }
    if (is_write && (open_file->access & VFS_ACCESS_WRITE) == 0U) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return VFS_CORE_OK;
    }
    if (!is_write && (open_file->access & VFS_ACCESS_READ) == 0U) {
        vfs_prepare_result(request, VFS_RESULT_ACCESS, action);
        return VFS_CORE_OK;
    }

    /* 1. /dev/fb0 (driver-pulled async bridge to /sbin/fbd) */
    if (sp == VFS_VIRT_DEV_FB0) {
        uint64_t pos = is_positional ? explicit_offset : open_file->position;
        uint32_t smem = state->fb_dev.fix.smem_len;
        uint32_t chunk;

        if (!state->fb_dev.registered) {
            vfs_prepare_result(request, VFS_RESULT_IO, action);
            return VFS_CORE_OK;
        }
        if (request->count == 0U) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            return VFS_CORE_OK;
        }
        if (pos >= (uint64_t)smem) {
            vfs_prepare_result(request, is_write ? VFS_RESULT_NO_SPACE : VFS_RESULT_OK, action);
            action->transferred_count = 0U;
            return VFS_CORE_OK;
        }
        chunk = request->count;
        if (chunk > FB_DRIVER_CHUNK_MAX) {
            chunk = FB_DRIVER_CHUNK_MAX;
        }
        if ((uint64_t)chunk > (uint64_t)smem - pos) {
            chunk = (uint32_t)((uint64_t)smem - pos);
        }
        if (is_write) {
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                state->client_page, chunk, false) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            return submit_fb_bridge_req(
                state, process_slot, open_file, FB_DRV_OP_WRITE, (uint32_t)pos, chunk,
                NULL, state->client_page, true, is_positional, request, io, action
            );
        }
        return submit_fb_bridge_req(
            state, process_slot, open_file, FB_DRV_OP_READ, (uint32_t)pos, chunk,
            NULL, NULL, false, is_positional, request, io, action
        );
    }

    /* 2. /proc/fb_driver (read pending request; write register or response) */
    if (sp == VFS_VIRT_PROC_FB_DRIVER) {
        if (!caller_is_host_root_admin(state, process_slot)) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            return VFS_CORE_OK;
        }
        if (!is_write) {
            if (request->count < sizeof(struct fb_driver_req)) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (state->fb_dev.req_active && !state->fb_dev.req_dispatched) {
                if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                    &state->fb_dev.req, sizeof(struct fb_driver_req), true) != VFS_CLIENT_OK) {
                    vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                    return VFS_CORE_OK;
                }
                state->fb_dev.req_dispatched = true;
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->transferred_count = sizeof(struct fb_driver_req);
                return VFS_CORE_OK;
            }
            if (nonblock) {
                vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
                return VFS_CORE_OK;
            }
            return park_dev_waiter(state, process_slot, open_file, request,
                                   0U, 0U, false, false, io, action);
        }
        if (request->count != sizeof(struct fb_driver_resp)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (dev_copy(io, request->source, request->grant, request->grant_offset,
                            state->client_page, sizeof(struct fb_driver_resp), false) != VFS_CLIENT_OK) {
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            return VFS_CORE_OK;
        }
        {
            const struct fb_driver_resp *resp =
                (const struct fb_driver_resp *)(const void *)state->client_page;
            uint16_t of_ref = (uint16_t)((size_t)(open_file - state->open_files) + 1U);

            if (resp->op == FB_DRV_OP_REGISTER) {
                if (state->fb_dev.registered && state->fb_dev.driver_open_file_ref != of_ref) {
                    if (fail_pending_fb_client(state, io) != VFS_CORE_OK) {
                        return VFS_CORE_ERROR_INVARIANT;
                    }
                }
                state->fb_dev.driver_ep = request->source;
                state->fb_dev.driver_open_file_ref = of_ref;
                state->fb_dev.registered = true;
                vfs_copy_bytes(&state->fb_dev.fix, &resp->fix, sizeof(resp->fix));
                vfs_copy_bytes(&state->fb_dev.var, &resp->var, sizeof(resp->var));
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->transferred_count = sizeof(*resp);
                return VFS_CORE_OK;
            }
            if (
                state->fb_dev.req_active
                && state->fb_dev.req_waiter_slot != 0U
                && resp->req_id == state->fb_dev.req.req_id
            ) {
                size_t wslot = (size_t)(state->fb_dev.req_waiter_slot - 1U);
                enum vfs_result cli_res = resp->status == 0
                    ? VFS_RESULT_OK
                    : (resp->status == -22 ? VFS_RESULT_MALFORMED : VFS_RESULT_IO);
                size_t xfer = 0U;

                if (resp->status == 0) {
                    vfs_copy_bytes(&state->fb_dev.fix, &resp->fix, sizeof(resp->fix));
                    vfs_copy_bytes(&state->fb_dev.var, &resp->var, sizeof(resp->var));
                }
                state->fb_dev.req_active = false;
                state->fb_dev.req_dispatched = false;
                state->fb_dev.req_waiter_slot = 0U;
                if (wslot < VFS_PROCESS_CAPACITY
                    && state->processes[wslot].state == VFS_PROCESS_ACTIVE
                    && state->processes[wslot].waiter_kind == VFS_WAITER_DEV
                    && state->waiters[wslot].dev.special == VFS_VIRT_DEV_FB0
                    && state->waiters[wslot].dev.fb_req_id == resp->req_id) {
                    struct vfs_dev_waiter *w = &state->waiters[wslot].dev;

                    if (cli_res == VFS_RESULT_OK) {
                        if (w->fb_op == FB_DRV_OP_READ) {
                            if (resp->length > FB_DRIVER_CHUNK_MAX || resp->length > w->count) {
                                cli_res = VFS_RESULT_IO;
                                xfer = 0U;
                            } else {
                                xfer = (size_t)resp->length;
                                if (xfer > 0U && dev_copy(io, w->endpoint, w->grant,
                                                                 w->grant_offset,
                                                                 (void *)(uintptr_t)resp->data,
                                                                 xfer, true)
                                    != VFS_CLIENT_OK) {
                                    cli_res = VFS_RESULT_GRANT;
                                    xfer = 0U;
                                }
                            }
                        } else if (w->fb_op == FB_DRV_OP_WRITE) {
                            xfer = resp->length <= w->count ? (size_t)resp->length : (size_t)w->count;
                        }
                        if (cli_res == VFS_RESULT_OK && w->is_positional == 0U
                            && (w->fb_op == FB_DRV_OP_READ || w->fb_op == FB_DRV_OP_WRITE)
                            && w->open_file_ref >= 1U && w->open_file_ref <= VFS_OPEN_FILE_CAPACITY) {
                            state->open_files[w->open_file_ref - 1U].position += (uint64_t)xfer;
                        }
                    }
                    if (reply_waiter(state, wslot, cli_res, xfer, io) != VFS_CORE_OK) {
                        return VFS_CORE_ERROR_INVARIANT;
                    }
                }
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(*resp);
            return VFS_CORE_OK;
        }
    }

    /* 3. /dev/input/event0 (read standard 24-byte struct input_event records) */
    if (sp == VFS_VIRT_DEV_INPUT0) {
        size_t max_ev = (size_t)request->count / sizeof(struct input_event);
        size_t n_ev = 0U;

        if (max_ev == 0U) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (state->input_dev.count == 0U) {
            if (nonblock) {
                vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
                return VFS_CORE_OK;
            }
            return park_dev_waiter(state, process_slot, open_file, request,
                                   0U, 0U, false, false, io, action);
        }
        if (max_ev > VFS_TRANSFER_MAX / sizeof(struct input_event)) {
            max_ev = VFS_TRANSFER_MAX / sizeof(struct input_event);
        }
        n_ev = input_ring_peek(&state->input_dev, state->client_page, max_ev);
        if (dev_copy(io, request->source, request->grant, request->grant_offset,
                            state->client_page, n_ev * sizeof(struct input_event), true) != VFS_CLIENT_OK) {
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            return VFS_CORE_OK;
        }
        input_ring_consume(&state->input_dev, n_ev);
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        action->transferred_count = n_ev * sizeof(struct input_event);
        return VFS_CORE_OK;
    }

    /* 4. /proc/input_driver (write SET_NAME or struct input_event from /sbin/inputd) */
    if (sp == VFS_VIRT_PROC_INPUT_DRIVER) {
        struct input_driver_packet pkt;

        if (!caller_is_host_root_admin(state, process_slot)) {
            vfs_prepare_result(request, VFS_RESULT_PERM, action);
            return VFS_CORE_OK;
        }
        if (!is_write || request->count != sizeof(pkt)) {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        if (dev_copy(io, request->source, request->grant, request->grant_offset,
                            &pkt, sizeof(pkt), false) != VFS_CLIENT_OK) {
            vfs_prepare_result(request, VFS_RESULT_GRANT, action);
            return VFS_CORE_OK;
        }
        state->input_dev.driver_ep = request->source;
        if (pkt.kind == INPUT_DRV_MSG_SET_NAME) {
            vfs_copy_bytes(state->input_dev.dev_name, pkt.u.name, sizeof(state->input_dev.dev_name));
            state->input_dev.dev_name[sizeof(state->input_dev.dev_name) - 1U] = '\0';
        } else if (pkt.kind == INPUT_DRV_MSG_EVENT) {
            if (state->input_dev.count >= VFS_INPUT_RING_CAP) {
                state->input_dev.head = (uint16_t)((state->input_dev.head + 1U) % VFS_INPUT_RING_CAP);
                --state->input_dev.count;
            }
            {
                uint16_t tail = (uint16_t)((state->input_dev.head + state->input_dev.count)
                                           % VFS_INPUT_RING_CAP);

                vfs_copy_bytes(&state->input_dev.ring[tail], &pkt.u.ev, sizeof(pkt.u.ev));
                ++state->input_dev.count;
            }
            if (wake_input_readers(state, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
        } else {
            vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
            return VFS_CORE_OK;
        }
        vfs_prepare_result(request, VFS_RESULT_OK, action);
        action->transferred_count = sizeof(pkt);
        return VFS_CORE_OK;
    }

    /* 5. Multi-VT slave (/dev/tty0..tty4) and master (/dev/vtm0..vtm4) */
    {
        bool is_master = false;
        uint8_t vt_num = special_to_vt_num(state, sp, &is_master);
        struct vfs_vt *vt;

        if (vt_num == 0U) {
            vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
            return VFS_CORE_OK;
        }
        vt_ensure_init(state, vt_num);
        vt = &state->vts[vt_num - 1U];

        if (!is_master) {
            /* Slave /dev/tty0..tty4 */
            if (is_write) {
                size_t chunk = request->count > 1024U ? 1024U : (size_t)request->count;
                uint8_t *conv = state->client_page + 1024U;
                size_t consumed = 0U;
                size_t produced = 0U;

                if (chunk == 0U) {
                    vfs_prepare_result(request, VFS_RESULT_OK, action);
                    return VFS_CORE_OK;
                }
                if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                    state->client_page, chunk, false) != VFS_CLIENT_OK) {
                    vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                    return VFS_CORE_OK;
                }
                tty_ldisc_output_bytes(&vt->line, state->client_page, chunk, conv, 2048U,
                                       &consumed, &produced);
                vt_out_append(vt, conv, produced);
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->transferred_count = consumed;
                return wake_vt_readers(state, vt_num, true, io);
            }
            /* Slave read */
            if (request->count == 0U) {
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                return VFS_CORE_OK;
            }
            {
                size_t cap = request->count > VFS_TRANSFER_MAX ? VFS_TRANSFER_MAX : (size_t)request->count;
                size_t n = 0U;
                size_t consume = 0U;

                if (!tty_ldisc_read_ready(&vt->line, cap, NULL, NULL, NULL)) {
                    if (nonblock) {
                        vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
                        return VFS_CORE_OK;
                    }
                    return park_dev_waiter(state, process_slot, open_file, request,
                                           0U, 0U, false, false, io, action);
                }
                if (!tty_ldisc_read_stage(&vt->line, state->client_page, cap, &n, &consume)) {
                    vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
                    return VFS_CORE_OK;
                }
                if (n > 0U && dev_copy(io, request->source, request->grant,
                                              request->grant_offset, state->client_page, n, true)
                    != VFS_CLIENT_OK) {
                    vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                    return VFS_CORE_OK;
                }
                tty_ldisc_read_commit(&vt->line, consume);
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                action->transferred_count = n;
                return VFS_CORE_OK;
            }
        }
        /* Master /dev/vtm0..vtm4 */
        if (is_write) {
            size_t chunk = request->count > 512U ? 512U : (size_t)request->count;

            if (chunk == 0U) {
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                state->client_page, chunk, false) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            for (size_t i = 0U; i < chunk; ++i) {
                struct tty_ldisc_effects eff;

                vfs_zero_bytes(&eff, sizeof(eff));
                if (tty_ldisc_input_byte(&vt->line, state->client_page[i], &eff)) {
                    if (eff.echo_count > 0U) {
                        vt_out_append(vt, eff.echo, eff.echo_count);
                    }
                }
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = chunk;
            if (wake_vt_readers(state, vt_num, false, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            return wake_vt_readers(state, vt_num, true, io);
        }
        /* Master read */
        if (vt->out_count == 0U) {
            if (nonblock) {
                vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
                return VFS_CORE_OK;
            }
            return park_dev_waiter(state, process_slot, open_file, request,
                                   0U, 0U, false, false, io, action);
        }
        {
            size_t cap = request->count > VFS_TRANSFER_MAX ? VFS_TRANSFER_MAX : (size_t)request->count;
            size_t n = vt_out_peek(vt, state->client_page, cap);

            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                state->client_page, n, true) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vt_out_consume(vt, n);
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = n;
            return VFS_CORE_OK;
        }
    }
}

enum vfs_core_error vfs_fb_input_ioctl(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_open_file *file,
    const struct vfs_request *request,
    const struct vfs_io *io,
    struct vfs_result_action *action
)
{
    uint16_t sp = file->special;
    uint32_t cmd = request->command;

    if (io == NULL || io->client_copy == NULL) {
        return VFS_CORE_ERROR_INVARIANT;
    }

    /* /dev/fb0 ioctls */
    if (sp == VFS_VIRT_DEV_FB0) {
        if (!state->fb_dev.registered) {
            vfs_prepare_result(request, VFS_RESULT_IO, action);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_FB_GET_FIX) {
            if (request->count != sizeof(struct fb_fix_screeninfo)
                || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &state->fb_dev.fix, sizeof(struct fb_fix_screeninfo), true)
                != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct fb_fix_screeninfo);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_FB_GET_VAR) {
            if (request->count != sizeof(struct fb_var_screeninfo)
                || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &state->fb_dev.var, sizeof(struct fb_var_screeninfo), true)
                != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct fb_var_screeninfo);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_FB_PUT_VAR) {
            struct fb_var_screeninfo var;

            if (!caller_is_host_root_admin(state, process_slot)) {
                vfs_prepare_result(request, VFS_RESULT_PERM, action);
                return VFS_CORE_OK;
            }
            if (request->count != sizeof(var) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &var, sizeof(var), false) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            return submit_fb_bridge_req(
                state, process_slot, file, FB_DRV_OP_SET_VAR, 0U, 0U,
                &var, NULL, true, true, request, io, action
            );
        }
        vfs_prepare_result(request, VFS_RESULT_NOT_TTY, action);
        return VFS_CORE_OK;
    }

    /* /dev/input/event0 ioctls */
    if (sp == VFS_VIRT_DEV_INPUT0) {
        if (cmd == VFS_TTY_IOCTL_EV_GET_NAME) {
            const char *nm = state->input_dev.dev_name[0] != '\0'
                ? state->input_dev.dev_name
                : "virtio-input";
            size_t nlen = 0U;

            while (nlen + 1U < INPUT_DEV_NAME_MAX && nm[nlen] != '\0') {
                ++nlen;
            }
            ++nlen; /* include NUL */
            if (request->count < nlen || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy_to(io, request->source, request->grant, request->grant_offset,
                            nm, nlen) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = nlen;
            return VFS_CORE_OK;
        }
        vfs_prepare_result(request, VFS_RESULT_NOT_TTY, action);
        return VFS_CORE_OK;
    }

    /* /dev/tty0..tty4 ioctls (termios + winsize + ttyname + VT_*) */
    {
        bool is_master = false;
        uint8_t vt_num = special_to_vt_num(state, sp, &is_master);
        struct vfs_vt *vt;

        if (vt_num == 0U || is_master) {
            vfs_prepare_result(request, VFS_RESULT_NOT_TTY, action);
            return VFS_CORE_OK;
        }
        vt_ensure_init(state, vt_num);
        vt = &state->vts[vt_num - 1U];

        if (cmd == VFS_TTY_IOCTL_VT_GETSTATE) {
            struct vt_stat vs;

            if (request->count != sizeof(vs) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            vs.v_active = (uint16_t)vt_current_active(state);
            vs.v_signal = 0U;
            vs.v_state = 0x001eU; /* bits 1..4 active */
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &vs, sizeof(vs), true) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(vs);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_VT_ACTIVATE) {
            uint64_t target = request->grant_offset;

            if (!caller_is_host_root_admin(state, process_slot)) {
                vfs_prepare_result(request, VFS_RESULT_PERM, action);
                return VFS_CORE_OK;
            }
            if (target < 1U || target > VT_COUNT) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            vt_ensure_init(state, (uint8_t)target);
            if (state->active_vt != (uint8_t)target) {
                state->active_vt = (uint8_t)target;
                ++state->vt_generation;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            if (wake_vt_waitactive(state, (uint8_t)target, io) != VFS_CORE_OK
                || wake_vt_readers(state, (uint8_t)target, false, io) != VFS_CORE_OK
                || wake_vt_readers(state, (uint8_t)target, true, io) != VFS_CORE_OK) {
                return VFS_CORE_ERROR_INVARIANT;
            }
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_VT_WAITACTIVE) {
            uint64_t target = request->grant_offset;

            if (target < 1U || target > VT_COUNT) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (target == (uint64_t)vt_current_active(state)) {
                vfs_prepare_result(request, VFS_RESULT_OK, action);
                return VFS_CORE_OK;
            }
            if ((file->open_flags & VFS_OPEN_NONBLOCK) != 0U) {
                vfs_prepare_result(request, VFS_RESULT_AGAIN, action);
                return VFS_CORE_OK;
            }
            return park_dev_waiter(
                state, process_slot, file, request,
                0U, (uint8_t)target, false, false, io, action
            );
        }
        if (cmd == VFS_TTY_IOCTL_TCGETS) {
            if (request->count != sizeof(struct termios_wire) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &vt->line.termios, sizeof(struct termios_wire), true)
                != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct termios_wire);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_TCSETS || cmd == VFS_TTY_IOCTL_TCSETSW || cmd == VFS_TTY_IOCTL_TCSETSF) {
            struct termios_wire tw;

            if (request->count != sizeof(tw) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &tw, sizeof(tw), false) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            tty_ldisc_set_termios(&vt->line, &tw, cmd == VFS_TTY_IOCTL_TCSETSF);
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            return wake_vt_readers(state, vt_num, false, io);
        }
        if (cmd == VFS_TTY_IOCTL_TIOCGWINSZ) {
            if (request->count != sizeof(struct tty_winsize_wire) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &vt->line.winsize, sizeof(struct tty_winsize_wire), true)
                != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(struct tty_winsize_wire);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_TIOCSWINSZ) {
            struct tty_winsize_wire ws;

            if (request->count != sizeof(ws) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                &ws, sizeof(ws), false) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vt->line.winsize = ws;
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_TTYNAME) {
            char name[10] = "/dev/tty1";

            name[8] = (char)('0' + vt_num);
            if (request->count < sizeof(name) || request->grant == GRANT_NONE) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (dev_copy(io, request->source, request->grant, request->grant_offset,
                                name, sizeof(name), true) != VFS_CLIENT_OK) {
                vfs_prepare_result(request, VFS_RESULT_GRANT, action);
                return VFS_CORE_OK;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            action->transferred_count = sizeof(name);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_TCFLSH) {
            uint64_t sel = request->grant_offset;

            if (sel > 2U) {
                vfs_prepare_result(request, VFS_RESULT_MALFORMED, action);
                return VFS_CORE_OK;
            }
            if (sel == 0U || sel == 2U) {
                tty_ldisc_flush_input(&vt->line);
            }
            if (sel == 1U || sel == 2U) {
                vt->out_head = 0U;
                vt->out_count = 0U;
            }
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            return VFS_CORE_OK;
        }
        if (cmd == VFS_TTY_IOCTL_TCDRAIN || cmd == VFS_TTY_IOCTL_TCSBRK || cmd == VFS_TTY_IOCTL_TCFLOW) {
            vfs_prepare_result(request, VFS_RESULT_OK, action);
            return VFS_CORE_OK;
        }
        vfs_prepare_result(request, VFS_RESULT_NOT_SUPPORTED, action);
        return VFS_CORE_OK;
    }
}

void vfs_fb_input_poll_ready(
    const struct vfs_state *state,
    const struct vfs_open_file *file,
    bool *in_ready_out,
    bool *out_ready_out
)
{
    uint16_t sp = file->special;
    bool is_master = false;
    uint8_t vt_num;

    *in_ready_out = true;
    *out_ready_out = true;
    if (file->virt_subkind != VFS_VIRT_SUB_NONE) {
        return;
    }
    if (sp == VFS_VIRT_DEV_INPUT0) {
        *in_ready_out = state->input_dev.count > 0U;
        *out_ready_out = false;
        return;
    }
    if (sp == VFS_VIRT_PROC_FB_DRIVER) {
        *in_ready_out = state->fb_dev.req_active && !state->fb_dev.req_dispatched;
        *out_ready_out = true;
        return;
    }
    vt_num = special_to_vt_num(state, sp, &is_master);
    if (vt_num != 0U) {
        const struct vfs_vt *vt = &state->vts[vt_num - 1U];

        if (is_master) {
            *in_ready_out = vt->initialized && vt->out_count > 0U;
            *out_ready_out = true;
        } else {
            *in_ready_out = vt->initialized
                && tty_ldisc_read_ready(&vt->line, 1U, NULL, NULL, NULL);
            *out_ready_out = true;
        }
    }
}

enum vfs_core_error vfs_fb_input_cancel_waiter(
    struct vfs_state *state,
    size_t process_slot,
    const struct vfs_io *io,
    bool notify_interrupted
)
{
    if (state->processes[process_slot].waiter_kind != VFS_WAITER_DEV) {
        return VFS_CORE_OK;
    }
    if (state->fb_dev.req_active && state->fb_dev.req_waiter_slot == (uint16_t)(process_slot + 1U)) {
        state->fb_dev.req_active = false;
        state->fb_dev.req_dispatched = false;
        state->fb_dev.req_waiter_slot = 0U;
    }
    if (notify_interrupted) {
        return reply_waiter(state, process_slot, VFS_RESULT_INTERRUPTED, 0U, io);
    }
    state->processes[process_slot].waiter_kind = VFS_WAITER_NONE;
    vfs_zero_bytes(&state->waiters[process_slot], sizeof(state->waiters[process_slot]));
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_fb_input_on_close(
    struct vfs_state *state,
    const struct vfs_open_file *slot_ptr,
    const struct vfs_open_file *closing,
    const struct vfs_io *io
)
{
    if (closing == NULL || slot_ptr == NULL || closing->virt_subkind != VFS_VIRT_SUB_NONE) {
        return VFS_CORE_OK;
    }
    if (
        closing->special == VFS_VIRT_PROC_FB_DRIVER
        && state->fb_dev.registered
        && state->fb_dev.driver_open_file_ref != 0U
        && (size_t)(slot_ptr - state->open_files) + 1U == (size_t)state->fb_dev.driver_open_file_ref
    ) {
        state->fb_dev.registered = false;
        state->fb_dev.driver_ep = ENDPOINT_NONE;
        state->fb_dev.driver_open_file_ref = 0U;
        return fail_pending_fb_client(state, io);
    }
    return VFS_CORE_OK;
}

enum vfs_core_error vfs_fb_input_on_process_exit(
    struct vfs_state *state,
    endpoint_t exiting_ep,
    const struct vfs_io *io
)
{
    if (state->fb_dev.registered && state->fb_dev.driver_ep == exiting_ep) {
        state->fb_dev.registered = false;
        state->fb_dev.driver_ep = ENDPOINT_NONE;
        state->fb_dev.driver_open_file_ref = 0U;
        if (fail_pending_fb_client(state, io) != VFS_CORE_OK) {
            return VFS_CORE_ERROR_INVARIANT;
        }
    }
    if (state->input_dev.driver_ep == exiting_ep) {
        state->input_dev.driver_ep = ENDPOINT_NONE;
    }
    return VFS_CORE_OK;
}

size_t vfs_fb_input_format_proc_vt(const struct vfs_state *state, char *buf, size_t cap)
{
    size_t pos = 0U;
    uint32_t gen = state->vt_generation != 0U ? state->vt_generation : 1U;

    pos = vfs_virt_append_str(buf, cap, pos, "active=");
    pos = vfs_virt_append_u64(buf, cap, pos, (uint64_t)vt_current_active(state));
    pos = vfs_virt_append_str(buf, cap, pos, " gen=");
    pos = vfs_virt_append_u64(buf, cap, pos, (uint64_t)gen);
    pos = vfs_virt_append_str(buf, cap, pos, "\n");
    return pos;
}
