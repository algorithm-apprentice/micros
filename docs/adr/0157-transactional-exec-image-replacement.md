# ADR-0157: Transactional `exec` Image Replacement and `FD_CLOEXEC` Enforcement

- Status: Accepted
- Date: 2026-12-06
- Refines: ADR-0050, ADR-0154, ADR-0155, ADR-0156

## Context

Milestone 9 delivered dynamic VM regions and user fault containment (ADR-0155)
and shared VFS descriptor tables with per-descriptor `MICROS_VFS_FD_CLOEXEC`
and blocking anonymous pipes (ADR-0156). Before implementing copy-on-write
`fork` (`SOM-06`), `micros` requires POSIX `exec` image replacement so an
existing process can replace its executable image, arguments, and environment
while preserving its semantic PID, parent-child relationships, endpoint,
working/root directories, and non-`FD_CLOEXEC` descriptors.

MINIX's traditional `exec` tears down the caller's old address space before
loading the new image and kills the process (`PARTIAL_EXEC`) if loading fails
midway. Under `micros`'s generation-safe, rollback-first architecture
(ADR-0050), `exec` can be strictly non-destructive prior to commit: the entire
new ELF image, initial stack, and Sv39 page tables are validated, allocated,
filled, and frozen in a hidden staging slot before any mutation touches the
calling process. Any expected failure (`NOT_FOUND`, `ACCESS`, `EXECUTABLE`,
`TOO_BIG`, `NO_SPACE`, `GRANT`, `MALFORMED`) rolls back the staging resources
completely and returns an explicit error reply so the caller resumes executing
unchanged.

## Decision

### 1. Application `EXEC` request (`PM`)

Add `MICROS_PM_MESSAGE_EXEC` (`0x00010006`) using the version-1 PM envelope
identical to `MICROS_PM_MESSAGE_SPAWN`: `[0..3] version = 1`, `[4..7] flags =
0`, `[8..11] request_grant`, `[12..15] request_size`, `[16..47] zero`. The
request object is a canonical `micros_spawn_request` whose
`descriptor_action_count` must be `0`.

- On failure before commit, PM replies with `MICROS_PM_MESSAGE_RESULT` carrying
  the mapped `enum micros_pm_result`; the caller retains its address space,
  descriptors, and grants unchanged.
- On success, PM suppresses any IPC reply; the kernel replaces the caller's
  address space, resets its user execution context (`sepc = new_entry`,
  `sp = new_stack_pointer`, zeroed GPRs, canonical user `sstatus`), revokes all
  grants created by the caller's old image, and enqueues the caller's sole
  thread into the ready queue. The process retains its PID, PPID, reaper flag,
  process slot/generation, and endpoint, and updates its PM command name to the
  new executable's basename.

### 2. Non-destructive staging and atomic commit sequence

PM coordinates an eight-phase transaction while the caller's sole thread is
blocked in `MICROS_THREAD_RTS_IPC_REPLY` calling PM:

1. **Preflight and copy (rollbackable)**: PM copies the request into its
   staging page, validates canonical `micros_spawn_request` with zero
   descriptor actions, and extracts the new command name.
2. **Reserve hidden staging slot `S` (rollbackable)**: PM invokes existing
   `MICROS_PM_CONTROL_RESERVE` to obtain an empty hidden process slot `S`.
3. **Prepare executable in VFS (rollbackable)**: PM invokes existing
   `MICROS_VFS_CONTROL_PREPARE_IMAGE` with `parent_endpoint = caller_endpoint`
   and `semantic_pid = caller_pid`, resolving the path relative to the caller's
   root/working directory and checking execute permissions.
4. **Load and freeze in VM (rollbackable)**: PM invokes
   `MICROS_VM_CONTROL_EXEC_LOAD` (`5`, passing `old_load_token` in
   `arguments[4]`). VM validates that `old_load_token` names an active record
   for `caller_pid`, permits only staging slot `S` to share `caller_pid` during
   loading, allocates new frames/tables, builds the new initial stack (`argv`,
   `envp`, `auxv` with `PID = caller_pid`), and freezes the new Sv39 root on
   slot `S`. Any error in Phases 2-4 unwinds cleanly and replies to the caller.
5. **Enter non-failing commit (`MICROS_PM_CONTROL_EXEC_BEGIN`, command `10`)**:
   PM asks the kernel to preflight and record `pm_control->exec` in phase
   `MICROS_PM_CONTROL_EXEC_ACTIVE`, binding `(caller, caller_thread,
   caller_endpoint, old_load_token, old_mapping_generation,
   staging_transaction, staging_process, staging_load_token,
   staging_mapping_generation)`. The kernel immediately revokes all grants
   incident to `caller_endpoint` (so no old-image grant can access the address
   space during teardown or across the root swap), cancels any queued
   `SCHED_CONTROL` quantum event for `caller_endpoint` while preserving
   `sched_managed`, clears `caller_thread`'s old IPC reply state (invalidating
   the old `exec` reply token so no stale reply can stage onto the replaced
   thread), and marks `caller_thread` `MICROS_THREAD_RTS_INACTIVE`.
   This explicitly authorizes kernel teardown of the caller's old MFS file page
   (`VM_FILE` syscall 18) and dynamic VM pages/tables (`VM_DYNAMIC` syscall 19
   `UNMAP_PAGE` and `REMOVE_TABLE` only).
6. **Close `FD_CLOEXEC` and release image in VFS
   (`MICROS_VFS_CONTROL_EXEC_COMMIT`, command `8`)**: VFS releases any MFS
   mapped file page (`VM_FILE_EXIT`), closes every caller descriptor carrying
   `MICROS_VFS_FD_CLOEXEC` (releasing underlying open files and waking blocked
   pipe peers with EOF or `BROKEN_PIPE`), keeps all non-`FD_CLOEXEC`
   descriptors and shared offsets intact, and clears its image transaction.
7. **Tear down old mappings and swap roots in VM
   (`MICROS_VM_CONTROL_EXEC_COMMIT`, command `6`)**: VM unmaps and frees all
   dynamic VM regions, mapped/hidden pages, and dynamic L0 tables of the
   caller, then invokes VM-only kernel command `MICROS_VM_EXEC_SWAP` (`10`,
   syscall 12). The kernel verifies `dynamic_page_count == 0`,
   `dynamic_table_count == 0`, `hidden_page_count == 0`, and `file_page == 0`,
   atomically zeroes and frees the caller's old static tables and data frames,
   reclassifies staging slot `S`'s new static tables and data frames to
   `(caller.slot, caller.generation)`, allocates a fresh monotonic
   `final_load_token` encoding `caller.slot`, installs the new Sv39 root onto
   the caller's process record, clears `S`'s mapping record, transitions
   `pm_control->exec` to `MICROS_PM_CONTROL_EXEC_SWAPPED`, executes
   `sfence.vma` and `fence.i`, and returns `final_load_token` via a 32-byte
   `struct micros_vm_exec_swap_result`. VM releases the caller's old static
   frames locally and publishes the caller's updated active mapping record.
8. **Finish and resume (`MICROS_PM_CONTROL_EXEC_FINISH`, command `11`)**: PM
   asks the kernel to cancel any remaining grants incident to `caller_endpoint`
   (such as grants naming `caller_endpoint` as grantee created during commit),
   verify the caller's swapped `ACTIVE` mapping record, release the now-empty
   staging process `S`, reset the caller's sole thread execution context and
   IPC reply state, enqueue the caller thread onto the ready queue, and clear
   `pm_control->exec` back to `NONE`. PM updates the caller's command name,
   `load_token`, and `mapping_generation`, and returns directly to `receive`.

### 3. Authority and invariant preservation

- `load_token` slot encoding is preserved by minting `final_load_token` for
  `caller.slot` in `MICROS_VM_EXEC_SWAP`, so subsequent `EXIT_RELEASE` and
  dynamic VM lookups resolve the exact slot.
- `FD_CLOEXEC` descriptors are closed only after the new image is frozen and
  committed; failed `exec` never closes a descriptor or signals premature pipe
  EOF.
- Old grants created by the caller's previous image (including the `EXEC`
  request grant) are revoked atomically during `EXEC_BEGIN` before any address
  space teardown or root swap, with a final incident-grant sweep in
  `EXEC_FINISH`, preventing stale grants from referencing unmapped or replaced
  virtual addresses.
- No new application privilege is added; applications continue calling only PM,
  VFS, and VM.

## Verification

1. **Native kernel unit tests** (`pm-lifecycle`, `vm-handoff`,
   `frame-ownership` under ASan/UBSan): exercise `EXEC_BEGIN`, `EXEC_SWAP`,
   `EXEC_FINISH`, frame-owner reclassification, grant cancellation, and
   negative state/token/profile checks.
2. **Native service tests** (`vfs-core`, `vfs-service-core`, `vm-core`,
   `vm-dynamic`, `pm-coordinator`, `application-client` under ASan/UBSan):
   verify `VFS_CONTROL_EXEC_COMMIT` closing `FD_CLOEXEC` descriptors and waking
   blocked pipe peers, `VM_CONTROL_EXEC_LOAD` / `EXEC_COMMIT` / rollback and
   dynamic-page release, and PM coordinator rollback vs commit.
3. **Real RISC-V64 QEMU end-to-end gate** (`test-qemu-exec`): boots production
   `init` and `sh`, runs `/sbin/exectest` spawning a child that verifies failed
   `exec` preserves dynamic mappings and `FD_CLOEXEC` pipes, succeeds across
   `exec` with dynamic `mmap` + `PROT_NONE` teardown, `FD_CLOEXEC` pipe EOF,
   inherited pipe continuity, preserved PID, chained `exec -> /bin/ps`
   verifying the updated `ps` command name, and exact `resources=baseline`
   restoration.

## References

- [Post-handoff ELF spawn and exit](0050-post-handoff-elf-spawn.md)
- [Asynchronous file-backed VM](0154-asynchronous-file-backed-vm.md)
- [Dynamic VM regions and user page faults](0155-dynamic-vm-regions-and-user-page-faults.md)
- [VFS POSIX descriptors and pipes](0156-vfs-posix-descriptors-and-pipes.md)
- [MINIX exec and spawn baseline](../archive/research/minix-elf-exec-and-spawn.md)
- [Staged omissions](../research/posix-staged-omission-manifest.md)
