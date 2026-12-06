# ADR-0158: Copy-on-Write `fork` and Shared VM Frames

- Status: Accepted
- Date: 2026-12-07
- Refines: ADR-0050, ADR-0155, ADR-0156, ADR-0157

## Context

Milestone 9 (Step 18) has established dynamic VM regions and asynchronous user
page-fault delivery ([ADR-0155](0155-dynamic-vm-regions-and-user-page-faults.md)),
shared VFS open-file descriptions with close-on-exec flags and blocking
anonymous pipes ([ADR-0156](0156-vfs-posix-descriptors-and-pipes.md)), and
transactional `exec` image replacement
([ADR-0157](0157-transactional-exec-image-replacement.md)).

To advance `SOM-06` in the
[staged-omission manifest](../research/posix-staged-omission-manifest.md) and
support POSIX process duplication (`fork` + `exec` pipelines, shared descriptor
offsets, and MINIX-baseline copy-on-write memory), `micros` requires a
transactional, rollback-safe `fork` operation across PM, VM, VFS, and the
kernel that preserves all ownership, generation, privilege, and teardown
invariants.

## Decision

### 1. Shared COW physical frame ownership (`MICROS_FRAME_OWNER_VM_SHARED`)

Add `MICROS_FRAME_OWNER_VM_SHARED` to `enum micros_frame_owner_kind`
(`MICROS_FRAME_OWNER_KIND_COUNT = 10`) as a non-process-bound,
kernel-refcounted VM frame owner:

- `owner.slot == 0`, `owner.reserved == 0`, and `owner.generation >= 1` stores
  the authoritative kernel reference count of active dynamic page references
  (mapped leaves plus hidden `PROT_NONE` references) across all sharing
  processes.
- **Hardware COW Security Invariant**: every Sv39 leaf PTE pointing to a
  `MICROS_FRAME_OWNER_VM_SHARED` frame MUST reside inside the dynamic window
  `[MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_LIMIT)` and MUST NEVER have
  `MICROS_SV39_PERMISSION_WRITE` set. Both dynamic mapping/protection syscalls
  and Sv39 address-space / grant validation enforce this invariant.
- Each `struct micros_vm_kernel_mapping_record` tracks exact per-process
  `shared_mapped_count` and `shared_hidden_count` alongside private
  `dynamic_page_count`, `dynamic_table_count`, and `hidden_page_count`. Process
  frame-index accounting remains exact (`entry_count + 4 + file_page +
  dynamic_page_count + dynamic_table_count + hidden_page_count`), while
  `EXIT_RELEASE`, `EXEC_SWAP`, and `ABORT_PREPARED` require all five dynamic
  counts to be zero.
- In user-space VM (`servers/vm/vm_region.h`), `struct micros_vm_phys_block`
  tracks matching `ref_count` and `MICROS_VM_PHYS_BLOCK_KERNEL_SHARED` in
  `flags`. A frame returns to VM's free bitmap and kernel `FREE` state only when
  its last sharing reference is unmapped, split away, or torn down.

### 2. Transactional `fork` protocol

An active application calls PM with `MICROS_PM_MESSAGE_FORK` (`0x00010007`, no
grant required). While blocked in `RTS_IPC_REPLY` waiting on PM, the parent
cannot execute, fault, or mutate mappings or descriptors. PM orchestrates an
atomic multi-service transaction:

1. **Capacity check and kernel reserve**: PM checks process-table and PID
   capacity, selects `child_pid = last_pid + 1`, and invokes
   `MICROS_PM_CONTROL_RESERVE` (command `1`) to reserve an empty kernel process
   slot `C` (`reservation_token`).
2. **Static address-space clone (`MICROS_VM_CONTROL_FORK_STATIC`, command `7`)**:
   PM asks VM to clone the parent's static image and stack pages (bounded by
   `MICROS_APPLICATION_RESIDENT_PAGE_MAX`). VM rejects with `STATE` if the
   legacy single-slot ADR-0154 `file_page` is mapped, allocates 4 page-table
   frames and `entry_count` data frames, invokes `MICROS_VM_LOAD_BEGIN`, and
   invokes `MICROS_VM_FORK_CLONE_STATIC` (`VM_HANDOFF` command `11`). The kernel
   copies all static image/stack pages directly into the child's private
   `VM_WIRED` frames, builds the child's frozen 4-frame Sv39 page table, and
   returns `(child_load_token, child_mapping_generation)`.
3. **Prepare child execution (`MICROS_PM_CONTROL_PREPARE_FORK`, command `12`)**:
   PM asks the kernel to prepare the child's thread, endpoint (`RESERVED`), and
   execution context from the parent. The kernel validates that the parent is
   stopped in `RTS_IPC_REPLY` waiting on PM with a valid aligned
   `ipc_receive_buffer`, validates `sepc` (executable) and `sp` (writable) in
   the child's frozen address space, validates that `parent->ipc_receive_buffer`
   maps writable (`U|R|W`) in the child's cloned static pages, writes the
   child's `MICROS_PM_MESSAGE_RESULT` reply (`pid = 0`, `child_self_pid =
   child_pid` in `payload[32..39]`) directly into the child's cloned reply
   buffer, clones `parent_thread->user_context` with `a0 = MICROS_SYSCALL_ABI_OK`
   and canonical `sstatus`, marks `state->prepared.fork_parent_endpoint =
   parent_endpoint`, and leaves the child's IPC state clear (`RTS_INACTIVE`).
4. **Clone VFS descriptors (`MICROS_VFS_CONTROL_FORK_PROCESS`, command `9`)**:
   PM asks VFS to create the child's process record inheriting the parent's root
   vnode, working directory vnode, all open descriptor references (sharing the
   same `struct micros_vfs_open_file` entries so seek offsets and pipe ends are
   shared across parent and child), and per-descriptor `MICROS_VFS_FD_CLOEXEC`
   flags. VFS rejects atomically if the parent holds a pending console or pipe
   waiter or if capacity/refcount bounds would overflow.
5. **Clone dynamic COW regions (`MICROS_VM_CONTROL_FORK_DYNAMIC`, command `8`)**:
   PM asks VM to clone the parent's dynamic AVL regions, L0 tables, and resident
   or hidden pages into the `PREPARED` child. VM pre-validates all required AVL
   pool nodes and physical table frames before mutating any PTE. For each dynamic
   L0 table, VM allocates a fresh frame and invokes
   `MICROS_VM_DYNAMIC_FORK_INSTALL_TABLE` (`VM_DYNAMIC` command `11`). For each
   resident or hidden page, VM invokes `MICROS_VM_DYNAMIC_FORK_SHARE_PAGE`
   (`VM_DYNAMIC` command `12`), which atomically promotes `VM_WIRED`/`VM_HIDDEN`
   to `VM_SHARED(2)` (or increments existing `VM_SHARED(k)` to `k + 1`), strips
   `MICROS_SV39_PERMISSION_WRITE` from the parent's PTE if mapped, and installs
   the matching read-only leaf (or increments `shared_hidden_count`) in the
   child.
6. **Pre-commit rollback**: Any failure in steps 1-5 unwinds in reverse order
   (`VFS_CONTROL_EXIT_PROCESS` if step 4 succeeded, `PM_CONTROL_ABORT_PREPARED`,
   `VM_CONTROL_ABORT_LOAD`, `PM_CONTROL_ABORT_RESERVED`), leaving the parent and
   all kernel/service tables intact and replying with the PM error code.
7. **Non-failing commit**: Once step 5 succeeds, PM invokes
   `MICROS_PM_CONTROL_ACTIVATE` (making the child endpoint `ACTIVE` and
   enqueueing the child thread on the ready queue), invokes
   `MICROS_VM_CONTROL_COMMIT_LOAD` (marking the child's mapping `ACTIVE`),
   commits the child record as `RUNNING` in PM's process table (copying the
   parent's command name and advancing `last_pid`), and replies
   `(MICROS_PM_RESULT_OK, pid = child_pid)` to the parent.

### 3. Store page faults, COW split, and sole-owner promotion

When a process writes to a `VM_SHARED` dynamic page inside a region whose
logical protection includes `MICROS_VM_PROT_WRITE`, hardware raises a store page
fault delivered asynchronously to VM (`ADR-0155`):

- **Shared split (`phys_block.ref_count > 1`)**: VM allocates a free physical
  frame `new_pa` and invokes `MICROS_VM_DYNAMIC_COW_SPLIT` (`VM_DYNAMIC`
  command `13`, `new_pa != old_pa`). The kernel copies the 4096 bytes from
  `old_pa` to `new_pa`, decrements `old_pa`'s `VM_SHARED` refcount, assigns
  `new_pa` as `VM_WIRED(target)`, installs the writable leaf PTE (handling both
  mapped and previously hidden COW pages), and updates `shared_*` vs
  `dynamic_page_count`.
- **Sole-owner promotion (`phys_block.ref_count == 1`)**: When all other sharing
  processes have already split or exited, VM invokes
  `MICROS_VM_DYNAMIC_COW_SPLIT` with `new_pa == old_pa`. The kernel verifies
  `owner.generation == 1`, reclassifies `old_pa` in place from `VM_SHARED(1)` to
  `VM_WIRED(target)`, and enables write permission without allocating or copying
  a frame.
- `mprotect` on a `VM_SHARED` page keeps the Sv39 PTE non-writable while
  updating the logical region protection (or hides/restores the `VM_SHARED`
  reference without altering its refcount). `munmap`, `exec`, and `exit`
  decrement `VM_SHARED` refcounts and free the physical frame only when the
  count reaches zero.

### 4. Client library contract (`micros_application_fork`)

`micros_application_fork(struct micros_application_pm_result *result)` sends
`MICROS_PM_MESSAGE_FORK` via `micros_runtime_call`. In the parent it returns
`result->pid == child_pid`. In the child it receives `result->pid == 0` with
`child_self_pid` in `payload[32..39]`, updates `micros_application_pid` in the
child's private `.data`, and returns `result->pid == 0`.

## Consequences

- Delivers true hardware-enforced copy-on-write dynamic memory sharing, nested
  `fork`, `fork` + `pipe` + `dup2` + `exec` pipelines, and shared VFS descriptor
  offsets while preserving generation safety, direct grants, and exact baseline
  resource restoration.
- Static image/stack pages (at most `MICROS_APPLICATION_RESIDENT_PAGE_MAX`
  pages) remain privately owned `VM_WIRED` frames per process, keeping existing
  static Sv39 freeze, validation, `exec` swap, and exit teardown guarantees
  intact without altering v0.1 boot or spawn paths.
- Applications holding an ADR-0154 single-slot `MAP_FILE` page cannot `fork`
  until unmapped (`MICROS_PM_RESULT_STATE`), pending general file-backed `mmap`
  in a later Step 18 slice.

## Verification

1. **Native kernel unit tests** (`frame-ownership`, `vm-handoff`,
   `pm-lifecycle` under ASan/UBSan): exercise `MICROS_FRAME_OWNER_VM_SHARED`
   lifecycle and validation, `VM_FORK_CLONE_STATIC`, `PM_CONTROL_PREPARE_FORK`,
   and negative state/authority/ownership checks.
2. **Native service tests** (`vfs-core`, `vfs-service-core`, `vm-region`,
   `vm-dynamic`, `vm-core`, `pm-coordinator`, `application-client` under
   ASan/UBSan): verify `VFS_CONTROL_FORK_PROCESS` shared open files and
   `FD_CLOEXEC` preservation, VM COW sharing/split/sole-owner promotion/mprotect
   and unmap teardown, PM fork commit and multi-stage rollback, and client
   `micros_application_fork` parent/child decoding.
3. **Real RISC-V64 QEMU end-to-end gate** (`test-qemu-fork`): boots production
   `init` and `sh`, runs `/sbin/forktest` verifying parent/child return values
   and `micros_application_pid`, static data/stack isolation, dynamic COW
   sharing and store-fault split (mapped, demand-zero, and hidden `PROT_NONE`
   pages), shared VFS seek offsets, `fork` + `pipe` + `dup2` + `exec`
   (`/bin/echo`), nested `fork` (`VM_SHARED(3)` and sole-owner promotion),
   read-only COW write fault isolation (`MICROS_PM_EXIT_FAULT`), and exact
   `resources=baseline` restoration (`owner_counts[VM_SHARED] == 0`).
