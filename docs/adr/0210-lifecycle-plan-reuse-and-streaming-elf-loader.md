# ADR-0210: Cross-Owner Lifecycle Plan Reuse and Streaming VM ELF Loader (LIFE01, LIFE02)

- Status: Accepted
- Date: 2026-12-11
- Supersedes: Complete duplicate VM executable snapshot buffering in ADR-0050 and redundant cross-stage request re-decoding (`LIFE01`, `LIFE02`)

## Context

Following [ADR-0209](0209-vfs-hot-path-and-endpoint-indexing-closure.md), only
two pre-node-Q MINIX baseline findings remained in the entire B01-B12 audit
register:

- **B12-F001 (`LIFE01`)**: Across the PM/VFS/VM/kernel spawn, exec, fork, and
  exit lifecycle, after individual owner hot-path audits (`BOOT02`, `GRANT01`,
  `VM01`, `VM03`, `PM01`, `PM03`, `RAM01`, `VFS01`), VFS still re-decoded the
  full 4 KiB `spawn_request_bytes` buffer during both `PREPARE_DESCRIPTORS`
  and `ABORT_DESCRIPTORS`, and VM re-planned `request_bytes` twice inside
  `micros_vm_load_fill_scratch` after already planning it in
  `micros_vm_load_prepare`.
- **B12-F002 (`LIFE02`)**: Both VFS (`spawn_executable_bytes`, 512 KiB) and VM
  (`executable_bytes`, 512 KiB) retained complete duplicate 512 KiB resident
  executable buffers. On every `spawn` or `exec`, VM copied the entire
  executable (up to 128 grant-copy syscalls) into its own 512 KiB buffer before
  inspecting the ELF magic header, copied unmapped sections/padding, doubled
  page writes by zeroing full 4 KiB scratch pages before overwriting them, and
  zeroed 512 KiB on every commit, abort, or rejection.

## Decision

Close `LIFE01` (`B12-F001`) and `LIFE02` (`B12-F002`) with zero IPC wire ABI
changes while preserving non-transitive grant authority, hidden preactivation
rollback, and diagnostic completeness:

1. **LIFE01 (`B12-F001`) -- Retained Cross-Owner Lifecycle Subplans**:
   - Retain the validated `descriptor_action_count` and
     `descriptor_actions[MICROS_SPAWN_DESCRIPTOR_ACTION_CAPACITY]` (64 bytes)
     inside `struct micros_vfs_spawn_transaction` when `PREPARE_IMAGE` commits
     the spawn image.
   - `vfs_spawn_prepare_descriptors()` and `vfs_spawn_abort_descriptors()`
     consume the retained descriptor-action plan directly with zero request
     re-decoding (also saving >600 bytes of stack per call).
   - `vfs_state_header_is_valid()` enforces `O(1)` bounds on
     `descriptor_action_count`, and diagnostic `micros_vfs_state_validate()`
     verifies exact agreement with `spawn_request_bytes`.
   - Remove the redundant `micros_application_stack_plan()` call before
     `micros_application_stack_build()` in `micros_vm_load_fill_scratch()`,
     keeping the exact plan-equality check against the retained
     `state->transaction.stack_plan`.
2. **LIFE02 (`B12-F002`) -- Streaming ELF Page Loader in VM**:
   - Add header-only ELF planning (`micros_vm_elf_plan_header()` and
     `micros_vm_elf_plan_matches_header()`) operating strictly on the fixed
     `MICROS_VM_ELF_HEADER_BYTES` (232-byte ELF64 header + 3 `PT_LOAD` program
     headers) while validating segment file bounds against the full
     `executable_size`.
   - Replace VM's 512 KiB `executable_bytes[MICROS_APPLICATION_EXECUTABLE_SIZE_MAX]`
     in `struct micros_vm_state` with:
     - `uint8_t executable_header[MICROS_VM_ELF_HEADER_STORAGE_SIZE]` (256 B),
       retaining the validated ELF header/program headers for diagnostic
       validation; and
     - `uint8_t executable_page[MICROS_APPLICATION_STACK_PAGE_SIZE]` (4 KiB),
       a single reusable page-streaming buffer.
   - Expose `file_offset` and `file_size` in `struct micros_vm_load_page_action`
     from `micros_vm_load_next_page()`, and pass exact per-page
     `(image_bytes, image_bytes_size)` to `micros_vm_load_fill_scratch()`.
   - In `vm_service_load()`:
     - `service_copy_inputs()` copies only the first `min(executable_size, 232)`
       header bytes plus `request_size` bytes before ELF/stack planning and
       frame reservation, rejecting malformed or unallocatable ELFs with zero
       segment-page copies.
     - `service_fill_pages()` streams only non-zero `page.file_size` spans from
       VFS's non-transitive `executable_grant` into `state->executable_page`,
       performing zero grant copies for pure-BSS pages and unmapped ELF
       metadata, zeroing only the `4096 - file_size` BSS tail in scratch, and
       immediately clearing `state->executable_page` after each page.

## Consequences

- `struct micros_vm_state` shrinks by 519,936 bytes (~127 resident pages,
  enforced by `_Static_assert(sizeof(struct micros_vm_state) <= 68 * 4096)`),
  freeing >500 KiB of resident RAM in `micros-vm-server.elf` and >1 MiB in
  kernel resource-comparison snapshots.
- All 72 pre-node-Q MINIX baseline foundation findings across B01-B12 are now
  closed, completing Stage D of the post-POSIX-2024 hardening roadmap.
