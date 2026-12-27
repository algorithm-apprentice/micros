# micros

`micros` is an educational RISC-V64 microkernel operating system. It
independently reproduces MINIX 3's logical structures, algorithms and
behavior, with reviewed RISC-V, isolation and safety adaptations. MINIX is
a reference, not a source donor or binary-compatibility target.

The first milestone is an interactive shell on QEMU `virt` through OpenSBI.
The final goal is a complete POSIX-compatible system, including libc, shell
and mandatory utilities. v0.1 (`init`, `sh`, `echo`, `cat`, `ls`, `ps`) boots
and passes its automated QEMU serial end-to-end gate (`test-qemu-shell`); see
[the roadmap](docs/roadmap.md#current-status).

## Architecture

A small supervisor-mode kernel owns traps, scheduling mechanisms, page-table
activation, IPC, endpoint privileges, direct grants and bootstrap mechanisms.
Separate VM, PM, TTY, RAMFS and VFS services own user-space policy in the v0.1
profile (expanding to 11 user-space services with DS, SCHED, RS, BLK, MFS and
NET in the persistent full-OS profile). Process, thread, endpoint and hart
identities remain distinct; v0.1 checks a one-thread-per-process, one-hart
policy, while the post-v0.1 SMP profile supports 4-hart RISC-V64 SMP and 1:1
kernel-scheduled POSIX threads (`ADR-0204`, `ADR-0205`, `ADR-0249`).

The [system overview](docs/architecture/system-overview.md) explains ownership,
boot and runtime interactions. The
[development DAG](docs/architecture/development-dag.md) orders implementation;
it is deliberately separate from the cyclic runtime architecture.

## Quick start

Install CMake 3.25+, Ninja, GIL-enabled final CPython 3.15.0+ within the 3.15
family, RISC-V-capable Clang with `llvm-nm`/`llvm-readelf`, LLD, and QEMU 7+
with `virt,aia=none` and OpenSBI TIME/System Reset support.
The [build guide](docs/development/building.md) owns tool discovery,
supported environment details and workflow execution.

```bash
export MICROS_PYTHON=/absolute/path/to/python3.15
export OPENSSL_CONF=/dev/null
export SSL_CERT_FILE=/dev/null
export SSL_CERT_DIR=/dev/null
export CLANG_NO_DEFAULT_CONFIG=1
export MICROS_CLANG=/absolute/path/to/clang
export MICROS_LD_LLD=/absolute/path/to/ld.lld

cmake --workflow --preset test-unit-fast
cmake --workflow --preset test-qemu-smoke
cmake --workflow --preset test-qemu-shell
```

`test-qemu-shell` boots the full v0.1 microkernel stack (OpenSBI, kernel,
static launcher, VM, PM, TTY, RAMFS, VFS) into production `/sbin/init` and
interactive `/bin/sh`, runs `echo`, `cat`, `ls`, `ps`, and `exit`, verifies
zero resource leaks, and shuts down cleanly.

For a persistent root disk, see [booting the MFS root](docs/development/building.md#booting-the-persistent-root).

## Start reading

| Question | Source |
| --- | --- |
| What works, what remains, and what is next? | [Roadmap](docs/roadmap.md) and [POSIX.1-2024 capability matrix](docs/conformance/posix-2024-capability-matrix.md) |
| Which component owns a mechanism? | [System overview](docs/architecture/system-overview.md) and [System invariants](docs/architecture/system-invariants.md) |
| What must merge before the next task? | [Development DAG](docs/architecture/development-dag.md) and [correction register](docs/archive/research/minix-complete-baseline-findings-and-correction-dag.md) |
| How do I build and run checks? | [Build guide](docs/development/building.md) |
| Which evidence is required? | [Testing strategy](docs/testing-strategy.md) |
| How do I contribute? | [Contributing](CONTRIBUTING.md) and [agent contract](AGENTS.md) |
| Where are decisions and detailed studies? | [Documentation index](docs/README.md) and [ADR index](docs/adr/README.md) |

## Scope

Networking, persistent storage, full process/thread/signal semantics and the
complete POSIX.1-2024 + XSI userland are implemented and verified (`28/28` SOMs
complete, `conformance_scope: "posix_2024_complete"`, `_XOPEN_UNIX = 1`, and
the 11-service 4-hart SMP `test-qemu-os-full` gate). The
[staged-omission manifest](docs/research/posix-staged-omission-manifest.md)
tracks their closure; [ADR-0081](docs/adr/0081-complete-posix-compatible-system-goal.md)
defines final compatibility.

Permanent non-goals are MINIX source/binary/syscall-number compatibility,
copying MINIX, Linux, or BSD source into `kernel/` or `servers/`, and claiming
production hardening or formal verification without separate evidence. Under
[ADR-0267](docs/adr/0267-kernel-and-servers-focus-and-netbsd-userland-reuse.md),
active v2.0 engineering focuses on the microkernel, core user-space services,
and hardware drivers (`kernel/` + `servers/`), freezing self-authored
`user/posix_*` expansion and reusing permissively licensed **NetBSD** userland
with upstream Clang/LLD in strictly segregated userland recipes. Physical RISC-V
hardware remains optional future platform work beyond QEMU `virt`, not a
prerequisite for POSIX source compatibility.

Development is documentation-first, test-first and independently reviewed,
one dependency-ready outcome at a time. Accepted decisions and their history
remain in ADRs; exact task validation and review records remain in their PRs.
