# Roadmap

## Delivery model

Work proceeds in coherent vertical outcomes under
[ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) and the
[AI-native workflow](development/ai-native-workflow.md). By default, one outcome
is delivered in one pull request with small green commits and contract-first
native and QEMU tests. Separate design-only PRs and new ADRs are reserved for
major architectural, ABI, or privilege-boundary changes. Accepted ADRs control
behavior, the [development DAG](architecture/development-dag.md) controls
ordering, and the milestone exit criteria below control completion.

## Current status

v0.1 (`init`, `sh`, `echo`, `cat`, `ls`, `ps`) and Milestone 7 (`DS`, `SCHED`,
and `RS`) pass their RISC-V64 QEMU `virt` gates. Milestone 8 has a VirtIO block
layer and a journaled `MFS` service, with native models, standalone ELF checks,
and two-boot QEMU tests (`test-qemu-blk`, `test-qemu-mfs`). The opt-in MFS root
boots production init and shell, and application descriptor writes survive a
cold reboot (`test-qemu-mfs-root`). The same profile provides a private
read-only file page through the asynchronous VFS/VM interface. Milestone 9
has begun with dynamic VM regions, kernel-to-VM asynchronous user page faults,
fault-safe process termination (`MICROS_PM_EXIT_FAULT`), and demand-zero
anonymous `mmap`/`munmap`/`mprotect` ([ADR-0155](adr/0155-dynamic-vm-regions-and-user-page-faults.md),
`test-qemu-vm-fault`). Slice 2 adds shared descriptor offsets, seek,
close-on-exec flags, metadata, and blocking anonymous pipes
([ADR-0156](adr/0156-vfs-posix-descriptors-and-pipes.md), `test-qemu-vfs-posix`).
Slice 3 adds transactional `exec` image replacement with non-destructive
staging, `FD_CLOEXEC` enforcement, dynamic/file teardown, atomic Sv39 root swap
with slot-encoded `final_load_token`, and grant revocation
([ADR-0157](adr/0157-transactional-exec-image-replacement.md), `test-qemu-exec`).
Slice 4 adds transactional copy-on-write `fork` with kernel-refcounted
`MICROS_FRAME_OWNER_VM_SHARED` dynamic pages, hardware read-only Sv39 COW
sharing, store-fault split and sole-owner promotion, shared VFS descriptor
cloning, and `fork` + `pipe` + `dup2` + `exec` pipelines
([ADR-0158](adr/0158-copy-on-write-fork-and-shared-vm-frames.md),
`test-qemu-fork`). Slice 5 adds VFS namespace mutations (`mkdir`, `rmdir`,
`unlink`, `rename`, `mkfifo`, `access`, `stat`, `lstat`, `chmod`, `truncate`,
`ftruncate`) and named FIFOs with blocking open/I/O semantics
([ADR-0159](adr/0159-vfs-namespace-mutations-and-named-fifos.md),
`test-qemu-vfs-posix`, `test-qemu-mfs-root`). Slice 6 adds POSIX signals,
deferred signal-frame delivery, `sigreturn`, `EINTR` cancellation of PM and VFS
waits, `SIGSTOP`/`SIGCONT` job-control wait reporting, `SIGCHLD`, async
`SIGKILL`, and caught hardware fault signals
([ADR-0160](adr/0160-posix-signals-and-asynchronous-delivery.md),
`test-qemu-signals`). Slice 7 adds POSIX process groups, sessions, controlling
terminal foreground groups (`setpgid`, `getpgid`, `setsid`, `getsid`,
`tcgetpgrp`, `tcsetpgrp`), process-group `kill`/`wait`, orphaned process group
`SIGHUP`/`SIGCONT`, background `SIGTTIN`/`SIGTTOU`, and hardware UART
`Ctrl-C`/`Ctrl-\`/`Ctrl-Z` foreground signaling
([ADR-0161](adr/0161-process-groups-sessions-and-job-control.md),
`test-qemu-job-control`). Slice 8 adds POSIX real/effective/saved credentials,
supplementary groups, `umask`, `chmod`/`fchmod`, `chown`/`fchown`, `access`,
discretionary file/directory/sticky-bit permission enforcement, set-UID/set-GID
`exec`, and cross-process `kill` authorization
([ADR-0162](adr/0162-posix-credentials-permissions-and-access-control.md),
`test-qemu-credentials`). Slice 9 adds POSIX clocks (`CLOCK_REALTIME`,
`CLOCK_MONOTONIC`, `CLOCK_PROCESS_CPUTIME_ID`, `CLOCK_THREAD_CPUTIME_ID`),
relative and absolute `nanosleep`/`clock_nanosleep` with `EINTR` remainder,
`alarm`/`setitimer`/`getitimer` (`ITIMER_REAL`), and POSIX per-process
`timer_*` interval timers with overruns
([ADR-0163](adr/0163-posix-clocks-sleeps-and-interval-timers.md),
`test-qemu-timers`). Slice 10 adds public POSIX.1-2024 headers
(`include/posix/`) and freestanding POSIX libc (`lib/posix/`: `errno`, `stdio`,
`malloc`/`mmap`, `unistd`, `fcntl`, `stat`, `wait`, `signal`, `time`, `dirent`,
`string`/`stdlib`/`ctype`, `main` CRT) proven with an unchanged standard POSIX
C program ([ADR-0164](adr/0164-public-posix-headers-and-freestanding-libc.md),
`test-qemu-posix-libc`). Milestone 10 Slice 1 (`SOM-18`) delivers a pure
standard POSIX C command-language and interactive job-control shell
(`user/posix_sh/`, [ADR-0165](adr/0165-posix-shell-language-and-job-control.md),
`posix-shell`, `test-qemu-posix-shell`). Milestone 10 Slice 2 (`SOM-19`)
delivers the independently authored pure standard POSIX C multi-call utilities
suite (`user/posix_utils/`, [ADR-0166](adr/0166-mandatory-posix-utilities-suite.md),
`posix-utils`, `test-qemu-posix-utils`). Milestone 10 Slice 3 (`SOM-20`)
delivers freestanding `<locale.h>`, `<sys/utsname.h>`, `<fnmatch.h>`,
`<glob.h>`, `<regex.h>` (BRE/ERE with capture groups), `<pwd.h>`, `<grp.h>`,
and `sysconf`/`pathconf`/`fpathconf`/`gethostname`
([ADR-0167](adr/0167-posix-locale-regex-glob-databases-and-sysconf.md),
`posix-sysdb`, `test-qemu-posix-libc`). Remaining specialized POSIX utilities
and deferred system interfaces follow.

The first `SOM-13` slice adds `/dev/console`, configurable termios, window
size, UART drain/flush, and all four noncanonical `VMIN`/`VTIME` modes
([ADR-0168](adr/0168-posix-termios-noncanonical-modes-and-ptys.md),
`test-qemu-termios`). The second slice adds four VFS-owned PTY pairs,
`posix_openpt`/`grantpt`/`unlockpt`/`ptsname`, slave permissions, bidirectional
canonical/raw I/O, and wait cancellation and close/reopen semantics. The
third slice adds `TIOCSCTTY`, `/dev/tty`, per-PTY foreground groups and
session-scoped hangup ([ADR-0169](adr/0169-pty-controlling-sessions.md)).
The next slice delivers PTY input-generated signals to the selected foreground
group ([ADR-0170](adr/0170-pty-input-signal-delivery.md)). The fifth slice
adds background controlling-terminal `SIGTTIN`/`SIGTTOU` enforcement (`TOSTOP`,
mutating controls, orphaned `EIO`, ignored/blocked allow), `SIGWINCH`,
`tcgetwinsize`/`tcsetwinsize`/`tcflow`/`tcsendbreak`, and console/PTY software
flow control (`IXON`/`IXANY`/`VSTART`/`VSTOP`)
([ADR-0171](adr/0171-terminal-background-control-sigwinch-and-flow.md)). Timed
PTY reads complete `SOM-13` across all four noncanonical `VMIN`/`VTIME` regimes
on both `/dev/console` and `/dev/pts/N` (`test-qemu-termios`). Under `SOM-12`,
symbolic links (`symlink()`, `readlink()`, `lstat()`, `O_NOFOLLOW`, `ELOOP`
bounded traversal across both `RAMFS` and durable `MFS`) and authoritative
`..`-walking `getcwd()` across `exec()` and directory `rename()` are live
([ADR-0172](adr/0172-posix-symlinks-and-authoritative-getcwd.md),
`test-qemu-posix-libc`, `test-qemu-mfs-root`). Advisory byte-range record
locking (`F_GETLK`, `F_SETLK`, `F_SETLKW`, `EDEADLK`, `ENOLCK`, close-any-fd
release, and `fork()`/`exec()` semantics) is live under `SOM-12`
([ADR-0173](adr/0173-posix-advisory-byte-range-record-locks.md),
`test-qemu-posix-libc`), and `O_CLOFORK`/`FD_CLOFORK`/`F_DUPFD_CLOFORK` plus
`poll()`/`ppoll()`/`select()`/`pselect()` I/O multiplexing complete `SOM-12`
([ADR-0174](adr/0174-posix-clofork-and-poll-select.md),
`test-qemu-posix-libc`). Under `SOM-14`, kernel writable shared frames
(`MICROS_FRAME_OWNER_VM_SHARED_RW`), VM shared objects with VFS-authenticated
`AUTHORIZE_SHARED` and `max_prot` enforcement, `MAP_SHARED` (anonymous and
file-backed) plus `MAP_PRIVATE` file-backed `mmap()`, `MAP_FIXED` replacement,
`msync()` (`MS_SYNC`, `MS_ASYNC`, `MS_INVALIDATE`), `shm_open()`/`shm_unlink()`,
and `pread()`/`pwrite()` complete `SOM-14` across both `RAMFS` and durable
`MFS` ([ADR-0175](adr/0175-posix-shared-memory-and-file-backed-mmap.md),
`test-qemu-posix-libc`, `test-qemu-mfs-root`). Under `SOM-15`, POSIX unnamed
and named semaphores (`<semaphore.h>`: `sem_init`, `sem_destroy`, `sem_open`,
`sem_close`, `sem_unlink`, `sem_wait`, `sem_trywait`, `sem_timedwait`,
`sem_clockwait`, `sem_post`, `sem_getvalue`) and priority-ordered POSIX message
queues (`<mqueue.h>`: `mq_open`, `mq_close`, `mq_unlink`, `mq_getattr`,
`mq_setattr`, `mq_send`, `mq_timedsend`, `mq_receive`, `mq_timedreceive`,
`mq_notify`) complete `SOM-15` over `MAP_SHARED` writable shared frames and
RISC-V hardware atomics
([ADR-0176](adr/0176-posix-semaphores-and-message-queues.md),
`posix-libc`, `test-qemu-posix-libc`). Under `SOM-08`, MINIX-style M:1
user-space POSIX threads (`<pthread.h>`, `<sched.h>`: `pthread_create`,
`pthread_exit`, `pthread_join`, `pthread_detach`, attributes and guarded
stacks, per-thread `errno`, `pthread_once`, generation-safe TLS keys with
multi-pass destructors, `NORMAL`/`ERRORCHECK`/`RECURSIVE`/timed and
`PTHREAD_PROCESS_SHARED` mutexes, condvars, rwlocks, reusable barriers,
spinlocks, deferred cancellation and LIFO cleanup handlers, thread-aware pipe
I/O and sleeps, `pthread_sigmask`/`pthread_kill`, and `pthread_atfork`)
complete `SOM-08` over RISC-V64 register context switching and hardware atomics
([ADR-0177](adr/0177-posix-threads-and-synchronization.md), `posix-libc`,
`test-qemu-pthread`). Under `SOM-16`, VFS-owned POSIX sockets (`AF_UNIX`
`SOCK_STREAM`/`SOCK_DGRAM`, `socketpair`, `S_IFSOCK` filesystem nodes across
both `RAMFS` and durable `MFS`, `SCM_RIGHTS` file-descriptor passing with cycle
prevention and `MSG_CMSG_CLOEXEC`/`MSG_CTRUNC`, `AF_INET` loopback TCP and UDP
with ephemeral ports, `SO_REUSEADDR`, nonblocking `EINPROGRESS`/`SO_ERROR`,
half-close `shutdown`, `ECONNRESET`, `SIGPIPE`/`MSG_NOSIGNAL`, `SO_RCVTIMEO`/
`SO_SNDTIMEO`, `poll`/`select` multiplexing, signal `EINTR`, `fork`/`exec`
inheritance, and multithreaded `<pthread.h>` socket I/O) and public POSIX
networking headers (`<sys/socket.h>`, `<sys/un.h>`, `<sys/uio.h>`,
`<netinet/in.h>`, `<netinet/tcp.h>`, `<arpa/inet.h>`, `<netdb.h>`) complete
`SOM-16` and close Milestone 9's mandatory POSIX system semantics
([ADR-0178](adr/0178-posix-sockets-and-networking.md), `vfs-core`, `posix-libc`,
`test-qemu-sockets`). Under `SOM-03`, generalized multi-source PLIC routing
(`1..31`) and the bounded kernel IRQ router (`IRQ_CONTROL` syscall 20, shared
interrupt fan-out up to 4 hooks/source, `irq_mask` profile authorization,
dynamic `RS` `SET_POLICY` grant and mid-service revocation, automatic exit
teardown, and live `TTY` UART source `10` coexistence) complete dynamic IRQ
ownership over real QEMU VirtIO-MMIO and UART0 hardware interrupts
([ADR-0179](adr/0179-dynamic-irq-routing-and-shared-interrupts.md), `irq-core`,
`blk-control`, `test-qemu-irq-routing`). Under `SOM-23`, nonblocking rendezvous
`SENDNB` (operation 21, `WOULD_BLOCK`) and bounded kernel asynchronous batch
IPC `SENDA` (operation 22: `SUBMIT`/`CANCEL`/`STATUS`/`CANCEL_DEST`, 64-slot
`O(1)` pool, per-sender/per-destination backpressure limits, generation-checked
handles with quarantine, MINIX 3 receive precedence across `RECEIVE` and
`REPLY_RECEIVE`, and fail-closed endpoint-close reclamation) extend microkernel
IPC without altering synchronous IPC semantics
([ADR-0180](adr/0180-asynchronous-and-nonblocking-microkernel-ipc.md),
`ipc-async`, `user-runtime`, `test-qemu-ipc-async`). Under `SOM-24`,
receiver-owned blacklist/whitelist IPC filters (`IPC_FILTER`, operation 23:
`ADD_BLACKLIST`/`ADD_WHITELIST`/`CLEAR`/`STATUS`/`SET_ALARM`, 32-slot `O(1)`
pool, up to 4 homogeneous chained filters and 8 source/type rules per filter,
matching across sync `SEND`/`CALL`/`SENDNB`, user/kernel `NOTIFY`, and async
`SENDA` with unfiltered token-bound `REPLY`, plus `O(1)`-idle per-endpoint
receive alarms (`MICROS_IPC_TYPE_KERNEL_ALARM`, isolated from
`pending_kernel_events`) and user-space `micros_runtime_receive_timed()` returning `TIMED_OUT`) close `B04-F005`
([ADR-0181](adr/0181-receiver-owned-ipc-filters-and-timed-receive.md),
`ipc-filter`, `user-runtime`, `test-qemu-ipc-filter`). Under `SOM-25`, extended
grants (`GRANT_EXT`, operation 24: `CREATE`/`REVOKE`/`INSPECT`/`VSAFECOPY`/
`VALIDATE`, 64-slot `O(1)` pool with 64-bit tagged tokens interoperating with
32-bit direct grants, depth-5 indirect delegation with cycle detection and
permission/range narrowing, least-privilege `GRANT_MAGIC` and `GRANT_WILDCARD`
authority, persistent `CPF_TRY` remote-fault marking with `REVOKE_FAULTED`,
ordered partial-progress `VSAFECOPY` batches, and `O(owned)` endpoint-close
reclamation) close `B05-E007`
([ADR-0182](adr/0182-delegated-wildcard-fault-marked-and-vectored-grants.md),
`grant-ext`, `user-runtime`, `test-qemu-grant-ext`). Under `SOM-26`, process
tracing (`ptrace`: `TRACEME`/`ATTACH`/`DETACH`/`CONT`/`KILL`/`PEEKDATA`/
`POKEDATA`/`GETREGS`/`SETREGS`, `ebreak` and `exec` `SIGTRAP` stops, tracer
exit auto-detach), cumulative resource usage (`getrusage`, `times`, `wait4`/
`wait3`, `getrlimit`/`setrlimit`), `ITIMER_VIRTUAL`/`ITIMER_PROF` CPU timers,
and safe `O_NOFOLLOW` RISC-V64 ELF64 `ET_CORE` dumps (`WCOREDUMP`, VFS
`WRITE_CORE`) complete the process-lifecycle observability boundary
([ADR-0183](adr/0183-process-tracing-resource-usage-and-core-dumps.md),
`pm-coordinator`, `posix-libc`, `test-qemu-ptrace-coredump`). Under `SOM-27`,
production shutdown and reboot (`<sys/reboot.h>` `reboot()`, `<unistd.h>`
`sync()`, PM root-authorized `SIGTERM` grace -> `SIGKILL` escalation, VFS/MFS
`QUIESCE` clean unmount, RS reverse-dependency `SHUTDOWN`, and post-seal
PM-only `PM_CONTROL_SHUTDOWN` OpenSBI SRST poweroff/cold-reboot/halt) replace
test-only shutdown hooks with full production lifecycle teardown
([ADR-0184](adr/0184-production-shutdown-and-reboot-policy.md),
`pm-coordinator`, `vfs-mfs`, `rs-core`, `test-qemu-shutdown`). Under `SOM-21`
and `SOM-22`, runnable-load accounting (`ready_count`, 64-slot circular history
ring, Q16.16 1m/5m/15m load averages, `SCHED` DS load publication, `<sys/sysinfo.h>`
`sysinfo()`/`getloadinfo()`, `<stdlib.h>` `getloadavg()`, `uptime`) and
system-wide process/service inspection (`PM_CONTROL_SYSTEM_SNAPSHOT`,
`PM_PROCESS_LIST_FLAG_SYSTEM`, `RS_MESSAGE_LIST`, and `/bin/ps` `-e`/`-A`/`-f`/`-l`/`-p`/`-o`)
complete kernel-to-userland runtime observability
([ADR-0185](adr/0185-load-accounting-and-system-inspection.md),
`load-accounting`, `pm-service-requests`, `rs-core`, `test-qemu-sysinfo`).
Under `SOM-18`, the pure standard POSIX C17 shell (`user/posix_sh/`) is
completed with nested `$(...)` and backtick command substitution, 64-bit
integer `$((...))` arithmetic expansion (`psh_arith.c`), `<<`/`<<-`/quoted
here-documents, `case ... esac`, `{ ...; }` brace groups, recursive shell
functions with cloned AST ownership and `return`, `readonly`, `command [-v]`,
`unset -f`, and `${:=}`/`${:?}`/`${#}`/`${##}`/`${%}`/`${%%}` parameter
modifiers, backed by the aligned 31-page (`124 KiB`) static application ELF
image limit (`MICROS_APPLICATION_IMAGE_PAGE_MAX = 31`) and a 32 KiB
demand-paged guarded main stack with static-stack `fork()` trampoline in
`lib/posix/` ([ADR-0186](adr/0186-complete-posix-shell-and-31-page-application-images.md),
`posix-shell`, `test-qemu-posix-shell`). Under `SOM-19`, the specialized
POSIX.1-2024 multi-call utilities suite (`user/posix_ext_utils/` ->
`/bin/xutils`: `sed`, `awk` with soft-float-free 64-bit fixed-point decimal
arithmetic, `find` with `-exec {} +` and `-L` loop detection, `xargs`,
Myers-SES `diff`, and `ustar`/`cpio` `pax` with `-s` and path-traversal
hardening) completes Milestone 10
([ADR-0187](adr/0187-specialized-posix-utilities-xutils.md), `posix-ext-utils`,
`test-qemu-posix-ext-utils`). Under `SOM-28`, Milestone 11 Phase 1 delivers the
machine-audited versioned POSIX.1-2024 capability matrix
([`posix-2024-capability-matrix.md`](conformance/posix-2024-capability-matrix.md),
[`posix-2024-capability-matrix.json`](conformance/posix-2024-capability-matrix.json)),
explicit `<unistd.h>` `_POSIX_*` feature-test macros and `sysconf(_SC_*)`
runtime profile (honestly marking unclaimed/unimplemented groups `-1` and
leaving `_XOPEN_UNIX` undefined), missing Issue 8 symbols (`S_TYPEIS*`,
`pthread_rwlock_clock{rd,wr}lock`, `_Fork`), automated matrix and
zero-private-header verification (`tools/check_posix_conformance.py`,
`tests/host/test_check_posix_conformance.py`), and the dual-target unchanged
representative POSIX.1-2024 workload (`tests/qemu/posix_conformance_workload.c`,
passing identically as both the host ASan/UBSan `posix-conformance-workload`
CTest and the RISC-V64 QEMU `test-qemu-posix-conformance` gate with exact
`resources=baseline`), establishing a verified POSIX.1-2024 subprofile baseline
with `SOM-01`..`SOM-27` complete while honestly tracking the remaining mandatory
Base rows (`NYI-01`..`NYI-08`) and option `subprofile_gaps` open before full
[ADR-0081](adr/0081-complete-posix-compatible-system-goal.md) complete-POSIX
exit ([ADR-0188](adr/0188-posix-2024-conformance-matrix-and-workload-gate.md)).
The first post-matrix mandatory Base closure delivers the POSIX.1-2024 dynamic
linker (`<dlfcn.h>`: `dlopen`, `dlsym`, `dlclose`, `dlerror`) loading real
Clang/LLD `-fPIC -shared` RISC-V64 ELF64 `ET_DYN` shared objects over strict
W^X Sv39 VM pages with RELRO, `fence.i`, `DT_NEEDED`, constructors/destructors,
`RTLD_LOCAL`/`RTLD_GLOBAL`/`RTLD_DEFAULT`/`RTLD_NEXT`, and thread-local
`dlerror()` ([ADR-0189](adr/0189-posix-dynamic-linker-dlfcn.md), `posix-dlfcn`,
`test-qemu-dlfcn`). The second post-matrix closure closes `NYI-05` with a
self-contained RV64IMAC IEEE-754 soft-float runtime, per-thread `<fenv.h>`,
`<math.h>`, `strtod`/`strtof`/`strtold`, and pure-integer `%f`/`%e`/`%g`/`%a`
formatting ([ADR-0190](adr/0190-posix-math-fenv-and-ieee754-softfp.md),
`posix-math`, `test-qemu-math`). The third post-matrix closure closes `NYI-02`,
`NYI-03`, and all remaining option-group subprofile gaps (`THR`, `TMR`, `MSG`,
`SHELL`) with realtime signals `SIGRTMIN..SIGRTMAX`, `sigqueue`/`sigpending`/
`sigwait`/`sigwaitinfo`/`sigtimedwait`, `SIGEV_THREAD` timers and message
queues, robust mutexes (`PTHREAD_MUTEX_ROBUST`/`EOWNERDEAD`/`ENOTRECOVERABLE`),
and `system()`/`popen()`/`pclose()`
([ADR-0191](adr/0191-posix-realtime-signals-sigev-thread-robust-mutex-and-shell-libc.md),
`pm-coordinator`, `posix-libc`, `test-qemu-rt-signals`). The fourth post-matrix
closure closes `NYI-01` with complete `<aio.h>` Asynchronous I/O (`AIO`,
`_POSIX_ASYNCHRONOUS_IO = 202405L`, `aio_read`, `aio_write`, `aio_fsync`,
`aio_error`, `aio_return`, `aio_cancel`, `aio_suspend`, `lio_listio`)
([ADR-0192](adr/0192-posix-asynchronous-io.md), `posix-libc`, `test-qemu-aio`).
The fifth post-matrix closure closes `NYI-08` by raising `OPEN_MAX`/`FOPEN_MAX`
and VFS descriptor capacity to 32 (with 32-bit VFS poll masks), `_SC_CHILD_MAX`
to 48, `SEM_NSEMS_MAX` to 256, `PTHREAD_KEYS_MAX` to 128 (lazy per-thread TLS),
`PTHREAD_THREADS_MAX` to 64, and `HOST_NAME_MAX` to 255
([ADR-0193](adr/0193-posix-minimum-ceilings-and-32-descriptor-vfs-poll.md),
`vfs-core`, `posix-conformance-workload`, `test-qemu-posix-conformance`). The
sixth post-matrix closure closes `NYI-04` with portable calendar broken-down
time and POSIX `TZ` evaluation (`struct tm`, `tzset`, `gmtime`/`gmtime_r`,
`localtime`/`localtime_r`, `mktime`/`timegm`, `strftime`, `asctime`/`ctime`,
`difftime`, `clock`, `timespec_get`), cancellation-safe recursive `<stdio.h>`
stream locking (`flockfile`/`ftrylockfile`/`funlockfile`/`*_unlocked`),
`rand_r`, `getlogin`/`getlogin_r`, and `_POSIX_THREAD_SAFE_FUNCTIONS = 202405L`
(`TSF` complete)
([ADR-0194](adr/0194-posix-calendar-time-stdio-locking-and-thread-safe-functions.md),
`posix-time`, `posix-conformance-workload`, `test-qemu-posix-conformance`). The
seventh post-matrix closure closes `NYI-06` with `C.UTF-8` locale and `locale_t`
/ `<langinfo.h>` (`nl_langinfo(CODESET)`), strict UTF-8 and single-byte
`<wchar.h>` / `<wctype.h>` / `<stdlib.h>` multibyte and wide stdio surfaces,
and Unicode-pivoted `<iconv.h>` character-set conversion across UTF-8, ASCII,
ISO-8859-1, ISO-8859-15, UTF-16*, UTF-32*, and UCS-2*
([ADR-0195](adr/0195-posix-wchar-wctype-iconv-and-utf8-locale.md),
`posix-wchar-iconv`, `posix-conformance-workload`, `test-qemu-posix-conformance`).
The eighth post-matrix closure delivers the remaining `/bin/sh` Base builtins
(`getopts`, `times`, `type`, `hash`, `alias`, `unalias`) and adds the
pure-POSIX multi-call suites `/bin/lutils` (`ed`, `bc`, `m4`, 22 pages) and
`/bin/butils` (48 remaining mandatory Base text, binary, formatting,
filesystem, terminal, locale, process, and spool/mail utilities, 30 pages),
narrowing `NYI-07` to `NYI-07b` (service-backed `df` `statvfs` and
`nice`/`renice` priority) while retaining honest `SOM-28: subprofile_verified`
tracking per ADR-0081
([ADR-0196](adr/0196-complete-posix-2024-base-utilities-and-full-conformance.md),
`posix-shell`, `posix-lang-utils`, `posix-base-utils`,
`test-qemu-posix-shell`, `test-qemu-posix-lang-utils`,
`test-qemu-posix-base-utils`).

The ninth post-matrix closure closes `NYI-07b` by adding service-backed
filesystem statistics (`<sys/statvfs.h>`, `statvfs()`, `fstatvfs()` over
`VFS`/`RAMFS`/`MFS`) and kernel/PM-backed scheduling priority
(`micros_thread_set_priority()`, `MICROS_PM_CONTROL_SET_PRIORITY` strictly
confined to application priorities `[9..15]` centered at `12` below static
services at `8`, `MICROS_PM_MESSAGE_PRIORITY`, `nice()`, `getpriority()`,
`setpriority()`), wiring `/bin/butils` `df`, `nice`, and `renice` to live
server interfaces while honestly retaining `SOM-28: subprofile_verified` and
enumerating the remaining mandatory Base audit items `NYI-10`..`NYI-13` per
ADR-0081
([ADR-0197](adr/0197-statvfs-process-priority-and-complete-posix-2024-conformance.md),
`scheduler-core`, `pm-coordinator`, `ramfs-core`, `mfs-core`, `vfs-core`,
`vfs-mfs`, `posix-base-utils`, `posix-conformance-workload`,
`test-qemu-posix-base-utils`, `test-qemu-posix-conformance`,
`test-qemu-mfs-root`).

The tenth post-matrix closure closes `NYI-10` by adding uniform VFS
directory-descriptor (`dirfd`/`dirfd2`) resolution for all POSIX.1-2024
`*at()` interfaces (`openat`, `fstatat`, `unlinkat`, `mkdirat`, `mkfifoat`,
`renameat`, `faccessat`, `fchmodat`, `fchownat`, `lchown`, `linkat`,
`symlinkat`, `readlinkat`, `utimensat`, `futimens`, `AT_FDCWD`, `O_SEARCH`,
`O_EXEC`), real `RAMFS`/`MFS` nanosecond timestamps and `st_nlink` reported by
extended `STAT`/`FSTAT`, `fchdir()`, and atomic flag creation (`pipe2`,
`dup3`, `accept4`) ([ADR-0198](adr/0198-dirfd-at-syscalls-timestamps-and-atomic-flags.md),
`ramfs-core`, `vfs-core`, `vfs-service-core`, `vfs-mfs`, `application-client`,
`posix-libc`, `test-qemu-posix-libc`, `test-qemu-mfs-root`,
`test-qemu-sockets`); closed `NYI-11` with RV64IMAC assembly non-local
jumps (`<setjmp.h>`: `setjmp`, `longjmp`, `sigsetjmp`, `siglongjmp`) and shell
word expansion (`<wordexp.h>`: `wordexp`, `wordfree`)
([ADR-0199](adr/0199-nonlocal-jumps-and-word-expansion.md), `posix-wordexp`,
`test-qemu-rt-signals`); closed `NYI-12` with the complete ISO C17 /
POSIX.1-2024 `<stdio.h>` family (`scanf`/`fscanf`/`sscanf`/`v*scanf` with
`%m`, wide conversions, and `%n$`, `getline`/`getdelim`, `asprintf`/`vasprintf`,
`printf %n`, `freopen`, `tmpfile`/`tmpnam`, `ctermid`, `fgetpos`/`fsetpos`,
`fmemopen`/`open_memstream`, and `L_ctermid`/`L_tmpnam`/`TMP_MAX`)
([ADR-0200](adr/0200-complete-posix-stdio-scanf-memstreams.md), `posix-scanf`,
`test-qemu-posix-libc`, `test-qemu-math`); and closed `NYI-13` with the
remaining audited Issue 8 Base headers (`<endian.h>`, `<sys/endian.h>`,
`<uchar.h>`, `<nl_types.h>`, `<monetary.h>`, `<net/if.h>`, `<tar.h>`,
`<cpio.h>`, `<tgmath.h>`, complete `<inttypes.h>` `PRI*`/`SCN*` macros, and
compile-time `-D__STDC_NO_COMPLEX__=1 -D__STDC_NO_THREADS__=1`) and libc
utilities (`realpath`, `mkstemp`/`mkostemp`/`mkdtemp`, `confstr`, `getentropy`,
`strlcpy`/`strlcat`, `memmem`, `stpcpy`/`stpncpy`, `strsignal`,
`sig2str`/`str2sig`, `memccpy`, `strcoll`/`strxfrm`/`*_l`, `reallocarray`,
`qsort_r`, `posix_memalign`/`aligned_alloc`, `lldiv`,
`at_quick_exit`/`quick_exit`, `secure_getenv`,
`imaxabs`/`imaxdiv`/`wcstoimax`/`wcstoumax`, `alphasort`/`scandir`,
`<ctype.h>`/`<strings.h>` `*_l`)
([ADR-0201](adr/0201-posix-2024-issue8-headers-utilities-and-complete-conformance.md),
`posix-issue8`, `test-qemu-math`); and closed `NYI-14` with the service/runtime
Issue 8 Base interfaces (`F_OFD_GETLK`/`F_OFD_SETLK`/`F_OFD_SETLKW` open file
description locks, `MSG_CMSG_CLOFORK`, `posix_getdents`/`struct posix_dent`,
`fexecve`, `waitid`/`idtype_t`/`WNOWAIT`/`CLD_*`,
`getresuid`/`getresgid`/`setresuid`/`setresgid`, `dladdr`/`Dl_info_t`,
`O_TTY_INIT`, and `posix_close`/`POSIX_CLOSE_RESTART`)
([ADR-0202](adr/0202-posix-2024-service-runtime-issue8-interfaces.md),
`vfs-core`, `pm-coordinator`, `posix-dlfcn`, `test-qemu-dlfcn`,
`test-qemu-rt-signals`); and closed `NYI-15` with complete `<wchar.h>` wide
formatted I/O (`fwprintf`/`wprintf`/`vfwprintf`/`vwprintf`,
`fwscanf`/`wscanf`/`swscanf`/`vfwscanf`/`vwscanf`/`vswscanf`),
`open_wmemstream`, and wide locale helpers
(`wcscoll_l`/`wcsxfrm_l`/`wcscasecmp_l`/`wcsncasecmp_l`) (`posix-wstdio`,
`test-qemu-aio`); and closed the final mandatory Issue 8 Base gap `NYI-16`
with `<libintl.h>` binary `.mo` message-catalog localization and `Plural-Forms`
evaluation, the five Base message utilities (`gencat`, `msgfmt`, `xgettext`,
`gettext`, `ngettext` in `/bin/lutils`), `psignal`/`psiginfo`, `strftime_l`,
`getsubopt`, all remaining `<errno.h>` Base error constants, `_POSIX_V8_*`/
`_SC_V8_*`/`_CS_POSIX_V8_*`/`_CS_V8_ENV`, and `<netdb.h>` database iterators
([ADR-0203](adr/0203-posix-2024-libintl-message-utilities-and-complete-conformance.md),
`posix-libintl`, `posix-lang-utils`, `test-qemu-posix-lang-utils`), achieving
full audited IEEE Std 1003.1-2024 Base conformance (`conformance_scope:
"posix_2024_complete"`, `SOM-28: "complete"`, `28/28` SOMs complete, zero
`not_yet_implemented` rows, zero `subprofile_gaps`) per
[ADR-0081](adr/0081-complete-posix-compatible-system-goal.md).

| Area | Current boundary | Detailed owner |
| --- | --- | --- |
| Platform, memory, objects and protected communication | Implemented and exercised by native and QEMU gates; all 72 pre-node-Q B01-B12 baseline runtime corrections through `LIFE02` ([ADR-0208](adr/0208-tty-and-ramfs-hot-path-baseline-closure.md), [ADR-0209](adr/0209-vfs-hot-path-and-endpoint-indexing-closure.md), [ADR-0210](adr/0210-lifecycle-plan-reuse-and-streaming-elf-loader.md)) plus `B04-F005`/`SOM-24` ([ADR-0181](adr/0181-receiver-owned-ipc-filters-and-timed-receive.md)) are merged | [System overview](architecture/system-overview.md) |
| Static services and executable lifecycle | Implemented through the six-service ELF-spawn integration (`test-qemu-elf-spawn`) and scaled to the 12-slot bootstrap ABI / 11-service full-OS manifest ([ADR-0223](adr/0223-unified-11-service-resilient-control-plane.md)) | [ELF-spawn evidence](architecture/elf-spawn-integration.md) |
| Production init, shell and commands (v0.1) | Implemented and passing (`test-qemu-shell`), with all seven B13 findings fixed (`micros_bounded_sort`, alias-safe stage-once `write_all`, streaming `echo`, adjacent-dup `ls`, binary parent lookup `ps`, non-quadratic PM snapshot) | [Node-Q contract](architecture/init-shell.md) |
| Contract-first verification | ADR-0147 retired brittle lexical-offset source rewriting, frozen file-list layout locks, and the custom Python stack prover; compiler-native `-Wframe-larger-than` protects target stack bounds | [ADR-0147](adr/0147-pragmatic-delivery-and-v0-1-unblocking.md) |
| Remaining MINIX baseline items | All 80 audited runtime findings (72 B01-B12 + 7 B13 + B04-F005) are closed; only the three acceptance-only barrier nodes (`BASE01`, `STACK13`, `RECERT01`) remain non-blocking historical backlog under ADR-0147 | [Correction register](research/minix-complete-baseline-findings-and-correction-dag.md#current-correction-progress) |
| Resilient control plane, storage and POSIX | Milestones 7-11 (`SOM-01`..`SOM-28`, `28/28` complete, `conformance_scope: "posix_2024_complete"`, `_XOPEN_UNIX = 1`): `DS`/`SCHED`/`RS`/`IRQ`, `BLK`/`MFS`/`MFS root`, all 84 `include/posix/` headers (76 POSIX.1-2024/XSI + 8 `sys/*` extension headers; 85 files installed into `/usr/include` including `micros/load_info.h`), 28 System Interfaces families, 35 complete Option Groups including `XSI`/`XSI_CRYPT`/`XSI_SHM` (zero `subprofile_gaps`, zero `not_yet_implemented` rows, `XSI-01` closed), 13 pure-POSIX shell/utility/compiler/networking/toolchain/auth/SSH/debugging suites (`/bin/sh`, `/bin/putils`, `/bin/xutils`, `/bin/butils`, `/bin/lutils`, `/bin/dutils`, `/bin/c17`, `/bin/lyutils`, `/bin/nutils`, `/bin/tutils`, `/bin/autils`, `/bin/sshutils`, `/bin/dbgutils`) plus `/bin/ps` (14 matrix rows, 183 `/bin` entries), and the machine-audited [POSIX.1-2024 capability matrix](conformance/posix-2024-capability-matrix.md) with dual-target unchanged workload (`posix-conformance-workload`, `posix-spawn`, `posix-xsi`, `posix-dev-utils`, `posix-c17`, `posix-tool-utils`, `posix-auth-utils`, `posix-lex-yacc`, `posix-net-utils`, `posix-tls-utils`, `posix-ssh-utils`, `posix-dbg-utils`, `test-qemu-posix-conformance`, `test-qemu-posix-dev-utils`, `test-qemu-os-full`, [ADR-0188](adr/0188-posix-2024-conformance-matrix-and-workload-gate.md)..[ADR-0203](adr/0203-posix-2024-libintl-message-utilities-and-complete-conformance.md), [ADR-0211](adr/0211-posix-2024-optional-system-option-groups.md)..[ADR-0251](adr/0251-network-namespaces-veth-and-stateful-nat.md)) | [Capability matrix](conformance/posix-2024-capability-matrix.md) and [Staged omissions](research/posix-staged-omission-manifest.md) |
| Post-conformance platform extensions | Multi-hart RISC-V64 SMP microkernel foundation ([ADR-0204](adr/0204-multi-hart-smp-microkernel-foundation.md)), fine-grained rank-ordered SMP kernel lock hierarchy, BKL-free fast paths, `/proc/lockstat`, and per-thread/process CPU affinity (`sched_setaffinity`/`sched_getaffinity`/`sched_getcpu`, `/bin/taskset`, [ADR-0249](adr/0249-fine-grained-smp-locks-and-cpu-affinity.md)), true 1:1 preemptive kernel-scheduled multi-hart POSIX threads and futexes ([ADR-0205](adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md), `test-qemu-smp`, `test-qemu-pthread`), VirtIO-Net MMIO v2 + isolated user-space `NET` dual-stack TCP/IPv4/IPv6/RAW/DNS server with stateful firewall, WireGuard L3 VPN (`wg0`), network namespaces (`CLONE_NEWNET`), `veth` pairs, L3 forwarding, and stateful SNAT/DNAT NAT ([ADR-0206](adr/0206-virtio-net-user-space-tcpip-ipv6-raw-sockets.md), [ADR-0242](adr/0242-net-stateful-firewall-dynamic-routing-and-ctl.md), [ADR-0246](adr/0246-wireguard-l3-vpn-tunnel-and-wg-utility.md), [ADR-0251](adr/0251-network-namespaces-veth-and-stateful-nat.md), `net-control`, `net-core`, `net-wg`, `net-ns-nat`, `net-model`, `vfs-net`, `test-qemu-net`), loopback block devices (`/dev/loop0..3`) and `MCRYPT1` ChaCha20-Poly1305 AEAD authenticated encrypted volumes (`/dev/mapper/*`, secondary `mount -t mfs`, `/proc/blk`, `<sys/blkdev.h>`, `/bin/losetup`, `/bin/cryptsetup`, [ADR-0250](adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md), `blk-crypt`), and the unified 11-service self-hosting 4-hart SMP + persistent MFS + VirtIO-Net + `DS`/`SCHED`/`RS` resilient full-POSIX OS image shipping `/bin/sh` (`user/posix_sh/`), all 183 `/bin` utilities/hardlinks, the native RISC-V64 C17 compiler (`/bin/c17`, `/bin/cc`, `/lib/ld.so`, `/lib/crt0.elf`) with IEEE-754 `float`/`double` soft-float codegen, `<math.h>` exports, `.a` static archive linking, `-shared -fPIC` ELF64 `ET_DYN` shared-library emission, default ELF64 PIE (`ET_DYN` + `PT_INTERP` + Full RELRO) and `DT_NEEDED` dynamic linking under ChaCha20 ASLR, binary/archive, compression, containment, system-ops, MFS v2, swap, container, affinity, and block-crypto utilities (`/bin/tutils`: `ar`, `nm`, `strings`, `strip`, `gzip`, `gunzip`, `zcat`, `tar`, `sha256sum`, `base64`, `free`, `reboot`, `poweroff`, `halt`, `top`, `syslogd`, `crond`, `crontab`, `chroot`, `mkfs.mfs`, `fsck.mfs`, `shutdown`, `mkswap`, `swapon`, `swapoff`, `hostname`, `unshare`, `nsenter`, `cgctl`, `taskset`, `losetup`, `cryptsetup`), native `#!` shebang execution and `/etc/rc` + `/etc/rc.d/*` boot/shutdown orchestration, interactive `/bin/sh` VT100 line editing/tab completion/history (`history`, `fc`), multi-user authentication & admin utilities (`/bin/autils`: `login`, `passwd`, `su`, `sudo`, `visudo`, `useradd`, `userdel`, `groupadd` over `0600` `/etc/shadow` SHA-256 `crypt()`, `0440` `/etc/sudoers`, and sticky `1777` `/tmp`), `lex`/`yacc` (`/bin/lyutils`), dual-stack networking utilities, TLS 1.3/HTTPS, X.509v3 PKI, DNS/NTP, VPN, netns/NAT & daemons (`/bin/nutils`: `ping`, `host`, `nc`, `httpget`, `httpd`, `rlogind`, `ifconfig`, `netstat`, `certgen`, `arp`, `route`, `dig`, `ntpdate`, `fwctl`, `wg`, `ip`), and modern pure-POSIX SSH-2 & SFTP v3 suite (`/bin/sshutils`: `ssh`, `sshd`, `ssh-keygen`, `sftp`, `scp` using X25519, Ed25519, and `chacha20-poly1305@openssh.com`), plus pure-POSIX RISC-V64 debugging, binary analysis, dynamic-dependency inspection, statistical profiling & sandboxing suite (`/bin/dbgutils`: `strace`, `readelf`, `objdump`, `mdb`, `perf`, `vmstat`, `ldd`, `sandbox` over `PTRACE_SYSCALL`, W^X-safe `PTRACE_POKETEXT`, RV64IMAC disassembly, ELF64 `ET_CORE` analysis, live multi-hart kernel/VM/scheduler telemetry, and `pledge`/`unveil`/`NO_NEW_PRIVS` sandboxing), backed by scaled MFS v2 (`1024` inodes, double-indirect files, LRU block cache), lifted VFS `256`-vnode hashed cache with first-class `/dev` character/block devices (`/dev/null`, `/dev/zero`, `/dev/full`, ChaCha20 CSPRNG `/dev/urandom`, `/dev/random`, `/dev/loop0..3`, `/dev/mapper/*`) and `/proc` virtual filesystem (including live `/proc/blk`, `/proc/lockstat`, `/proc/cgroups`, `/proc/<pid>/{status,limits,maps,ns,cgroup}`, `/proc/sys/kernel/{hostname,randomize_va_space}`, `/proc/stat`, `/proc/vmstat`, `/proc/swaps`, `/proc/sys/vm/reclaim_limit`, `/proc/perf/{stat,samples,ctl}`, `/proc/services` control-plane telemetry from `DS`, `SCHED`, and `RS`, plus `/proc/net/{arp,conntrack,ctl,dev,fw,nat,netns,route,tcp,udp,wg}` from `NET`), elastic virtual memory (`VM -> BLK` demand-paged swapfile overcommit, hardware-observed Sv39 Clock reclamation, true `mlock`/`mlockall` pinning, and deterministic `SIGKILL` OOM killer), OS containers (UTS/PID/Mount/Network namespaces, `unshare`/`setns`/`sethostname`, cgroup v2 `pids.max`/`memory.max`/`cpu.weight`, `/proc/{sys/kernel/hostname,cgroups,self/ns,self/cgroup}`, and `/bin/{hostname,unshare,nsenter,cgctl}`), and all 84 `include/posix/` headers (76 POSIX.1-2024/XSI + 8 `sys/*` extension headers, 85 files installed in `/usr/include` including `micros/load_info.h`) on an 8 MiB persistent disk ([ADR-0207](adr/0207-lifted-elf-spawn-limits-and-unified-os-image.md), [ADR-0214](adr/0214-unified-full-posix-os-userland.md), [ADR-0215](adr/0215-native-riscv64-c17-compiler-and-self-hosting.md), [ADR-0216](adr/0216-posix-lex-and-yacc-utilities.md), [ADR-0218](adr/0218-posix-networking-utilities-suite.md), [ADR-0219](adr/0219-scaled-mfs-v2-block-cache-and-sdk.md), [ADR-0220](adr/0220-vfs-character-devices-and-procfs.md), [ADR-0221](adr/0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0222](adr/0222-multi-user-authentication-and-account-admin-utilities.md), [ADR-0223](adr/0223-unified-11-service-resilient-control-plane.md), [ADR-0224](adr/0224-network-daemons-httpd-and-rlogind.md), [ADR-0225](adr/0225-c17-ieee754-floating-point-and-math-exports.md), [ADR-0226](adr/0226-gzip-deflate-and-shell-line-editing.md), [ADR-0227](adr/0227-c17-full-sdk-selfhosting-and-c17-features.md), [ADR-0228](adr/0228-live-rs-self-healing-service-supervision.md), [ADR-0229](adr/0229-modern-unix-essentials-and-live-memory-telemetry.md), [ADR-0230](adr/0230-proc-net-and-system-introspection-utilities.md), [ADR-0231](adr/0231-chacha20-csprng-and-modern-ssh2-suite.md), [ADR-0232](adr/0232-pure-posix-tls13-x509-and-https.md), [ADR-0233](adr/0233-pure-posix-sftp-v3-and-scp.md), [ADR-0234](adr/0234-system-operations-syslogd-crond-and-crontab.md), [ADR-0235](adr/0235-vfs-chroot-and-sticky-directory-protections.md), [ADR-0236](adr/0236-mfs-v2-administration-mkfs-and-fsck.md), [ADR-0237](adr/0237-shebang-exec-rc-boot-and-graceful-shutdown.md), [ADR-0238](adr/0238-proc-net-arp-route-dig-and-ntpdate.md), [ADR-0239](adr/0239-cross-service-rlimit-enforcement-and-ulimit.md), [ADR-0240](adr/0240-live-syscall-tracing-wx-text-patching-and-debugging-toolchain.md), [ADR-0241](adr/0241-dynamic-vfs-mounts-tmpfs-bind-and-mount-security.md), [ADR-0242](adr/0242-net-stateful-firewall-dynamic-routing-and-ctl.md), [ADR-0243](adr/0243-kernel-perf-profiler-and-live-vm-sched-telemetry.md), [ADR-0244](adr/0244-chacha20-aslr-pie-executables-and-dynamic-linker.md), [ADR-0245](adr/0245-pledge-unveil-sandboxing-and-sudo-delegation.md), [ADR-0246](adr/0246-wireguard-l3-vpn-tunnel-and-wg-utility.md), [ADR-0247](adr/0247-elastic-virtual-memory-swap-clock-reclaim-and-oom.md), [ADR-0248](adr/0248-os-containers-namespaces-and-cgroups.md), [ADR-0249](adr/0249-fine-grained-smp-locks-and-cpu-affinity.md), [ADR-0250](adr/0250-loopback-block-devices-and-authenticated-encrypted-volumes.md), [ADR-0251](adr/0251-network-namespaces-veth-and-stateful-nat.md), `net-ns-nat`, `blk-crypt`, `smp-lock`, `container`, `vm-swap`, `net-wg`, `sandbox`, `posix-c17`, `posix-ssh-utils`, `posix-dbg-utils`, `posix-tls-utils`, `posix-tool-utils`, `posix-auth-utils`, `posix-lex-yacc`, `posix-net-utils`, `build-os-full-image`, `test-qemu-os-full`) | [System overview](architecture/system-overview.md) and [Testing strategy](testing-strategy.md) |

Milestone checklists below are acceptance requirements, not claims that a
milestone is complete because code or a design exists. Exact historical
commands, trees and reviews remain in Git history and the original PRs.

## v0.1 completion goal

Current validation policy is defined by the
[testing strategy](testing-strategy.md), not by earlier task-specific
producer or retirement ceremonies.

`micros` v0.1 is complete when a clean checkout builds with the documented
LLVM/LLD/CMake/Ninja toolchain, boots under RISC-V64 QEMU `virt` through
OpenSBI, and reaches a shell that runs `echo`, `cat`, `ls`, and `ps`.

The system must enforce user isolation and preemption and must include
generation-aware IPC, one-shot reply rights, privilege profiles, direct grants,
the static launcher, VM, PM, TTY, RAMFS, VFS, ELF spawn, init, and automated
native/QEMU/end-to-end tests.

Although v0.1 runs one user thread per process on one hart, process, thread,
endpoint, and hart state must remain distinct. No v0.1 implementation may make
multithreading or SMP require replacing the process identity, scheduler object
model, IPC reply model, or global current-execution representation.

## Long-term completion goal

Accepted
[ADR-0081](adr/0081-complete-posix-compatible-system-goal.md) defines the final
product as a complete POSIX-compatible operating system comparable in breadth
to MINIX. v0.1 remains the first integrated checkpoint, not the final feature
boundary.

Every v0.1 omission of process, thread, signal, credential, terminal, storage,
memory, IPC, networking, libc, shell-language, or utility behavior is a staged
future outcome. A mandatory requirement is conditionally inapplicable only
when POSIX itself says so and the exact condition does not hold. MINIX remains
the internal mechanism baseline; POSIX.1-2024 defines the final portable
interface and behavior.

The closed
[staged-omission manifest](research/posix-staged-omission-manifest.md) owns
every current deferral exactly once.

## Milestone 0: design baseline

### Deliverables

- architecture overview;
- MINIX dependency analysis;
- development DAG;
- testing strategy;
- initial ADR set;
- repository documentation index.

### Exit criteria

- every initial ADR is reviewed and either Accepted, revised, or Rejected;
- the shell MVP boundary is unambiguous;
- the implementation order contains no dependency cycle;
- no implementation files are committed before this gate.

## Milestone 1: reproducible boot

### Deliverables

- RISC-V cross-compilation configuration;
- linker script and boot image;
- OpenSBI/QEMU launch command;
- bounded FDT parser for memory and reserved ranges;
- UART output;
- panic path;
- deterministic test shutdown.

### Exit criteria

- a clean checkout builds with one documented command;
- QEMU prints a versioned boot marker;
- an intentional panic prints location and machine state;
- the host gates distinguish success, explicit failure, panic, unexpected exit,
  and timeout.

## Milestone 2: privileged kernel mechanisms

### Deliverables

- trap entry and exception decoding;
- timer interrupts;
- bootstrap frame allocator;
- typed bootstrap frame ownership and atomic handoff classification;
- kernel and user page tables;
- user-mode entry;
- separate process, thread, endpoint, and hart objects;
- thread execution contexts;
- preemptive round-robin scheduler.

### Exit criteria

- allocator and typed-ownership invariants pass randomized host tests;
- expected exceptions return safely;
- U-mode cannot access kernel-only pages;
- two user threads can be preempted repeatedly without register corruption.

## Milestone 3: protected communication

### Deliverables

- process slots and generation-aware endpoints;
- immutable privilege profiles;
- one-shot reply tokens bound to caller threads;
- blocking send, receive, call, reply/receive, and notification;
- deadlock-chain detection;
- direct grants and safe-copy operations;
- unified user grant syscalls;
- wired post-handoff address resolution for initial services;
- one fixed standalone service ELF and freestanding user-service runtime.

### Exit criteria

- stale endpoints and unauthorized IPC are rejected;
- every blocking transition has a tested wakeup path;
- deadlock tests terminate deterministically;
- grant direction, bounds, overflow, endpoint, and lifetime checks pass;
- real U-mode grant create, revoke, and both copy directions preserve stable
  results and non-result registers;
- wired service roots retain activation, IPC-buffer, and checked-copy access
  after the irreversible ownership handoff;
- one independent user ELF has exact RX, R, and RW/NX load closure, no
  relocation or hosted-libc dependency, loader-zeroed BSS, and an external
  aligned stack;
- startup establishes the reviewed `gp`/`tp` policy, enters the no-argument C
  service function, and traps deterministically if that function returns;
- host-stub tests cover typed wrappers for operations 1 through 10, and one
  real QEMU image proves those production operations through the standalone
  runtime while preserving registers, stack state, initialized data, BSS, and
  read-only data;
- no protocol relies on raw pointers crossing an address space.

## Milestone 4: bootstrap and memory service

### Deliverables

- pointer-free, versioned embedded service manifest with seven-entry storage
  and an exact six-entry production chain;
- generated immutable references to already checked service images;
- deterministic explicit-prerequisite topology and cycle rejection;
- kernel preparation of every static root, image, stack, context, reserved
  endpoint, and held thread before launcher entry;
- bootstrap launcher with manifest-bound release authority only;
- atomic exact-profile installation, endpoint publication, and thread release;
- one exact-generation readiness call and token-bound acknowledgment;
- guest-owned readiness deadlines and stable fatal diagnostics;
- exact manifest privilege, UART-page, and IRQ-source assignments;
- irreversible launcher authority revocation after the last static service;
- VM server;
- one-way ownership handoff from bootstrap memory to VM.

### Exit criteria

- manifest validation rejects unknown versions, malformed entries, missing
  profiles or images, invalid resource fields, missing prerequisites, and
  cycles before manifest-directed service mutation;
- capacity-seven consumers agree on the exact 128-byte service configuration
  and 364,704-byte VM boot-information offsets, active counts, zero tails, and
  digest extent;
- launcher order is deterministic and independent from source array order;
- unreleased endpoints remain hidden and held services remain off ready queues;
- release installs only the exact named immutable profile and publishes one
  endpoint generation atomically with exact scheduler admission;
- malformed, foreign, early, duplicate, and stale readiness cannot release a
  dependent;
- a missing readiness response fails inside the guest with the exact service
  identity and no host-timeout dependence;
- failure before publication preserves or rolls back hidden state, while
  failure after publication is fatal with no recovery fallback;
- VM's generic ready transition follows the irreversible ownership handoff;
- TTY release and readiness retain the ADR-0012 begin/commit gates;
- final completion holds the launcher, clears the exact controller binding,
  and makes bootstrap authority impossible to reintroduce while its retained
  source-only endpoint rejects new destinations until later teardown;
- every usable physical frame has exactly one owner;
- user mapping changes after handoff require VM authority;
- VM's complete fault-handling working set remains wired;
- VM failure while launcher bootstrap is running is a fatal bootstrap error;
  after launcher sealing, VM self-fault uses its exact non-bootstrap fatal
  diagnostic and never recurses into VM.

## Milestone 5: core user-space services

### Deliverables

- PM with application identity, hidden process reservation, spawn metadata,
  exit, zombie, wait, and rollback;
- interrupt-driven TTY with early-console and PLIC handoff;
- RAMFS;
- VFS with descriptors, a synthetic console object, pathname routing, and a
  root mount.

### Exit criteria

- PM starts through the static launcher after VM handoff and receives one
  exact bootstrap-sealed runtime event;
- semantic PIDs, parent/child relationships, init reparenting, zombie
  retention, exact-child and any-child wait, and one-shot wait replies pass a
  deterministic native model;
- PM's initial kernel authority can reserve and abort only one empty hidden
  process, releases every live reservation resource without changing
  endpoint/scheduler/ownership state, and leaves exactly one consumed process
  generation and transaction stale;
- no Milestone 5 PM outcome claims a successful spawn or allocates post-handoff
  user memory before the reviewed VM mapping protocol;
- TTY release follows console begin and one exact VM-installed UART device
  leaf, while TTY readiness follows ownership commit;
- one guest-owned manifest deadline covers the complete console begin through
  readiness sequence without a pre-release timeout gap;
- PLIC source 10 remains in service from kernel claim through exact TTY
  acknowledgment after its low-level callback and before foreground
  input/completion work;
- deterministic QEMU input and output prove canonical CR/LF and erase
  processing, empty-to-nonempty transmit start, interrupt-driven
  receive/transmit, and no routine kernel UART output after begin;
- service protocols reject malformed types and payload lengths;
- client termination releases server-owned state;
- terminal data and file data use exact-direction grants;
- non-transitive data paths use bounded resident bounce buffers;
- init receives working descriptors 0, 1, and 2 without RAMFS device nodes;
- RAMFS validates a reproducible seed before readiness and accepts one exact
  VFS mount;
- RAMFS generation, parent/name, link/reference, block ownership, sparse-file,
  capacity, and failure-atomic invariants pass deterministic native tests;
- a replayable RAMFS model covers at least 8,192 mixed mount, namespace, I/O,
  directory-cursor, release, malformed, stale, capacity, and grant-failure
  transitions;
- one QEMU integration proves the real RAMFS service's seed lookup, writable
  sparse file, complete-record directory cursor, exact grants, balanced
  references, VFS readiness, launcher sealing, and TTY-routed pass marker;
- VFS resolves absolute and relative paths and enforces exact process-local
  descriptor ownership;
- shared open-file descriptions own regular-file offsets and directory
  cursors, while vnode-local and RAMFS reference counts remain balanced;
- application read destinations are completely prevalidated before a
  consuming TTY hop;
- non-copying grant validation preserves checked-copy error precedence, and
  global second-hop grant exhaustion returns `NO_SPACE` without backend
  submission;
- file and terminal data cross application-to-VFS and VFS-to-backend grants
  through resident pages without transitive authority;
- complete RAMFS directory records become complete fixed application records
  with no exposed backend handle;
- pending console reads/writes, completions and cancellation leave
  the VFS receive loop available, including exact
  `CANCEL/REQUEST -> COLLECT/OK` cleanup;
- a replayable VFS model covers at least 8,192 mixed lifecycle, descriptor,
  path, I/O, directory, console, malformed, capacity, and injected-failure
  transitions; and
- one isolated QEMU application probe proves both grant hops, descriptor
  access, absolute/relative routing, translated directories, canonical console
  input, TTY output, a no-authority resident-output drain barrier, zero live
  grants, and clean launcher sealing without claiming production spawn.

## Milestone 6: shell MVP

Milestone 6 is internally gated. The ELF spawn path is implemented and
reviewed first with an isolated dynamic PID-1 fixture and child application.
Production init, shell policy, and commands begin only after that fixture
proves failed-spawn rollback, successful activation, normal exit, wait, and
complete child-resource release.

### Deliverables

- ELF-spawn gate:
  - bounded static RISC-V ELF loading;
  - post-handoff VM allocation, scratch initialization, mapping, freeze,
    rollback, and release for one reserved child;
  - target-proven VM scratch preemption, inactive-root validation,
    reactivation, and stale-translation removal;
  - PM/VFS/VM spawn transaction with explicit descriptor duplication and
    complete preactivation rollback;
  - PM-only thread, endpoint, application-profile, context, and activation
    transitions;
  - separate argv/env application startup and normal-return exit;
  - RISC-V instruction-fetch synchronization before a child runs; and
  - deterministic dynamic-parent/child QEMU resource-baseline proof;
- shell gate:
  - production init;
  - interactive shell;
  - `echo`, `cat`, `ls`, and `ps`; and
  - automated serial end-to-end scenario.

Accepted
[ADR-0079](adr/0079-production-init-shell-and-basic-commands.md) and the
[node-Q architecture](architecture/init-shell.md) define this shell gate.
The bounded outcome uses the existing direct spawn/wait path: PM creates PID 1
after bootstrap sealing, init restarts one console shell, the shell executes
foreground application commands, and PM publishes an application-only process
snapshot for `ps`. Fork, signals, getty/login, full shell grammar, pipes,
redirection, job control, and static-service enumeration remain later work.

### Exit criteria

- the ELF-spawn gate proves one post-freeze failed spawn leaves no resource,
  one valid child receives exact argv/env and descriptors, and child
  exit/wait returns to the post-init baseline;
- a QEMU component preempts VM with the scratch leaf present, activates a
  distinct Sv39 root, reactivates VM through the ordinary scheduler path, and
  proves `SCRATCH_COMMIT` removes both the PTE and usable translation;
- the complete system boots from a clean build;
- the required command scenario succeeds without manual timing assumptions;
- process exit and wait leave no process, frame, descriptor, or inode leak;
- repeated scenario runs produce the same externally visible result.

## Milestone 7: resilient control plane

### Deliverables

- DS endpoint publication;
- user-space scheduler policy;
- RS lifecycle management;
- service crash injection and restart.

### Exit criteria

- service identity changes invalidate stale endpoints;
- dependencies observe a controlled restart notification;
- injected restart tests preserve or explicitly discard state according to the
  service contract;
- bootstrap-only authority is not reintroduced.

## Milestone 8: persistent storage

### Deliverables

- VirtIO block layer;
- persistent filesystem with POSIX metadata and link semantics;
- durable mount and recovery boundaries;
- [asynchronous file-backed VM interface](adr/0154-asynchronous-file-backed-vm.md).

### Exit criteria

- file data and metadata survive deterministic reboot scenarios;
- pathname, permission, link, timestamp, locking, and descriptor behavior map
  to the POSIX capability matrix;
- VFS/VM file-backed cycles use an explicit asynchronous protocol.

## Milestone 9: POSIX system semantics

### Deliverables

- `fork`, complete `exec`, process groups, sessions, and job control;
- MINIX-baseline copy-on-write fork mappings and write-fault separation;
- POSIX threads and synchronization;
- signals, clocks, timers, credentials, users, and groups;
- pipes, FIFOs, shared memory, memory mapping, and required IPC;
- complete terminal and pseudo-terminal behavior; and
- sockets and required networking interfaces;
- public POSIX headers, libc entry points, error/`errno` behavior, and ABI
  wrappers delivered with each interface family.

### Exit criteria

- every unconditional mandatory System Interfaces row has deterministic
  evidence, and every conditionally mandatory row passes when its
  standard-defined condition holds;
- deferred v0.1 substitutions are removed without weakening the MINIX
  structural/algorithmic baseline;
- fork copy-on-write sharing, write-fault isolation, and release pass native
  and target evidence;
- representative multithreaded and multiprocess applications run unchanged.

## Milestone 10: POSIX shell and utilities

### Deliverables

- complete POSIX shell language;
- mandatory utilities;
- remaining shell/utility-facing libc and userland support;
- explicitly reviewed userland provenance and maintenance policy.

### Exit criteria

- shell grammar, expansion, redirection, pipelines, jobs, and scripts pass
  conformance evidence;
- mandatory utilities pass their capability-matrix rows;
- representative third-party POSIX source builds without project-private
  source changes.

## Milestone 11: complete POSIX conformance

### Deliverables

- versioned POSIX.1-2024 capability matrix;
- claimed option-group profile;
- complete native, QEMU, integration, shell/utility, and application evidence.

### Exit criteria

- every unconditional mandatory row, every applicable conditionally mandatory
  row, and every claimed optional/XSI group passes;
- no required behavior exists only in prose;
- independent review finds no unsupported complete-compatibility claim.

## Further platform milestones

These require separate ADRs and remain outside the QEMU `virt` target:

- physical RISC-V hardware and board-specific physical device drivers (4-hart
  QEMU `virt` SMP is implemented and verified under
  [ADR-0204](adr/0204-multi-hart-smp-microkernel-foundation.md),
  [ADR-0205](adr/0205-kernel-scheduled-threads-and-multi-hart-pthreads.md), and
  [ADR-0249](adr/0249-fine-grained-smp-locks-and-cpu-affinity.md)).

## Major risks

| Risk | Consequence | Mitigation |
| --- | --- | --- |
| Hidden bootstrap cycle | A service cannot start without one of its successors | Validate explicit manifest prerequisites, reject cycles, and release in one deterministic topological order |
| ABI churn | Every service changes at once | Accept endpoint, message, and grant ADRs before service code |
| Assembly bugs | Corruption appears far from the cause | Dedicated QEMU context and trap tests with known register patterns |
| Memory ownership ambiguity | Leaks or double allocation | Central ownership ledger and assertions before/after VM handoff |
| Slow feedback | Kernel bugs become expensive to isolate | Keep pure logic host-testable and QEMU smoke tests short |
| Unbounded or accidental baseline scope | One task imports unrelated architecture or later POSIX breadth | Reproduce complete structures/algorithms through the sequential DAG; treat milestone omissions as staged, not as permission for one broad change |
| Future concurrency requires redesign | Thread or SMP work replaces process and IPC foundations | Separate process/thread/hart objects and reply rights in v0.1 |
| Silent service failure | Boot hangs without a diagnosis | Use one guest-owned counter deadline, exact service identity, and a stable fatal bootstrap record |
| Host-only assumptions | macOS build works but CI or target behavior differs | Separate host and target toolchains and test on Linux CI |
