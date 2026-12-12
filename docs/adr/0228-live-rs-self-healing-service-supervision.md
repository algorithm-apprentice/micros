# ADR-0228: Live Self-Healing Microkernel Service Supervision (`PM` <-> `RS` Crash-Recovery Bridge, Managed `/proc/services`, and `/sbin/service`)

- Status: Accepted
- Date: 2026-12-12

## Context

In [ADR-0223](0223-unified-11-service-resilient-control-plane.md), `micros`
brought `DS`, `SCHED`, and `RS` into the unified 11-service 4-hart production
OS with `RS` configured with `PM` (`service_id = 3`) as its `admin_endpoint`
and `VFS` querying `DS` and `RS` to render `/proc/services`. However:

1. `PM` did not yet hold the optional `RS` call target under `mfs_root` and had
   no supervision bridge connecting live process exits, hardware page faults
   (`SIGSEGV`), or fatal signals (`SIGKILL`) to `RS` crash reporting and
   automatic reincarnation.
2. `RS` required every managed service to send an explicit SEF
   `MICROS_RS_MESSAGE_READY` handshake, preventing unmodified pure-POSIX
   daemons (such as `/bin/httpd` or `/bin/rlogind`) from being transparently
   supervised and healed by `RS`.
3. `/proc/services` reported only `RS`'s aggregate `managed=<N>` count while
   discarding the per-service `struct micros_rs_service_info` records already
   returned by `MICROS_RS_MESSAGE_LIST`.
4. No system administration utility existed to register, inspect, manually
   restart, or cleanly stop `RS`-supervised daemons from the live OS.

## Decision

1. **Zero-Syscall `PM` <-> `RS` Privilege Wiring**:
   - Under `mfs_root`, allow `PM`'s optional call target set in
     `kernel/boot/bootstrap_manifest_profiles.c` to include
     `MICROS_PRIVILEGE_PROFILE_RS` when `RS` is present (mirroring the existing
     `VFS` rule from ADR-0223), and add `TARGET(RS)` to `PM` in
     `kernel/boot/init_shell_bootstrap.c` under `MICROS_BUILD_FULL_OS`.
   - Bind `bindings.rs` (`service_id = 11`) in `servers/pm/pm_service_fixture.c`
     and validate it as an optional canonical peer in `servers/pm/pm_coordinator.c`.
   - Zero new kernel syscalls and zero privilege inflation; the IPC call graph
     remains strictly acyclic (`App -> PM -> {VM, VFS, RS}`, `RS -> {DS, SCHED}`).
   - Align `file_page_target_is_stopped()` in `kernel/vm/vm_file_syscall.c`
     during `MICROS_VM_FILE_RELEASE_EXIT_PAGE` (`exiting && !exec_teardown`)
     with `micros_pm_control_kill_begin_preflight()` (`kernel/pm/pm_control_signal.c`):
     when a running application is terminated via `SIGKILL` (`kill_begin`) on
     4-hart SMP while blocked waiting on a reply from a non-`VM` service (such
     as `VFS`), `endpoint->state` is already `SOURCE_ONLY` and
     `pm_control->exit.phase == MICROS_PM_CONTROL_EXIT_STOPPED` with
     `MICROS_THREAD_RTS_INACTIVE | MICROS_THREAD_RTS_IPC_REPLY` and
     `ipc_reply_callee != vm->endpoint`, so `MICROS_VM_FILE_RELEASE_EXIT_PAGE`
     must accept that exact stopped state cleanly (`exec_teardown` retains strict
     `ipc_reply_callee == pm` and non-exit paths retain strict `ipc_reply_callee == vfs`).

2. **`RS` Admin-Ready Supervision Flag (`MICROS_RS_UP_FLAG_ADMIN_READY`)**:
   - Define `MICROS_RS_UP_FLAG_ADMIN_READY = 0x00000001` in `include/micros/rs.h`
     for admin-only `MICROS_RS_MESSAGE_UP`.
   - When set, `RS` marks `svc->auto_ready = true` and immediately activates the
     registered endpoint (`DS` `"service.<label>"` publication with
     `REPLACE_OWNER`, optional `SCHED_START`, `MICROS_RS_STATE_RUNNING`, and
     `MICROS_RS_EVENT_UP` dependency notifications), rolling back cleanly on any
     backend failure.
   - On `MICROS_RS_MESSAGE_CRASH_REPORT` for an `auto_ready` service when a
     non-zero `replacement_endpoint` is bound, `RS` immediately re-activates the
     new incarnation (`DS` `"service.<label>"` rotation, `SCHED` transfer,
     `MICROS_RS_STATE_RUNNING`, and `MICROS_RS_EVENT_RESTART` notifications).
   - Default `flags == 0` preserves 100% existing SEF `READY`/`HEARTBEAT`
     behavior from [ADR-0150](0150-reincarnation-server-lifecycle-and-recovery.md).

3. **`PM` Live Service Supervision & Automatic Crash-Recovery Engine**:
   - Add `MICROS_PM_MESSAGE_SERVICE` (`0x00010024`) with operations
     `MICROS_PM_SERVICE_OP_UP`, `OP_DOWN`, `OP_RESTART`, and `OP_QUERY`
     (`MICROS_PM_SUPERVISED_CAPACITY = 8`, `MICROS_PM_SERVICE_CMDLINE_MAX = 256`,
     `MICROS_PM_SERVICE_MAX_ARGC = 16`).
   - Enforce root authorization (`euid == 0`) on `OP_UP`, `OP_DOWN`, and
     `OP_RESTART`; permit read-only `OP_QUERY` for all users.
   - Spawn each supervised incarnation parented to `table->reaper` (`init`,
     PID 1) via `PM`'s production `pm_coordinator_run_spawn()` path, building a
     fresh `micros_spawn_request` from the saved absolute-path `cmdline` with
     clean `PATH=/bin:/sbin` and descriptors `0..2`, isolating each daemon in
     its own session (`pgid = sid = pid`, `has_ctty = false`), and immediately
     reaping exited supervised zombies inside `PM` so no zombies accumulate and
     `init` is never disturbed.
   - Hook `pm_service_on_process_exit()` into `run_stopped_exit()` to reap
     supervised zombies immediately and mark pending reincarnation, and invoke
     `pm_service_drain_pending_restarts()` (non-inlined) once the exit/signal
     call stack has unwound so `micros_pm_service` stays well within its single
     4 KiB stack page. Any unexpected termination (hardware Sv39 fault /
     `SIGSEGV`, `SIGKILL`, abnormal or unexpected exit) automatically:
     1. Reports the dead endpoint to `RS` via `MICROS_RS_MESSAGE_CRASH_REPORT`
        (`replacement_endpoint = MICROS_ENDPOINT_NONE`) so `RS` purges `DS`
        owner keys, stops `SCHED` policy, increments `restart_count`, and
        enforces `max_restarts`.
     2. Stops respawning when `RS` transitions the service to
        `MICROS_RS_STATE_FAILED` (crash-loop circuit breaker).
     3. When `RS` transitions to `MICROS_RS_STATE_RESTARTING`, spawns a fresh
        incarnation with a new PID and rotated kernel endpoint and binds it via
        a second `MICROS_RS_MESSAGE_CRASH_REPORT(..., replacement_ep = new_ep)`
        call so `RS` rotates `DS`/`SCHED` and returns `MICROS_RS_STATE_RUNNING`.
   - Inherit `SO_REUSEADDR` (`c->reuseaddr = ls->reuseaddr`) onto accepted TCP
     child sockets in `servers/net/net_tcp.c` so reincarnated TCP daemons
     (`/bin/httpd`, `/bin/rlogind`) can immediately rebind their listen port
     even while prior client sockets are still closing (`FIN_WAIT_1`/`FIN_WAIT_2`).
   - Hook `pm_service_on_shutdown()` into `micros_pm_coordinator_shutdown_request()`
     to mark all supervised services stopping and notify `RS` via
     `MICROS_RS_MESSAGE_SHUTDOWN` so orderly shutdown never triggers a restart
     storm.

4. **Managed Per-Service Telemetry in `/proc/services`**:
   - Retain the `struct micros_rs_service_info` snapshot returned by
     `MICROS_RS_MESSAGE_LIST` in `servers/vfs/vfs_service.c` (`vfs_cp_scratch`,
     zero extra RAM/stack) and render one line per managed service in
     `servers/vfs/vfs_virtual.c` after `rs online ...`:
     `service <label> state=<state> endpoint=0x<hex> instance=<id> restarts=<count>/<max>`

5. **Administration Utility `/sbin/service`**:
   - Expose `micros_application_service_{up,control}()` in
     `include/micros/application_client.h` and `lib/application/client_pm.c`.
   - Deliver `/sbin/service` (`user/service/service_main.c`, mode `0755`)
     supporting `list`, `up [-r MAX] [-p discard|preserve] <label> <bin> [args...]`,
     `status <label>`, `restart <label>`, and `down <label>`, with deterministic
     completion polling when a target is killed mid-VFS call.

## Verification

- Host ASan/UBSan/LSan unit tests:
  - `rs-core`: tests `MICROS_RS_UP_FLAG_ADMIN_READY` initial activation,
    backend rollback, two-phase `CRASH_REPORT` reincarnation, crash-loop
    `FAILED` circuit breaker, and `DOWN`.
  - `pm-coordinator`: tests `MICROS_PM_MESSAGE_SERVICE` end-to-end against real
    `micros_rs_handle_request()` (spawn + `UP`, `QUERY`, fault-exit automatic
    reincarnation with endpoint rotation, manual `RESTART`, crash-loop `FAILED`
    halt, non-root `ACCESS` denial, `DOWN` teardown, and shutdown quiesce).
  - `application-client`, `vfs-core`, and `net-core`: verify client ABI
    encoding/decoding, `/proc/services` per-service line rendering, and
    accepted-child `SO_REUSEADDR` rebind inheritance.
  - `bootstrap-manifest`: verifies `PM` optional `RS` target under `mfs_root`.
- 4-hart two-boot QEMU `test-qemu-os-full`:
  - Compiles `/persist/crasher.c` with native `/bin/c17` (deliberate NULL
    dereference hardware Sv39 page fault on first run, writes `HEALED` on second
    run), launches it via `/sbin/service up -r 2 crasher /persist/crasher`, and
    verifies automatic reincarnation (`instance=2 restarts=1/2` in `/proc/services`
    and `HEALED` in `/tmp/c.ok`).
  - Launches `/bin/httpd` under `/sbin/service up -r 2 web /bin/httpd -p 8080 -d /persist -q`,
    kills it with `kill -9`, verifies automatic reincarnation (new PID, rotated
    endpoint, `restarts=1/2`, HTTP still serves `ALPHA PERSISTED`), verifies
    non-root `/sbin/service down web` rejection as `alice`, verifies rolling
    `/sbin/service restart web` (`instance=3 restarts=2/2`), verifies crash-loop
    `FAILED` circuit breaker on the third kill (`state=failed restarts=3/2`),
    and verifies clean `/sbin/service down` teardown with exact baseline
    resource restoration.

## Consequences

- `micros` upgrades from static 11-service control-plane visibility to live,
  self-healing user-space service supervision across hardware page faults,
  fatal signals, and rolling restarts on 4 RISC-V64 harts.
- Unmodified pure-POSIX daemons (`/bin/httpd`, `/bin/rlogind`, and user-built
  `/bin/c17` binaries) gain automatic crash recovery, `DS` endpoint rotation,
  crash-loop protection, and `/proc/services` observability without private
  kernel privileges.
