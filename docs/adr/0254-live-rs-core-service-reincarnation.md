# ADR-0254: Live RS Reincarnation of Core Static Services (`NET` and `SCHED`) with Transparent `VFS` Reconnect

- Status: Accepted
- Date: 2026-12-16

## Context

In [ADR-0228](0228-live-rs-self-healing-service-supervision.md), `micros`
connected `PM` and `RS` so user-space POSIX daemons (`/bin/httpd`,
`/bin/rlogind`, user binaries) automatically reincarnate on hardware page
faults or fatal signals with `DS` endpoint rotation and crash-loop protection.
However, static bootstrap core services (`NET` and `SCHED`) remained outside
live recovery:

1. A U-mode hardware page fault or illegal instruction in `NET` or `SCHED`
   bypassed `micros_vm_dynamic_enqueue_pm_fault()` (which only accepted
   `MICROS_PRIVILEGE_PROFILE_APPLICATION`) and panicked the entire kernel.
2. Static bootstrap services hold wired Sv39 frames owned outside `VM`'s
   dynamic `mappings[]` table and run under immutable privileged profiles
   (`MICROS_PRIVILEGE_PROFILE_NET`, `MICROS_PRIVILEGE_PROFILE_SCHED`) that
   `PM`'s application spawn path is intentionally forbidden from minting.
3. `VFS` already resolves `SCHED` dynamically via `DS` (`"service.sched"`) on
   `DEAD_ENDPOINT`, but cached a fixed `net_endpoint` and returned
   `MICROS_VFS_CORE_ERROR_INVARIANT` (panicking `VFS`) if a `NET` call failed
   or a rotated `NET` generation sent `MICROS_VFS_NET_EVENT_READY`.

## Decision

1. **Recoverable Core-Service Fault Containment (Post-Seal Only)**:
   - Define an explicit, bounded allowlist of recoverable static core-service
     profiles: `MICROS_PRIVILEGE_PROFILE_NET` and
     `MICROS_PRIVILEGE_PROFILE_SCHED`.
   - Strictly when `bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED`, any
     U-mode synchronous trap (`micros_vm_dynamic_handle_user_page_fault` ->
     `micros_vm_dynamic_enqueue_pm_fault`) in a recoverable core service stops
     the faulting service thread, enqueues a `MICROS_PM_FAULT_EXIT_INFO`
     record with the service's endpoint and RISC-V `scause`, delivers
     `MICROS_KERNEL_EVENT_PM_FAULT_EXIT` to `PM`, detaches the thread from the
     current hart, immediately tears down its PLIC IRQ routes, VirtIO-Net DMA
     or `sched_control` attachment, grants, and endpoint (waking any blocked
     `VFS`/`RS` callers with `DEAD_ENDPOINT` immediately and guaranteeing clean
     fallback if `RS` `max_restarts` trips; deferred-closed on `FAULT_DEQUEUE`
     if a foreign thread briefly holds a staged OK reply), and continues
     scheduling all sibling services and user threads across all 4 harts
     without panicking.

2. **Atomic Kernel Core-Service Reincarnation Primitive
   (`MICROS_PM_CONTROL_SERVICE_REINCARNATE = 30`)**:
   - Add a `PM`-only `PM_CONTROL` command (`MICROS_PM_CONTROL_SERVICE_REINCARNATE`,
     output `struct micros_pm_reincarnate_result`) backed by
     `micros_bootstrap_runtime_reincarnate_core_service()` in
     `kernel/boot/bootstrap_reincarnate.c`.
   - Enforces `bootstrap->phase == MICROS_BOOTSTRAP_PHASE_SEALED`, verifies
     the target `old_endpoint` matches an allowlisted recoverable core service
     (`NET` or `SCHED`) in `bootstrap_state.bindings[]`, and guarantees zero
     privilege inflation because the kernel restores strictly from the
     immutable `.rodata` `struct micros_bootstrap_image` and retains the
     service's exact immutable `profile_id` and scheduler policy.
   - Executes atomically under the 6-rank SMP lock hierarchy ([ADR-0253](0253-bkl-free-grant-and-ipc-fast-path-concurrency.md)):
     1. Quiesce the target service thread across all online harts
        (`micros_smp_quiesce_endpoint_all`).
     2. Under `GRANT (2) -> IPC (3) -> RQ (4, ascending)`: cancel all direct
        and extended grants referencing `old_endpoint`, close `old_endpoint`
        via `micros_ipc_endpoint_close()` (immediately waking any blocked
        `VFS`/`RS` caller with `DEAD_ENDPOINT`), cancel async/filter alarms,
        and dequeue the thread if ready-linked.
     3. Detach all PLIC IRQ routes (`micros_irq_runtime_detach_endpoint`),
        reset VirtIO-Net MMIO (`micros_net_control_runtime_reset`, clearing
        device status register to `0` to halt DMA cleanly) for `NET`, or
        force-detach `sched_control` to kernel round-robin for `SCHED`.
     4. Under `MM (1)`: restore all writable image pages (data/BSS) from the
        immutable `.rodata` image, zero all stack pages, write updated
        `struct micros_bootstrap_service_config` with rotated `self_endpoint`
        (`generation + 1`) and `reserved[0] = MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED`,
        and issue 4-hart Sv39 TLB and I-cache shootdowns before making the
        new thread runnable.
     5. Under `MM (1) -> GRANT (2) -> IPC (3) -> RQ (4, ascending)`: rotate
        `frame_ownership` generation `G -> G + 1` via
        `micros_frame_ownership_runtime_rotate_process_generation()` (zero
        frames allocated, zero frames leaked), rotate `process->generation`
        and `thread->generation`, reset `user_context` to initial
        `{sepc = entry, sp = stack_top, sstatus = SPIE}`, clear IPC/signal
        state, publish the active rotated endpoint with the exact immutable
        profile, update `bootstrap_state.bindings[]`, compact any queued fault
        slot out of `vm->pm_fault_queue[]` and clear `vm->faults[slot]`,
        enqueue the thread runnable, unquiesce, and kick idle harts.
   - Reincarnated `NET` and `SCHED` observe
     `MICROS_BOOTSTRAP_CONFIG_FLAG_REINCARNATED` in `reserved[0]`, skip the
     bootstrap-only launcher `READY` call, re-initialize hardware/kernel
     attachments (`net_identify` + `irq_register` + `dhcp_start` for `NET`;
     `sched_control_attach` + periodic `sched.load.*` `DS` updates for `SCHED`,
     leaving `"service.sched"` publication owned by `RS`), and enter their
     service loops immediately.

3. **Automatic `PM` <-> `RS` <-> `DS` Core-Service Supervision**:
   - On `MICROS_KERNEL_EVENT_BOOTSTRAP_SEALED` (when `bindings.rs != 0`), `PM`
     registers `"net"` and `"sched"` as `is_core_service = true` entries
     (`max_restarts = 4`) with `RS` (`MICROS_RS_UP_FLAG_ADMIN_READY`), so `RS`
     immediately publishes `"service.net"` and `"service.sched"` in `DS` and
     lists both in `/proc/services`.
   - `PM` refuses `MICROS_PM_SERVICE_OP_DOWN` on core services
     (`MICROS_PM_RESULT_ACCESS`), enforces the `max_restarts` budget on manual
     `MICROS_PM_SERVICE_OP_RESTART` (refusing with `MICROS_PM_RESULT_STATE`
     without killing a healthy service), and for both hardware fault exits and
     rolling restarts invokes `MICROS_PM_CONTROL_SERVICE_REINCARNATE` before
     a single atomic `RS` `CRASH_REPORT(old_ep, new_ep)` so `old_ep` is
     guaranteed dead before `DS_PURGE_OWNER(old_ep)` and `DS_PUBLISH(new_ep)`.
   - `RS` refreshes its own cached `sched_endpoint` from `DS` `"service.sched"`
     whenever `SCHED` rotates.

4. **Transparent `VFS` Reconnection and Controlled Crash Injection**:
   - `VFS` resolves `NET` dynamically from `DS` (`"service.net"`) alongside
     `"service.sched"`. On `DEAD_ENDPOINT` / `ENDPOINT_CLOSING`, on
     `MICROS_RS_EVENT_RESTART` from `RS`, or on a `MICROS_VFS_NET_EVENT_READY`
     notification from a newer generation in `NET`'s slot, `VFS` refreshes
     `net_endpoint`, cleanly invalidates stale `NET`-backed socket handles
     (`net_reset = 1`, `net_handle = 0`, waking blocked socket/poll waiters
     with `MICROS_VFS_RESULT_CONN_RESET` without panicking `VFS`), and
     transparently retries stateless calls (`SOCKET_CREATE`, `INFO`, `CONFIG`,
     `POLL_MASKS`).
   - Expose host-root-only (`euid == 0`, not chrooted, root PID/MNT/NET
     namespaces) `"crash"` write commands on `/proc/net/ctl`
     (`MICROS_NET_CFG_INJECT_FAULT`) and `/proc/perf/ctl`
     (`MICROS_PERF_CTL_INJECT_FAULT`) so automated QEMU tests inject genuine
     U-mode Sv39 store page faults (explicit RISC-V `sw` store to VA `0`) into live
     `NET` and `SCHED` without adding any new IPC call edges.

## Consequences

- Real hardware crashes in `NET` or `SCHED` are contained, automatically
  healed by `RS` + `PM` with rotated endpoint generations in `DS`, and
  transparently recovered by `VFS` without kernel reboot, sibling service
  loss, leaked frames, or leaked grants.
- Single-hart v0.1 and non-`RS` profiles experience zero behavioral change.
