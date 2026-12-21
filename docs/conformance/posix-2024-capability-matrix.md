# POSIX.1-2024 Capability Matrix

Generated from [`posix-2024-capability-matrix.json`](posix-2024-capability-matrix.json)
and verified automatically by `tools/check_posix_conformance.py` and
`tests/host/test_check_posix_conformance.py`.

- Schema version: `1.0`
- Target standard: `IEEE Std 1003.1-2024 (Base Specifications, Issue 8)`
- Conformance scope: `posix_2024_complete`
- Target architecture: `riscv64 (RV64IMAC, Sv39, QEMU virt + OpenSBI; single-hart v0.1 baseline and 4-hart SMP full OS)`
- Governing ADR: [ADR-0203](../adr/0203-posix-2024-libintl-message-utilities-and-complete-conformance.md)
- `_POSIX_VERSION`: `202405L` (`_POSIX2_VERSION`: `202405L`)
- `_XOPEN_UNIX` claimed: `yes`
- System interface families verified: `28`
- Claimed POSIX option groups verified: `35` (`35` complete, `0` subprofile)
- Mandatory Base rows marked `not_yet_implemented`: `0`
- Optional / XSI / conditional / future rows documented: `8`
- Staged-omission manifest (`SOM-01`..`SOM-28`): `28/28` complete (`SOM-28`: `complete`)

## Claimed Feature-Test Macros and `sysconf()` Profile

| Feature-test macro | Compile-time value | Runtime `sysconf()` query | Status |
| --- | --- | --- | --- |
| `_POSIX_VERSION` | `202405L` | `_SC_VERSION` | Claimed |
| `_POSIX2_VERSION` | `202405L` | `_SC_2_VERSION` | Claimed |
| `_POSIX_JOB_CONTROL` | `1` | `_SC_JOB_CONTROL` | Claimed |
| `_POSIX_SAVED_IDS` | `1` | `_SC_SAVED_IDS` | Claimed |
| `_POSIX_THREADS` | `202405L` | `_SC_THREADS` | Claimed |
| `_POSIX_THREAD_ATTR_STACKADDR` | `202405L` | `_SC_THREAD_ATTR_STACKADDR` | Claimed |
| `_POSIX_THREAD_ATTR_STACKSIZE` | `202405L` | `_SC_THREAD_ATTR_STACKSIZE` | Claimed |
| `_POSIX_THREAD_PROCESS_SHARED` | `202405L` | `_SC_THREAD_PROCESS_SHARED` | Claimed |
| `_POSIX_TIMERS` | `202405L` | `_SC_TIMERS` | Claimed |
| `_POSIX_MONOTONIC_CLOCK` | `202405L` | `_SC_MONOTONIC_CLOCK` | Claimed |
| `_POSIX_CLOCK_SELECTION` | `202405L` | `_SC_CLOCK_SELECTION` | Claimed |
| `_POSIX_TIMEOUTS` | `202405L` | `_SC_TIMEOUTS` | Claimed |
| `_POSIX_MAPPED_FILES` | `202405L` | `_SC_MAPPED_FILES` | Claimed |
| `_POSIX_MEMORY_PROTECTION` | `202405L` | `_SC_MEMORY_PROTECTION` | Claimed |
| `_POSIX_SHARED_MEMORY_OBJECTS` | `202405L` | `_SC_SHARED_MEMORY_OBJECTS` | Claimed |
| `_POSIX_SEMAPHORES` | `202405L` | `_SC_SEMAPHORES` | Claimed |
| `_POSIX_MESSAGE_PASSING` | `202405L` | `_SC_MESSAGE_PASSING` | Claimed |
| `_POSIX_FSYNC` | `202405L` | `_SC_FSYNC` | Claimed |
| `_POSIX_BARRIERS` | `202405L` | `_SC_BARRIERS` | Claimed |
| `_POSIX_SPIN_LOCKS` | `202405L` | `_SC_SPIN_LOCKS` | Claimed |
| `_POSIX_READER_WRITER_LOCKS` | `202405L` | `_SC_READER_WRITER_LOCKS` | Claimed |
| `_POSIX_REGEXP` | `1` | `_SC_REGEXP` | Claimed |
| `_POSIX_SHELL` | `1` | `_SC_SHELL` | Claimed |
| `_POSIX_REALTIME_SIGNALS` | `202405L` | `_SC_REALTIME_SIGNALS` | Claimed |
| `_POSIX_ASYNCHRONOUS_IO` | `202405L` | `_SC_ASYNCHRONOUS_IO` | Claimed |
| `_POSIX_THREAD_SAFE_FUNCTIONS` | `202405L` | `_SC_THREAD_SAFE_FUNCTIONS` | Claimed |
| `_POSIX_CPUTIME` | `202405L` | `_SC_CPUTIME` | Claimed |
| `_POSIX_THREAD_CPUTIME` | `202405L` | `_SC_THREAD_CPUTIME` | Claimed |
| `_POSIX_SYNCHRONIZED_IO` | `202405L` | `_SC_SYNCHRONIZED_IO` | Claimed |
| `_POSIX_SPAWN` | `202405L` | `_SC_SPAWN` | Claimed |
| `_POSIX_MEMLOCK` | `202405L` | `_SC_MEMLOCK` | Claimed |
| `_POSIX_MEMLOCK_RANGE` | `202405L` | `_SC_MEMLOCK_RANGE` | Claimed |
| `_POSIX_V8_LP64_OFF64` | `1` | `_SC_V8_LP64_OFF64` | Claimed |
| `_POSIX_V8_LPBIG_OFFBIG` | `1` | `_SC_V8_LPBIG_OFFBIG` | Claimed |
| `_XOPEN_VERSION` | `800` | `_SC_XOPEN_VERSION` | Claimed |
| `_XOPEN_UNIX` | `1` | `_SC_XOPEN_UNIX` | Claimed |
| `_XOPEN_CRYPT` | `1` | `_SC_XOPEN_CRYPT` | Claimed |
| `_XOPEN_SHM` | `1` | `_SC_XOPEN_SHM` | Claimed |
| `_POSIX_RAW_SOCKETS` | `0` | `_SC_RAW_SOCKETS` | Runtime-determined (`sysconf()`, `202405L` with live `NET`, `-1` without `NET`) |
| `_POSIX_IPV6` | `0` | `_SC_IPV6` | Runtime-determined (`sysconf()`, `202405L` with live `NET`, `-1` without `NET`) |
| `_POSIX_PRIORITIZED_IO` | `(-1)` | `_SC_PRIORITIZED_IO` | Explicitly unclaimed (`-1`) |
| `_POSIX_TYPED_MEMORY_OBJECTS` | `(-1)` | `_SC_TYPED_MEMORY_OBJECTS` | Explicitly unclaimed (`-1`) |
| `_POSIX_V8_ILP32_OFF32` | `(-1)` | `_SC_V8_ILP32_OFF32` | Explicitly unclaimed (`-1`) |
| `_POSIX_V8_ILP32_OFFBIG` | `(-1)` | `_SC_V8_ILP32_OFFBIG` | Explicitly unclaimed (`-1`) |

## System Interfaces Capability Matrix

| ID | Area | Category | SOM IDs | ADRs | Public Headers | Native Tests | QEMU Workflows |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `POSIX-SI-01` | Base Definitions, Types, Limits, Errors, and Assertions | `posix_mandatory` | `SOM-17` | ADR-0164, ADR-0187, ADR-0193, ADR-0203 | `assert.h`, `errno.h`, `inttypes.h`, `limits.h`, `sys/types.h` | `posix-libc`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `POSIX-SI-02` | C Library Formatting, Complete Stdio (scanf/memstreams/freopen/tmpfile/getdelim/asprintf/locking), Memory Allocation, Strings, Character Classification, and CRT | `posix_mandatory` | `SOM-17` | ADR-0164, ADR-0194, ADR-0200 | `ctype.h`, `stdio.h`, `stdlib.h`, `string.h`, `strings.h` | `posix-libc`, `posix-scanf`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-math`, `test-qemu-posix-conformance` |
| `POSIX-SI-03` | Process Creation (COW fork/_Fork), Image Replacement (exec/fexecve), and Wait Lifecycle (wait/waitpid/waitid) | `posix_mandatory` | `SOM-06`, `SOM-17` | ADR-0157, ADR-0158, ADR-0164, ADR-0183, ADR-0186, ADR-0188, ADR-0202 | `unistd.h`, `sys/wait.h` | `pm-lifecycle`, `pm-coordinator`, `vm-core`, `posix-libc`, `posix-conformance-workload` | `test-qemu-exec`, `test-qemu-fork`, `test-qemu-rt-signals`, `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `POSIX-SI-04` | Process Groups, Sessions, Controlling Terminal, and Job Control | `posix_mandatory` | `SOM-07`, `SOM-13` | ADR-0161, ADR-0169, ADR-0171 | `unistd.h` | `pm-lifecycle`, `pm-coordinator`, `tty-core`, `vfs-core` | `test-qemu-job-control`, `test-qemu-termios`, `test-qemu-posix-shell` |
| `POSIX-SI-05` | Signals, Signal Masks, Handlers, and Signal-Frame Return | `posix_mandatory` | `SOM-09`, `SOM-17` | ADR-0160, ADR-0164, ADR-0170, ADR-0186, ADR-0202 | `signal.h` | `pm-lifecycle`, `pm-coordinator`, `posix-libc`, `posix-conformance-workload` | `test-qemu-signals`, `test-qemu-job-control`, `test-qemu-rt-signals`, `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `POSIX-SI-06` | Credentials, Users, Groups, and Discretionary Access Control | `posix_mandatory` | `SOM-11`, `SOM-20` | ADR-0162, ADR-0167, ADR-0194, ADR-0202 | `unistd.h`, `pwd.h`, `grp.h` | `pm-coordinator`, `vfs-core`, `posix-sysdb` | `test-qemu-credentials`, `test-qemu-rt-signals`, `test-qemu-posix-libc` |
| `POSIX-SI-07` | Clocks, Calendar Broken-Down Time, Sleeps, Interval Timers, and POSIX Timers | `posix_mandatory` | `SOM-10`, `SOM-17` | ADR-0163, ADR-0164, ADR-0183, ADR-0194 | `time.h`, `sys/time.h`, `unistd.h` | `pm-coordinator`, `posix-libc`, `posix-time`, `posix-conformance-workload` | `test-qemu-timers`, `test-qemu-ptrace-coredump`, `test-qemu-posix-conformance` |
| `POSIX-SI-08` | File Descriptors, Directory Streams, Metadata, Links, Pipes, FIFOs, and Record Locks | `posix_mandatory` | `SOM-05`, `SOM-12`, `SOM-17` | ADR-0152, ADR-0153, ADR-0156, ADR-0159, ADR-0172, ADR-0173, ADR-0174, ADR-0188, ADR-0193, ADR-0197, ADR-0198, ADR-0202 | `fcntl.h`, `dirent.h`, `stdio.h`, `sys/stat.h`, `sys/statvfs.h`, `unistd.h` | `vfs-core`, `vfs-mfs`, `ramfs-core`, `mfs-core`, `posix-libc`, `posix-conformance-workload` | `test-qemu-vfs-posix`, `test-qemu-mfs-root`, `test-qemu-rt-signals`, `test-qemu-posix-libc`, `test-qemu-posix-base-utils`, `test-qemu-posix-conformance` |
| `POSIX-SI-09` | Synchronous I/O Multiplexing (poll/ppoll/select/pselect) and Scatter-Gather I/O | `posix_mandatory` | `SOM-12`, `SOM-16`, `SOM-17` | ADR-0174, ADR-0178, ADR-0193 | `poll.h`, `sys/select.h`, `sys/uio.h` | `vfs-core`, `posix-libc`, `posix-conformance-workload` | `test-qemu-vfs-posix`, `test-qemu-sockets`, `test-qemu-posix-conformance` |
| `POSIX-SI-10` | Terminals, Termios Line Discipline, VMIN/VTIME, and Pseudo-Terminals | `posix_mandatory` | `SOM-13` | ADR-0168, ADR-0169, ADR-0170, ADR-0171 | `termios.h`, `sys/ioctl.h`, `stdlib.h`, `unistd.h` | `tty-core`, `tty-ldisc`, `vfs-core` | `test-qemu-termios` |
| `POSIX-SI-11` | Memory Mapping, Protection, Synchronization, and Shared Memory Objects | `posix_mandatory` | `SOM-04`, `SOM-14` | ADR-0154, ADR-0155, ADR-0158, ADR-0175, ADR-0247 | `sys/mman.h` | `vm-core`, `vm-dynamic`, `vm-file`, `vm-region`, `posix-conformance-workload` | `test-qemu-vm-fault`, `test-qemu-posix-libc`, `test-qemu-mfs-root`, `test-qemu-posix-conformance` |
| `POSIX-SI-12` | POSIX Semaphores and Priority Message Queues | `posix_mandatory` | `SOM-15` | ADR-0176 | `semaphore.h`, `mqueue.h` | `posix-libc`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `POSIX-SI-13` | POSIX Threads, Synchronization Primitives, TLS, Cancellation, and Scheduling Yield | `posix_mandatory` | `SOM-08` | ADR-0177, ADR-0188, ADR-0193, ADR-0205, ADR-0249 | `pthread.h`, `sched.h`, `signal.h` | `posix-libc`, `thread-control`, `smp-lock`, `posix-conformance-workload` | `test-qemu-pthread`, `test-qemu-smp`, `test-qemu-posix-conformance`, `test-qemu-os-full` |
| `POSIX-SI-14` | POSIX Sockets (AF_UNIX, AF_INET/AF_INET6 TCP/UDP, and VirtIO-Net Dual-Stack Networking) and Address Resolution | `posix_mandatory` | `SOM-16` | ADR-0178, ADR-0202, ADR-0203, ADR-0206, ADR-0242, ADR-0246, ADR-0251 | `sys/socket.h`, `sys/un.h`, `netinet/in.h`, `netinet/tcp.h`, `arpa/inet.h`, `netdb.h` | `vfs-core`, `posix-libc`, `posix-conformance-workload` | `test-qemu-sockets`, `test-qemu-rt-signals`, `test-qemu-sysroot-pie`, `test-qemu-posix-conformance` |
| `POSIX-SI-15` | Locale, Regular Expressions, Pattern Matching, Globbing, System Identity, and sysconf | `posix_mandatory` | `SOM-20`, `SOM-28` | ADR-0167, ADR-0188, ADR-0193 | `locale.h`, `fnmatch.h`, `glob.h`, `regex.h`, `sys/utsname.h`, `unistd.h` | `posix-sysdb`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `POSIX-SI-16` | Resource Usage, Resource Limits, Process Scheduling Priority, and CPU Accounting | `posix_mandatory` | `SOM-26` | ADR-0183, ADR-0197, ADR-0239 | `sys/resource.h`, `sys/times.h`, `unistd.h` | `kernel-objects`, `scheduler-core`, `pm-coordinator`, `vfs-core`, `vm-dynamic`, `posix-libc`, `posix-conformance-workload` | `test-qemu-ptrace-coredump`, `test-qemu-posix-base-utils`, `test-qemu-posix-conformance`, `test-qemu-os-full` |
| `POSIX-SI-17` | Dynamic Linking (<dlfcn.h>: ELF64 ET_DYN Shared Objects over W^X VM) | `posix_mandatory` | `SOM-17`, `SOM-28` | ADR-0189, ADR-0202 | `dlfcn.h` | `posix-dlfcn` | `test-qemu-dlfcn` |
| `POSIX-SI-18` | Floating-Point Environment (<fenv.h>), Math Library (<math.h>), strtod/strtof, and Float Formatting (%f/%e/%g/%a) | `posix_mandatory` | `SOM-17`, `SOM-28` | ADR-0190 | `fenv.h`, `math.h`, `stdlib.h` | `posix-math`, `posix-libc` | `test-qemu-math` |
| `POSIX-SI-19` | Realtime Signals, Synchronous Signal Waits, SIGEV_THREAD, Robust Mutexes, and Shell Libc Wrappers | `posix_mandatory` | `SOM-12`, `SOM-14`, `SOM-15`, `SOM-08`, `SOM-18`, `SOM-28` | ADR-0191 | `signal.h`, `pthread.h`, `errno.h`, `stdlib.h`, `stdio.h`, `time.h`, `mqueue.h` | `pm-lifecycle`, `pm-coordinator`, `posix-libc` | `test-qemu-rt-signals` |
| `POSIX-SI-20` | Asynchronous I/O (<aio.h>) | `posix_mandatory` | `SOM-08`, `SOM-12`, `SOM-17`, `SOM-28` | ADR-0192 | `aio.h`, `errno.h`, `fcntl.h`, `limits.h`, `unistd.h` | `posix-libc` | `test-qemu-aio` |
| `POSIX-SI-21` | Wide/Multibyte Characters (<wchar.h>), Wide Character Classification (<wctype.h>), Character-Set Conversion (<iconv.h>), and C.UTF-8 Locale (<langinfo.h>) | `posix_mandatory` | `SOM-17`, `SOM-20`, `SOM-28` | ADR-0195, ADR-0200 | `wchar.h`, `wctype.h`, `iconv.h`, `langinfo.h`, `locale.h`, `stdlib.h`, `errno.h`, `limits.h` | `posix-wchar-iconv`, `posix-wstdio`, `posix-conformance-workload` | `test-qemu-aio`, `test-qemu-posix-conformance` |
| `POSIX-SI-22` | Non-Local Jumps (<setjmp.h>) and Shell Word Expansion (<wordexp.h>) | `posix_mandatory` | `SOM-17`, `SOM-28` | ADR-0199 | `setjmp.h`, `wordexp.h` | `posix-wordexp` | `test-qemu-rt-signals` |
| `POSIX-SI-23` | POSIX.1-2024 Issue 8 Base Headers (<endian.h>, <uchar.h>, <nl_types.h>, <monetary.h>, <net/if.h>, <tar.h>, <cpio.h>, <tgmath.h>) and Libc Utilities | `posix_mandatory` | `SOM-17`, `SOM-28` | ADR-0201 | `endian.h`, `sys/endian.h`, `uchar.h`, `nl_types.h`, `monetary.h`, `net/if.h`, `tar.h`, `cpio.h`, `tgmath.h`, `errno.h`, `limits.h`, `unistd.h`, `stdlib.h`, `string.h`, `strings.h`, `ctype.h`, `signal.h`, `inttypes.h`, `dirent.h` | `posix-issue8`, `posix-libc` | `test-qemu-math` |
| `POSIX-SI-24` | POSIX.1-2024 Issue 8 Message Localization (<libintl.h>), Signal Printing, Suboption Parsing, strftime_l, and V8 Programming-Environment Configuration | `posix_mandatory` | `SOM-17`, `SOM-20`, `SOM-28` | ADR-0203 | `libintl.h`, `signal.h`, `time.h`, `stdlib.h`, `unistd.h` | `posix-libintl` | `test-qemu-sysroot-pie` |
| `POSIX-SI-25` | POSIX.1-2024 Optional System Option Groups: Spawn (<spawn.h>), Synchronized I/O (SIO), Memory Locking (ML/MLR), and Per-PID/Per-Thread CPU-Time Clocks (CPT/TCT) | `posix_optional` | `SOM-17`, `SOM-28` | ADR-0211 | `spawn.h`, `fcntl.h`, `unistd.h`, `sys/mman.h`, `time.h`, `pthread.h` | `posix-spawn`, `thread-control`, `pm-coordinator`, `vfs-mfs`, `vm-dynamic`, `posix-conformance-workload` | `test-qemu-posix-conformance`, `test-qemu-aio` |
| `POSIX-SI-26` | XSI Core System Interfaces: System V IPC (<sys/ipc.h>, <sys/shm.h>, <sys/sem.h>, <sys/msg.h>), File Tree Walk (<ftw.h>), System Logging (<syslog.h>), and User Accounting (<utmpx.h>) | `xsi_extension` | `SOM-17`, `SOM-28` | ADR-0212 | `sys/types.h`, `sys/ipc.h`, `sys/shm.h`, `sys/sem.h`, `sys/msg.h`, `ftw.h`, `syslog.h`, `utmpx.h` | `posix-xsi`, `posix-conformance-workload` | `test-qemu-posix-conformance` |
| `POSIX-SI-27` | Complete XSI System Interfaces (_XOPEN_UNIX): Database (<ndbm.h>), Search Tables (<search.h>), Formatted Diagnostics (<fmtmsg.h>), Pathname Manipulation (<libgen.h>), Salted crypt, *rand48/random/a64l, strptime/getdate, Bessel Functions, and lockf/swab/ffsl/ffsll | `xsi_extension` | `SOM-17`, `SOM-28` | ADR-0217 | `ndbm.h`, `search.h`, `fmtmsg.h`, `libgen.h`, `unistd.h`, `stdlib.h`, `time.h`, `math.h`, `strings.h` | `posix-xsi`, `posix-conformance-workload` | `test-qemu-posix-conformance`, `test-qemu-math`, `test-qemu-os-full` |
| `POSIX-EXT-01` | Process Tracing (ptrace), System Shutdown (reboot/sync), Load Inspection (sysinfo), Dynamic Mounts (mount/umount), Process Sandboxing (pledge/unveil/prctl), Elastic Virtual Memory Swap (swapon/swapoff), OS Containers & Network Namespaces (unshare/setns/sethostname/cgroup_*), CPU Affinity (sched_*affinity/sched_getcpu), and Loopback/Encrypted Block Devices (micros_loop_*/micros_crypt_*) | `minix_posix_extension` | `SOM-12`, `SOM-21`, `SOM-22`, `SOM-26`, `SOM-27` | ADR-0183, ADR-0184, ADR-0185, ADR-0241, ADR-0245, ADR-0247, ADR-0248, ADR-0249, ADR-0250, ADR-0251 | `sched.h`, `sys/blkdev.h`, `sys/cgroup.h`, `sys/mount.h`, `sys/ptrace.h`, `sys/reboot.h`, `sys/sandbox.h`, `sys/swap.h`, `sys/sysinfo.h`, `stdlib.h`, `unistd.h` | `blk-crypt`, `container`, `load-accounting`, `mfs-core`, `net-ns-nat`, `pm-coordinator`, `rs-core`, `sandbox`, `sched-core`, `smp-lock`, `vfs-core`, `vfs-mfs`, `vfs-net`, `vm-swap`, `posix-libc`, `posix-base-utils`, `posix-tool-utils` | `test-qemu-ptrace-coredump`, `test-qemu-shutdown`, `test-qemu-sysinfo`, `test-qemu-os-full` |

## Claimed POSIX.1-2024 Option Groups

| Option Code | Macro | `sysconf()` Query | Conformance | Subprofile Gaps | ADRs | Verified Symbols | QEMU Workflows |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `JOB` | `_POSIX_JOB_CONTROL` | `_SC_JOB_CONTROL` | `complete` | none | ADR-0161, ADR-0188 | `setpgid`, `tcgetpgrp`, `tcsetpgrp` | `test-qemu-job-control`, `test-qemu-posix-conformance` |
| `SAVED_IDS` | `_POSIX_SAVED_IDS` | `_SC_SAVED_IDS` | `complete` | none | ADR-0162, ADR-0188 | `setuid`, `seteuid`, `setgid`, `setegid` | `test-qemu-credentials`, `test-qemu-posix-conformance` |
| `THR` | `_POSIX_THREADS` | `_SC_THREADS` | `complete` | none | ADR-0177, ADR-0188, ADR-0191, ADR-0205 | `pthread_create`, `pthread_join`, `pthread_mutex_lock`, `pthread_cond_wait`, `sigwait`, `PTHREAD_MUTEX_ROBUST`, `pthread_mutex_consistent` | `test-qemu-pthread`, `test-qemu-smp`, `test-qemu-rt-signals`, `test-qemu-posix-conformance` |
| `TSA` | `_POSIX_THREAD_ATTR_STACKADDR` | `_SC_THREAD_ATTR_STACKADDR` | `complete` | none | ADR-0177, ADR-0188 | `pthread_attr_getstack`, `pthread_attr_setstack` | `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `TSS` | `_POSIX_THREAD_ATTR_STACKSIZE` | `_SC_THREAD_ATTR_STACKSIZE` | `complete` | none | ADR-0177, ADR-0188 | `pthread_attr_getstacksize`, `pthread_attr_setstacksize` | `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `TSH` | `_POSIX_THREAD_PROCESS_SHARED` | `_SC_THREAD_PROCESS_SHARED` | `complete` | none | ADR-0177, ADR-0188 | `pthread_mutexattr_getpshared`, `pthread_mutexattr_setpshared`, `pthread_condattr_setpshared` | `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `TMR` | `_POSIX_TIMERS` | `_SC_TIMERS` | `complete` | none | ADR-0163, ADR-0188, ADR-0191 | `clock_gettime`, `clock_settime`, `clock_getres`, `nanosleep`, `timer_create`, `timer_settime`, `SIGEV_THREAD` | `test-qemu-timers`, `test-qemu-rt-signals`, `test-qemu-posix-conformance` |
| `MON` | `_POSIX_MONOTONIC_CLOCK` | `_SC_MONOTONIC_CLOCK` | `complete` | none | ADR-0163, ADR-0188 | `CLOCK_MONOTONIC`, `clock_gettime` | `test-qemu-timers`, `test-qemu-posix-conformance` |
| `CS` | `_POSIX_CLOCK_SELECTION` | `_SC_CLOCK_SELECTION` | `complete` | none | ADR-0163, ADR-0177, ADR-0188 | `clock_nanosleep`, `pthread_condattr_getclock`, `pthread_condattr_setclock` | `test-qemu-timers`, `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `TMO` | `_POSIX_TIMEOUTS` | `_SC_TIMEOUTS` | `complete` | none | ADR-0176, ADR-0177, ADR-0188 | `pthread_mutex_timedlock`, `pthread_mutex_clocklock`, `pthread_rwlock_timedrdlock`, `pthread_rwlock_timedwrlock`, `pthread_rwlock_clockrdlock`, `pthread_rwlock_clockwrlock`, `sem_timedwait`, `sem_clockwait`, `mq_timedsend`, `mq_timedreceive` | `test-qemu-pthread`, `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `MF` | `_POSIX_MAPPED_FILES` | `_SC_MAPPED_FILES` | `complete` | none | ADR-0155, ADR-0175, ADR-0188 | `mmap`, `munmap`, `msync` | `test-qemu-vm-fault`, `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `MPR` | `_POSIX_MEMORY_PROTECTION` | `_SC_MEMORY_PROTECTION` | `complete` | none | ADR-0155, ADR-0175, ADR-0188 | `mprotect` | `test-qemu-vm-fault`, `test-qemu-posix-conformance` |
| `SHM` | `_POSIX_SHARED_MEMORY_OBJECTS` | `_SC_SHARED_MEMORY_OBJECTS` | `complete` | none | ADR-0175, ADR-0188 | `shm_open`, `shm_unlink`, `S_TYPEISSHM` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `SEM` | `_POSIX_SEMAPHORES` | `_SC_SEMAPHORES` | `complete` | none | ADR-0176, ADR-0188 | `sem_init`, `sem_open`, `sem_wait`, `sem_post`, `sem_unlink`, `S_TYPEISSEM` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `MSG` | `_POSIX_MESSAGE_PASSING` | `_SC_MESSAGE_PASSING` | `complete` | none | ADR-0176, ADR-0188, ADR-0191 | `mq_open`, `mq_send`, `mq_receive`, `mq_notify`, `mq_unlink`, `S_TYPEISMQ`, `SIGEV_THREAD` | `test-qemu-posix-libc`, `test-qemu-rt-signals`, `test-qemu-posix-conformance` |
| `FSC` | `_POSIX_FSYNC` | `_SC_FSYNC` | `complete` | none | ADR-0152, ADR-0156, ADR-0188 | `fsync` | `test-qemu-mfs-root`, `test-qemu-posix-conformance` |
| `BAR` | `_POSIX_BARRIERS` | `_SC_BARRIERS` | `complete` | none | ADR-0177, ADR-0188 | `pthread_barrier_init`, `pthread_barrier_wait`, `pthread_barrier_destroy` | `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `SPI` | `_POSIX_SPIN_LOCKS` | `_SC_SPIN_LOCKS` | `complete` | none | ADR-0177, ADR-0188 | `pthread_spin_init`, `pthread_spin_lock`, `pthread_spin_unlock` | `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `RWL` | `_POSIX_READER_WRITER_LOCKS` | `_SC_READER_WRITER_LOCKS` | `complete` | none | ADR-0177, ADR-0188 | `pthread_rwlock_init`, `pthread_rwlock_rdlock`, `pthread_rwlock_wrlock`, `pthread_rwlock_clockrdlock`, `pthread_rwlock_clockwrlock`, `pthread_rwlock_unlock` | `test-qemu-pthread`, `test-qemu-posix-conformance` |
| `REGEXP` | `_POSIX_REGEXP` | `_SC_REGEXP` | `complete` | none | ADR-0167, ADR-0188 | `regcomp`, `regexec`, `regerror`, `regfree` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `SHELL` | `_POSIX_SHELL` | `_SC_SHELL` | `complete` | none | ADR-0165, ADR-0186, ADR-0188, ADR-0191 | `_POSIX_SHELL`, `system`, `popen`, `pclose` | `test-qemu-posix-shell`, `test-qemu-rt-signals`, `test-qemu-posix-conformance` |
| `RTS` | `_POSIX_REALTIME_SIGNALS` | `_SC_REALTIME_SIGNALS` | `complete` | none | ADR-0191 | `SIGRTMIN`, `SIGRTMAX`, `sigqueue`, `sigwaitinfo`, `sigtimedwait`, `SI_QUEUE` | `test-qemu-rt-signals`, `test-qemu-posix-conformance` |
| `AIO` | `_POSIX_ASYNCHRONOUS_IO` | `_SC_ASYNCHRONOUS_IO` | `complete` | none | ADR-0192 | `aio_read`, `aio_write`, `aio_fsync`, `aio_error`, `aio_return`, `aio_cancel`, `aio_suspend`, `lio_listio` | `test-qemu-aio`, `test-qemu-posix-conformance` |
| `TSF` | `_POSIX_THREAD_SAFE_FUNCTIONS` | `_SC_THREAD_SAFE_FUNCTIONS` | `complete` | none | ADR-0164, ADR-0171, ADR-0188, ADR-0194 | `flockfile`, `ftrylockfile`, `funlockfile`, `getc_unlocked`, `getchar_unlocked`, `putc_unlocked`, `putchar_unlocked`, `gmtime_r`, `localtime_r`, `asctime_r`, `ctime_r`, `rand_r`, `getlogin_r`, `getpwnam_r`, `getpwuid_r`, `getgrnam_r`, `getgrgid_r`, `strerror_r`, `strtok_r`, `ttyname_r`, `ptsname_r` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `V8_LP64_OFF64` | `_POSIX_V8_LP64_OFF64` | `_SC_V8_LP64_OFF64` | `complete` | none | ADR-0203 | `_POSIX_V8_LP64_OFF64`, `_SC_V8_LP64_OFF64`, `_CS_POSIX_V8_LP64_OFF64_CFLAGS`, `_CS_POSIX_V8_LP64_OFF64_LDFLAGS`, `_CS_POSIX_V8_LP64_OFF64_LIBS`, `_CS_POSIX_V8_WIDTH_RESTRICTED_ENVS`, `_CS_V8_ENV` | `test-qemu-sysroot-pie` |
| `V8_LPBIG_OFFBIG` | `_POSIX_V8_LPBIG_OFFBIG` | `_SC_V8_LPBIG_OFFBIG` | `complete` | none | ADR-0203 | `_POSIX_V8_LPBIG_OFFBIG`, `_SC_V8_LPBIG_OFFBIG`, `_CS_POSIX_V8_LPBIG_OFFBIG_CFLAGS`, `_CS_POSIX_V8_LPBIG_OFFBIG_LDFLAGS`, `_CS_POSIX_V8_LPBIG_OFFBIG_LIBS`, `_CS_POSIX_V8_WIDTH_RESTRICTED_ENVS`, `_CS_V8_ENV` | `test-qemu-sysroot-pie` |
| `CPT` | `_POSIX_CPUTIME` | `_SC_CPUTIME` | `complete` | none | ADR-0211 | `CLOCK_PROCESS_CPUTIME_ID`, `clock_getcpuclockid`, `clock_gettime`, `clock_getres` | `test-qemu-posix-conformance` |
| `TCT` | `_POSIX_THREAD_CPUTIME` | `_SC_THREAD_CPUTIME` | `complete` | none | ADR-0211 | `CLOCK_THREAD_CPUTIME_ID`, `pthread_getcpuclockid`, `clock_gettime`, `clock_getres` | `test-qemu-posix-conformance` |
| `SIO` | `_POSIX_SYNCHRONIZED_IO` | `_SC_SYNCHRONIZED_IO` | `complete` | none | ADR-0211 | `fdatasync`, `O_DSYNC`, `O_RSYNC`, `O_SYNC`, `aio_fsync` | `test-qemu-posix-conformance`, `test-qemu-aio` |
| `SPN` | `_POSIX_SPAWN` | `_SC_SPAWN` | `complete` | none | ADR-0211 | `posix_spawn`, `posix_spawnp`, `posix_spawnattr_init`, `posix_spawnattr_setflags`, `posix_spawn_file_actions_addopen`, `posix_spawn_file_actions_adddup2`, `posix_spawn_file_actions_addclose`, `posix_spawn_file_actions_addchdir`, `posix_spawn_file_actions_addfchdir`, `POSIX_SPAWN_SETSID` | `test-qemu-posix-conformance` |
| `ML` | `_POSIX_MEMLOCK` | `_SC_MEMLOCK` | `complete` | none | ADR-0211 | `MCL_CURRENT`, `MCL_FUTURE`, `mlockall`, `munlockall` | `test-qemu-posix-conformance` |
| `MLR` | `_POSIX_MEMLOCK_RANGE` | `_SC_MEMLOCK_RANGE` | `complete` | none | ADR-0211 | `mlock`, `munlock` | `test-qemu-posix-conformance` |
| `XSI` | `_XOPEN_UNIX` | `_SC_XOPEN_UNIX` | `complete` | none | ADR-0212, ADR-0217 | `_XOPEN_UNIX`, `_XOPEN_VERSION`, `dbm_open`, `hsearch`, `tsearch`, `fmtmsg`, `basename`, `dirname`, `lockf`, `swab` | `test-qemu-posix-conformance`, `test-qemu-math`, `test-qemu-os-full` |
| `XSI_CRYPT` | `_XOPEN_CRYPT` | `_SC_XOPEN_CRYPT` | `complete` | none | ADR-0217 | `_XOPEN_CRYPT`, `crypt` | `test-qemu-os-full` |
| `XSI_SHM` | `_XOPEN_SHM` | `_SC_XOPEN_SHM` | `complete` | none | ADR-0212, ADR-0217 | `_XOPEN_SHM`, `shmget`, `shmat`, `shmdt`, `shmctl` | `test-qemu-posix-conformance` |

## Shell and Utilities Surface

| ID | Binary | SOM IDs | ADRs | Applets / Builtins | Native Tests | QEMU Workflows |
| --- | --- | --- | --- | --- | --- | --- |
| `POSIX-SH-01` | `/bin/sh` | `SOM-18` | ADR-0165, ADR-0186, ADR-0196, ADR-0226, ADR-0239 | `sh`, `:`, `true`, `false`, `exit`, `return`, `cd`, `pwd`, `echo`, `export`, `readonly`, `unset`, `set`, `shift`, `break`, `continue`, `umask`, `eval`, `.`, `exec`, `command`, `test`, `[`, `read`, `kill`, `jobs`, `fg`, `bg`, `wait`, `trap`, `getopts`, `times`, `type`, `hash`, `alias`, `unalias`, `history`, `fc`, `ulimit` | `posix-shell` | `test-qemu-posix-shell`, `test-qemu-os-full` |
| `POSIX-UT-01` | `/bin/putils` | `SOM-19`, `SOM-21` | ADR-0166, ADR-0185, ADR-0186 | `mkdir`, `rmdir`, `rm`, `cp`, `mv`, `ln`, `touch`, `chmod`, `ls`, `cat`, `wc`, `head`, `tail`, `grep`, `sort`, `uniq`, `cut`, `tr`, `tee`, `cmp`, `basename`, `dirname`, `id`, `env`, `sleep`, `echo`, `pwd`, `true`, `false`, `uptime` | `posix-utils` | `test-qemu-posix-utils`, `test-qemu-sysinfo`, `test-qemu-os-full` |
| `POSIX-UT-02` | `/bin/xutils` | `SOM-19` | ADR-0187 | `sed`, `awk`, `find`, `xargs`, `diff`, `pax` | `posix-ext-utils` | `test-qemu-posix-ext-utils`, `test-qemu-os-full` |
| `POSIX-UT-03` | `/bin/ps` | `SOM-19`, `SOM-22` | ADR-0185 | `ps` | `init-shell-user` | `test-qemu-sysinfo`, `test-qemu-shell`, `test-qemu-os-full` |
| `POSIX-UT-04` | `/bin/butils` | `SOM-19` | ADR-0196, ADR-0197, ADR-0241 | `comm`, `join`, `paste`, `fold`, `split`, `expand`, `unexpand`, `pr`, `tsort`, `patch`, `cksum`, `od`, `dd`, `iconv`, `printf`, `expr`, `date`, `test`, `[`, `chown`, `chgrp`, `uname`, `tty`, `stty`, `nohup`, `nice`, `renice`, `timeout`, `kill`, `df`, `du`, `getconf`, `realpath`, `readlink`, `file`, `locale`, `localedef`, `logname`, `logger`, `mkfifo`, `pathchk`, `tabs`, `tput`, `time`, `who`, `newgrp`, `lp`, `mailx`, `mount`, `umount` | `posix-base-utils` | `test-qemu-posix-base-utils`, `test-qemu-os-full` |
| `POSIX-UT-05` | `/lib/ld.so` | `SOM-19` | ADR-0244, ADR-0259, ADR-0267, ADR-0268 | `micros-rv64-cc`, `micros-rv64-ar`, `micros-rv64-nm`, `micros-rv64-strip`, `micros-rv64-readelf`, `micros-rv64-objdump` | `bsd-compat`, `posix-dlfcn` | `test-qemu-sysroot-pie`, `test-qemu-os-full` |
| `POSIX-UT-06` | `/bin/bmake` | `SOM-19` | ADR-0267, ADR-0268 | `sh`, `bmake`, `make`, `awk`, `basename`, `cal`, `cat`, `chgrp`, `chmod`, `chown`, `cmp`, `comm`, `cp`, `cut`, `date`, `dd`, `df`, `dirname`, `du`, `echo`, `ed`, `egrep`, `env`, `expand`, `false`, `fgrep`, `find`, `fold`, `grep`, `gunzip`, `gzcat`, `gzip`, `head`, `hexdump`, `hostname`, `id`, `join`, `kill`, `less`, `ln`, `logname`, `ls`, `mkdir`, `mkfifo`, `mktemp`, `more`, `mv`, `nl`, `nohup`, `od`, `page`, `paste`, `patch`, `pathchk`, `pax`, `pr`, `printenv`, `printf`, `pwd`, `readlink`, `realpath`, `rev`, `rm`, `rmdir`, `sed`, `seq`, `sleep`, `sort`, `split`, `stat`, `stty`, `sync`, `tail`, `tar`, `tee`, `test`, `[`, `time`, `timeout`, `touch`, `tr`, `true`, `tty`, `uname`, `unexpand`, `uniq`, `wc`, `xargs`, `yes`, `zcat` | `bsd-compat` | `test-qemu-netbsd-userland` |
| `POSIX-UT-09` | `/bin/nutils` | `SOM-19` | ADR-0218, ADR-0224, ADR-0230, ADR-0232, ADR-0238, ADR-0242, ADR-0246, ADR-0251 | `ping`, `host`, `nc`, `httpget`, `httpd`, `rlogind`, `ifconfig`, `netstat`, `certgen`, `arp`, `route`, `dig`, `ntpdate`, `fwctl`, `wg`, `ip` | `posix-net-utils`, `posix-tls-utils` | `test-qemu-os-full` |
| `POSIX-UT-10` | `/bin/tutils` | `SOM-19` | ADR-0221, ADR-0226, ADR-0229, ADR-0230, ADR-0234, ADR-0235, ADR-0236, ADR-0237, ADR-0247, ADR-0248, ADR-0249, ADR-0250, ADR-0251 | `ar`, `nm`, `strings`, `strip`, `gzip`, `gunzip`, `zcat`, `tar`, `sha256sum`, `base64`, `free`, `reboot`, `poweroff`, `halt`, `top`, `syslogd`, `crond`, `crontab`, `chroot`, `mkfs.mfs`, `fsck.mfs`, `shutdown`, `mkswap`, `swapon`, `swapoff`, `hostname`, `unshare`, `nsenter`, `cgctl`, `taskset`, `losetup`, `cryptsetup` | `posix-tool-utils` | `test-qemu-os-full` |
| `POSIX-UT-11` | `/bin/autils` | `SOM-19` | ADR-0222, ADR-0245 | `login`, `passwd`, `su`, `sudo`, `visudo`, `useradd`, `userdel`, `groupadd` | `posix-auth-utils` | `test-qemu-os-full` |
| `POSIX-UT-12` | `/bin/sshutils` | `SOM-19` | ADR-0231, ADR-0233 | `ssh`, `sshd`, `ssh-keygen`, `sftp`, `scp` | `posix-ssh-utils` | `test-qemu-os-full` |
| `POSIX-UT-13` | `/bin/dbgutils` | `SOM-19`, `SOM-26` | ADR-0240, ADR-0243, ADR-0244, ADR-0245 | `strace`, `readelf`, `objdump`, `mdb`, `perf`, `vmstat`, `ldd`, `sandbox` | `posix-dbg-utils` | `test-qemu-ptrace-coredump`, `test-qemu-os-full` |

## Not-Yet-Implemented Base, Unclaimed Optional, XSI, Conditional, and Future Surfaces

| ID | Classification | Surface | Normative POSIX.1-2024 Condition / Scope |
| --- | --- | --- | --- |
| `OPT-01` | `unclaimed_optional` | Prioritized I/O (PIO) | Optional IEEE Std 1003.1-2024 Option Group PIO (_POSIX_PRIORITIZED_IO = -1); Synchronized I/O (SIO: fdatasync, O_DSYNC, O_RSYNC, O_SYNC, aio_fsync(O_DSYNC)) is claimed and verified per ADR-0211 |
| `OPT-02` | `unclaimed_optional` | Typed Memory Objects (TYM) | Optional IEEE Std 1003.1-2024 Option Group TYM (_POSIX_TYPED_MEMORY_OBJECTS = -1); POSIX Spawn (SPN) and Memory Locking (ML, MLR) are claimed and verified per ADR-0211 |
| `OPT-03` | `unclaimed_optional` | IPv6 Socket Transport and Raw Sockets | Optional IEEE Std 1003.1-2024 Option Groups IP6, RS (runtime-determined per ADR-0255: _POSIX_IPV6 = 0 and _POSIX_RAW_SOCKETS = 0 in <unistd.h>; sysconf(_SC_IPV6) and sysconf(_SC_RAW_SOCKETS) return 202405L when isolated user-space NET is live in test-qemu-net and test-qemu-os-full, and -1 without modifying errno in the 6-service loopback-only conformance image; verified in ADR-0206, ADR-0207, ADR-0223, ADR-0255, net-core, net-model, vfs-net, pm-service-requests, test-qemu-net, test-qemu-posix-conformance, and test-qemu-os-full) |
| `OPT-05` | `unclaimed_optional` | Remaining Optional Batch Utility (uucp) | Optional IEEE Std 1003.1-2024 obsolete batch utility uucp; C-Language Development (CD) and Software Development (SD) are delivered via upstream Clang/LLD RV64 --sysroot (micros-rv64-cc, /lib/ld.so, POSIX-UT-05, ADR-0267, ADR-0268), unmodified NetBSD bmake + interactive /bin/sh + 73 coreutils (POSIX-UT-06), and binary/archive utilities ar/nm/strings/strip in /bin/tutils (ADR-0221, POSIX-UT-10) |
| `COND-01` | `conditionally_inapplicable` | Complex Arithmetic (<complex.h>) | Conditionally optional per ISO C17 __STDC_NO_COMPLEX__ and IEEE Std 1003.1-2024 |
| `COND-02` | `conditionally_inapplicable` | Strict IEC 60559 Floating-Point Semantics (ISO C Annex F) | Conditionally optional per ISO C17 / IEEE Std 1003.1-2024 when __STDC_IEC_559__ is not defined |
| `COND-03` | `conditionally_inapplicable` | ISO C11/C17 Threads (<threads.h>) | Conditionally optional per ISO C17 __STDC_NO_THREADS__ (defined as 1); POSIX <pthread.h> is complete |
| `FUT-01` | `future_platform_extension` | External Physical NIC and Bare-Metal Hardware Drivers Beyond QEMU VirtIO | Permanent non-prerequisite for POSIX source conformance per ADR-0081; multi-hart RV64IMAC SMP microkernel foundation (ADR-0204), fine-grained rank-ordered SMP kernel lock hierarchy, BKL-free multi-hart fast paths, /proc/lockstat, CPU affinity (sched_setaffinity/sched_getaffinity/sched_getcpu, /bin/taskset, ADR-0249, smp-lock), 1:1 preemptive kernel-scheduled multi-hart POSIX threads with kernel futexes (ADR-0205, test-qemu-pthread, test-qemu-smp), VirtIO-Net MMIO v2 + isolated user-space NET TCP/IPv4/IPv6/RAW/DNS server with stateful firewall, dynamic L3 routing, native WireGuard L3 encrypted VPN tunnel (wg0, Noise_IKpsk2, /proc/net/wg, /bin/wg), and /proc/net/ctl (ADR-0206, ADR-0242, ADR-0246, net-control, net-core, net-wg, net-model, vfs-net, test-qemu-net), and the unified 11-service 4-hart SMP + persistent MFS/ext2 + VirtIO-Net + DS/SCHED/RS full-POSIX OS image shipping /bin/sh and 167 /bin entries alongside upstream Clang/LLD --sysroot and unmodified NetBSD 10 interactive /bin/sh (/lib/libedit.so.0) + 73 coreutils + /lib/libz.so.1 + bmake-20260912 on native ext2 root (ADR-0267, ADR-0268), network namespaces, veth pairs, L3 forwarding & stateful SNAT/DNAT NAT (CLONE_NEWNET, /proc/net/{netns,nat}, /bin/ip, unshare -n, /bin/nsenter, ADR-0251, net-ns-nat), loopback block devices & MCRYPT1 ChaCha20-Poly1305 AEAD authenticated encrypted volumes (/dev/loop0..3, /dev/mapper/<name>, secondary mount -t mfs, /proc/blk, <sys/blkdev.h>, /bin/losetup, /bin/cryptsetup, blk-crypt), OS containers (UTS/PID/Mount/Network namespaces, cgroups v2 pids.max/memory.max/cpu.weight, /bin/hostname, /bin/unshare, /bin/nsenter, /bin/cgctl), elastic virtual memory (VM -> BLK demand-paged swap, Sv39 Clock reclamation, true mlock pinning, OOM killer, /bin/mkswap, /bin/swapon, /bin/swapoff), ChaCha20 ASLR, ELF64 PIE + DT_NEEDED dynamic linker (/lib/ld.so, /bin/ldd), pledge/unveil/NO_NEW_PRIVS sandboxing (/bin/sandbox), delegated sudo/visudo (/etc/sudoers), dynamic VFS mounts (tmpfs/bind/security flags), debugging and profiling tools (`perf`/`vmstat`), and network/VPN/SSH/SFTP/TLS/syslog/cron/fs-admin/rc-boot daemons via MFS hardlinks (ADR-0207..ADR-0268, build-os-full-image, test-qemu-os-full, test-qemu-sysroot-pie, test-qemu-netbsd-userland) are complete; only bare-metal physical NIC and board drivers beyond QEMU virt/sifive_u remain future platform work |

## Pure-POSIX Zero-Private-Header Targets

Every C source and header file under the following paths is verified to contain
zero project-private `#include` directives and zero `__micros__` target branches:

- `user/posix_sh`
- `user/posix_utils`
- `user/posix_ext_utils`
- `user/posix_base_utils`
- `user/posix_net_utils`
- `user/posix_tool_utils`
- `user/posix_auth_utils`
- `user/posix_ssh`
- `user/posix_dbg_utils`
- `tests/qemu/posix_conformance_workload.c`
- `tests/qemu/posix_libc_probe.c`
- `tests/qemu/posix_sysdb_probe.c`
- `tests/qemu/posix_ext_utils_probe.c`
- `tests/qemu/posix_base_utils_probe.c`
- `tests/qemu/pthread_probe.c`
- `tests/qemu/sockets_probe.c`
- `tests/qemu/ptrace_coredump_probe.c`
- `tests/qemu/shutdown_probe.c`
- `tests/qemu/sysinfo_probe.c`
- `tests/qemu/termios_probe.c`
- `tests/qemu/dlfcn_probe.c`
- `tests/qemu/dlfcn_lib_a.c`
- `tests/qemu/dlfcn_lib_b.c`
- `tests/qemu/dlfcn_lib_override.c`
- `tests/qemu/math_fenv_probe.c`
- `tests/qemu/rt_signals_probe.c`
- `tests/qemu/aio_probe.c`
- `tests/qemu/smp_probe.c`
- `tests/qemu/net_probe.c`
- `tests/qemu/os_full_probe.c`

## Staged-Omission Manifest Closure (`SOM-01`..`SOM-28`)

| SOM ID | Status | ADRs | Native Tests | QEMU Workflows |
| --- | --- | --- | --- | --- |
| `SOM-01` | `complete` | ADR-0148, ADR-0150 | `ds-core`, `ds-model`, `rs-core`, `rs-model` | `test-qemu-ds`, `test-qemu-rs` |
| `SOM-02` | `complete` | ADR-0149 | `sched-control`, `sched-core`, `sched-model` | `test-qemu-sched` |
| `SOM-03` | `complete` | ADR-0179 | `irq-core`, `blk-control`, `tty-core` | `test-qemu-irq-routing` |
| `SOM-04` | `complete` | ADR-0154, ADR-0155, ADR-0247 | `vm-core`, `vm-dynamic`, `vm-file`, `vm-region`, `vm-swap` | `test-qemu-vm-fault`, `test-qemu-os-full` |
| `SOM-05` | `complete` | ADR-0151, ADR-0152, ADR-0153 | `blk-core`, `blk-model`, `mfs-core`, `mfs-model`, `vfs-mfs` | `test-qemu-blk`, `test-qemu-mfs`, `test-qemu-mfs-root` |
| `SOM-06` | `complete` | ADR-0157, ADR-0158, ADR-0164, ADR-0202 | `pm-lifecycle`, `pm-coordinator`, `vm-core` | `test-qemu-exec`, `test-qemu-fork`, `test-qemu-rt-signals` |
| `SOM-07` | `complete` | ADR-0161, ADR-0165, ADR-0186 | `pm-lifecycle`, `tty-core`, `posix-shell` | `test-qemu-job-control`, `test-qemu-posix-shell` |
| `SOM-08` | `complete` | ADR-0177, ADR-0205 | `posix-libc`, `thread-control`, `posix-conformance-workload` | `test-qemu-pthread`, `test-qemu-smp`, `test-qemu-posix-conformance` |
| `SOM-09` | `complete` | ADR-0160, ADR-0170, ADR-0186 | `pm-lifecycle`, `pm-coordinator`, `posix-libc` | `test-qemu-signals`, `test-qemu-job-control`, `test-qemu-posix-shell` |
| `SOM-10` | `complete` | ADR-0163, ADR-0164, ADR-0183 | `pm-coordinator`, `posix-libc` | `test-qemu-timers`, `test-qemu-ptrace-coredump` |
| `SOM-11` | `complete` | ADR-0162, ADR-0167, ADR-0202 | `pm-coordinator`, `vfs-core`, `posix-sysdb` | `test-qemu-credentials`, `test-qemu-rt-signals`, `test-qemu-posix-libc` |
| `SOM-12` | `complete` | ADR-0156, ADR-0159, ADR-0172, ADR-0173, ADR-0174, ADR-0197, ADR-0198, ADR-0202, ADR-0241 | `vfs-core`, `vfs-mfs`, `ramfs-core`, `mfs-core`, `posix-libc` | `test-qemu-vfs-posix`, `test-qemu-mfs-root`, `test-qemu-rt-signals`, `test-qemu-posix-libc`, `test-qemu-posix-base-utils` |
| `SOM-13` | `complete` | ADR-0168, ADR-0169, ADR-0170, ADR-0171 | `tty-core`, `tty-ldisc`, `vfs-core` | `test-qemu-termios` |
| `SOM-14` | `complete` | ADR-0155, ADR-0158, ADR-0175 | `vm-core`, `vm-dynamic`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-mfs-root`, `test-qemu-posix-conformance` |
| `SOM-15` | `complete` | ADR-0176 | `posix-libc`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-posix-conformance` |
| `SOM-16` | `complete` | ADR-0178, ADR-0202, ADR-0203, ADR-0206 | `vfs-core`, `vfs-net`, `net-control`, `net-core`, `net-model`, `posix-libc`, `posix-conformance-workload` | `test-qemu-sockets`, `test-qemu-net`, `test-qemu-rt-signals`, `test-qemu-sysroot-pie`, `test-qemu-posix-conformance` |
| `SOM-17` | `complete` | ADR-0164, ADR-0167, ADR-0174, ADR-0175, ADR-0176, ADR-0177, ADR-0178, ADR-0183, ADR-0184, ADR-0185, ADR-0189, ADR-0190, ADR-0191, ADR-0192, ADR-0193, ADR-0194, ADR-0195, ADR-0197, ADR-0198, ADR-0199, ADR-0200, ADR-0201, ADR-0202, ADR-0203, ADR-0211, ADR-0212, ADR-0217 | `posix-libc`, `posix-sysdb`, `posix-dlfcn`, `posix-math`, `posix-time`, `posix-wchar-iconv`, `posix-wstdio`, `posix-libintl`, `posix-wordexp`, `posix-scanf`, `posix-issue8`, `posix-spawn`, `posix-xsi`, `posix-conformance-workload` | `test-qemu-posix-libc`, `test-qemu-dlfcn`, `test-qemu-math`, `test-qemu-rt-signals`, `test-qemu-aio`, `test-qemu-sysroot-pie`, `test-qemu-posix-conformance`, `test-qemu-os-full` |
| `SOM-18` | `complete` | ADR-0165, ADR-0186, ADR-0196, ADR-0226, ADR-0239 | `posix-shell` | `test-qemu-posix-shell`, `test-qemu-os-full` |
| `SOM-19` | `complete` | ADR-0166, ADR-0185, ADR-0187, ADR-0196, ADR-0197, ADR-0203, ADR-0218, ADR-0221, ADR-0222, ADR-0224, ADR-0226, ADR-0229, ADR-0230, ADR-0231, ADR-0232, ADR-0233, ADR-0234, ADR-0235, ADR-0236, ADR-0237, ADR-0238, ADR-0240, ADR-0241, ADR-0242, ADR-0243, ADR-0244, ADR-0245, ADR-0246, ADR-0247, ADR-0248, ADR-0249, ADR-0250, ADR-0251, ADR-0267, ADR-0268 | `posix-utils`, `posix-ext-utils`, `posix-base-utils`, `posix-tool-utils`, `posix-auth-utils`, `posix-net-utils`, `posix-tls-utils`, `posix-ssh-utils`, `posix-dbg-utils`, `bsd-compat` | `test-qemu-posix-utils`, `test-qemu-posix-ext-utils`, `test-qemu-posix-base-utils`, `test-qemu-sysinfo`, `test-qemu-os-full`, `test-qemu-sysroot-pie`, `test-qemu-netbsd-userland` |
| `SOM-20` | `complete` | ADR-0167, ADR-0195, ADR-0203 | `posix-sysdb`, `posix-wchar-iconv`, `posix-libintl` | `test-qemu-posix-libc`, `test-qemu-sysroot-pie`, `test-qemu-posix-conformance` |
| `SOM-21` | `complete` | ADR-0185 | `load-accounting`, `sched-control`, `sched-core`, `pm-service-requests`, `posix-libc`, `posix-utils` | `test-qemu-sysinfo` |
| `SOM-22` | `complete` | ADR-0185 | `pm-lifecycle`, `pm-service-requests`, `rs-core`, `init-shell-user` | `test-qemu-sysinfo` |
| `SOM-23` | `complete` | ADR-0180 | `ipc-async`, `user-runtime`, `endpoint-profile`, `ipc-model` | `test-qemu-ipc-async` |
| `SOM-24` | `complete` | ADR-0181 | `ipc-filter`, `user-runtime`, `endpoint-profile`, `ipc-async`, `ipc-model` | `test-qemu-ipc-filter` |
| `SOM-25` | `complete` | ADR-0182 | `grant-ext`, `user-runtime` | `test-qemu-grant-ext` |
| `SOM-26` | `complete` | ADR-0183, ADR-0239, ADR-0240, ADR-0243 | `kernel-objects`, `scheduler-core`, `vfs-core`, `vm-dynamic`, `pm-lifecycle`, `pm-coordinator`, `perf-core`, `vfs-perf`, `posix-libc`, `posix-dbg-utils` | `test-qemu-ptrace-coredump`, `test-qemu-os-full` |
| `SOM-27` | `complete` | ADR-0184 | `pm-lifecycle`, `pm-coordinator`, `vfs-core`, `vfs-service-core`, `vfs-mfs`, `rs-core`, `posix-libc` | `test-qemu-shutdown` |
| `SOM-28` | `complete` | ADR-0081, ADR-0188, ADR-0189, ADR-0190, ADR-0191, ADR-0192, ADR-0193, ADR-0194, ADR-0195, ADR-0196, ADR-0197, ADR-0198, ADR-0199, ADR-0200, ADR-0201, ADR-0202, ADR-0203, ADR-0211, ADR-0212, ADR-0217, ADR-0218, ADR-0221, ADR-0222, ADR-0224, ADR-0226, ADR-0229, ADR-0230, ADR-0231, ADR-0232, ADR-0233, ADR-0234, ADR-0235, ADR-0236, ADR-0237, ADR-0238, ADR-0239, ADR-0240, ADR-0241, ADR-0242, ADR-0243, ADR-0244, ADR-0245, ADR-0246, ADR-0247, ADR-0248, ADR-0249, ADR-0250, ADR-0251, ADR-0267, ADR-0268 | `posix-conformance-workload`, `posix-base-utils`, `posix-tool-utils`, `posix-auth-utils`, `posix-net-utils`, `posix-tls-utils`, `posix-ssh-utils`, `posix-dbg-utils`, `posix-wordexp`, `posix-scanf`, `posix-wstdio`, `posix-libintl`, `posix-issue8`, `posix-spawn`, `posix-xsi`, `posix-dlfcn`, `bsd-compat` | `test-qemu-posix-conformance`, `test-qemu-posix-base-utils`, `test-qemu-os-full`, `test-qemu-sysroot-pie`, `test-qemu-netbsd-userland`, `test-qemu-mfs-root`, `test-qemu-rt-signals`, `test-qemu-dlfcn`, `test-qemu-aio`, `test-qemu-posix-libc`, `test-qemu-math` |
