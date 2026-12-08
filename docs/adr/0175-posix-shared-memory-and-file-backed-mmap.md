# ADR-0175: POSIX Shared Memory, File-Backed `mmap`, `msync`, and `shm_open`/`shm_unlink`

- Status: Accepted
- Date: 2026-12-08
- Refines: ADR-0154, ADR-0155, ADR-0158, ADR-0164

## Context

`SOM-14` in the staged-omission manifest tracks POSIX memory mapping and
shared-memory objects (`mmap` with `MAP_SHARED` and file backing, `munmap`,
`mprotect`, `msync`, `shm_open`, `shm_unlink`). Under ADR-0155 and ADR-0158,
dynamic VM regions support private anonymous mappings and read-only
copy-on-write (`MICROS_FRAME_OWNER_VM_SHARED`) across `fork()`, while
`lib/posix/posix_mman.c` rejects `MAP_SHARED` and non-anonymous mappings with
`ENOTSUP`.

Completing `SOM-14` requires:

1. True writable shared physical frames across processes without weakening
   ADR-0158's hardware read-only security invariant for COW `VM_SHARED` frames.
2. VFS-authenticated authority for cross-process `MAP_SHARED` file/shm
   attachment so no process can forge an inode key or escalate `O_RDONLY`
   access to `PROT_WRITE`.
3. Non-destructive, seek-preserving positional file I/O (`pread`/`pwrite`) and
   per-process mapping vnode pins so `msync()` and `munmap()` still write back
   to the backing file after `close(fd)` without stealing user descriptor slots
   from the 16-fd table.
4. Acyclic IPC ordering (`APPLICATION -> VFS -> VM`; VM never synchronously
   calls VFS), exact `resources=baseline` teardown, and compliance with the
   `80`-page MFS VFS, `200`-page VM, and `15`-page application ELF limits.

## Decision

### 1. Kernel writable shared frame class (`MICROS_FRAME_OWNER_VM_SHARED_RW`)

- Add `MICROS_FRAME_OWNER_VM_SHARED_RW = 10` (`MICROS_FRAME_OWNER_KIND_COUNT = 11`)
  as a non-process-bound, kernel-refcounted frame owner (`slot == 0`,
  `reserved == 0`, `generation >= 1`), valid only in
  `MICROS_FRAME_OWNERSHIP_PHASE_HANDED_OFF`.
- **COW isolation invariant**:
  - `MICROS_FRAME_OWNER_VM_SHARED` remains strictly read-only COW
    (`(leaf->permissions & MICROS_SV39_PERMISSION_WRITE) == 0` everywhere).
  - `MICROS_FRAME_OWNER_VM_SHARED_RW` can only be created from a `FREE` frame
    and can never be promoted from private `VM_WIRED`/`VM_HIDDEN` or COW
    `VM_SHARED` frames.
  - Inside `[MICROS_VM_DYNAMIC_BASE, MICROS_VM_DYNAMIC_LIMIT)`,
    `MICROS_FRAME_OWNER_VM_SHARED_RW` leaves may carry any W^X-valid user Sv39
    permissions (`R`, `R|W`, `X`, `R|X`), including IPC/grant translations.
- Extend `MICROS_VM_DYNAMIC_MAP_PAGE` (`command 6`) flags (`a5`) with optional
  VM-wired source page pointer (`a6`, zero unless loading):
  - `MICROS_VM_DYNAMIC_MAP_SHARED_NEW = 2`: `FREE -> VM_SHARED_RW(2)` (one
    reference held by the VM shared object, one by the initial mapping),
    zero-fill, install leaf (or track hidden when `prot == PROT_NONE`).
  - `MICROS_VM_DYNAMIC_MAP_SHARED_ATTACH = 3`: increment `VM_SHARED_RW(k)` to
    `k + 1`, install leaf (or track hidden when `prot == PROT_NONE`).
  - `MICROS_VM_DYNAMIC_MAP_LOAD_PRIVATE = 4`: `FREE -> VM_WIRED`/`VM_HIDDEN`,
    copy 4096 bytes from verified VM-wired `a6`, install leaf when
    `prot != PROT_NONE`.
  - `MICROS_VM_DYNAMIC_MAP_LOAD_SHARED = 5`: `FREE -> VM_SHARED_RW(2)`, copy
    4096 bytes from verified VM-wired `a6`, install leaf (or track hidden when
    `prot == PROT_NONE`).
  - `MICROS_VM_DYNAMIC_MAP_OVERWRITE_SHARED = 6`: overwrite an existing
    `VM_SHARED_RW` page from verified VM-wired `a6` (for `msync(MS_INVALIDATE)`).
- Add `MICROS_VM_DYNAMIC_RELEASE_SHARED_FRAME = 14`: releases a VM shared
  object's sole remaining `VM_SHARED_RW(1) -> FREE` reference when the last
  region attached to that shared object is unmapped or exits, proving in the
  kernel that zero process PTEs still reference the frame before freeing.
- Extend `PROTECT_PAGE`, `UNMAP_PAGE`/`EXIT_UNMAP_PAGE`, and `FORK_SHARE_PAGE`
  for `VM_SHARED_RW`: `PROTECT_PAGE` allows any W^X-valid `prot` (and hides on
  `PROT_NONE`), `UNMAP_PAGE` releases the reference without requiring read-only
  leaves, and `FORK_SHARE_PAGE` increments `generation` and copies the parent's
  exact leaf permissions (preserving `WRITE`) into the child.
- Idle/baseline reports require `owner_counts[MICROS_FRAME_OWNER_VM_SHARED_RW] == 0`.

### 2. VM shared objects, VFS authorization, and file-page population

- Extend `include/micros/vm_dynamic.h` with `MICROS_VM_MAP_SHARED` (`0x10`),
  `MICROS_VM_MAP_FIXED_REPLACE` (`0x20`, POSIX `MAP_FIXED` replacement semantics
  while preserving `MICROS_VM_MAP_FIXED` returning `EXISTS`), `backing_key`
  (`[32..39]`), and `object_page_offset` (`[40..47]`) on `MICROS_VM_MESSAGE_MMAP`.
- Add bounded `shared_objects[32]` and `object_pages[512]` (AVL keyed by
  `page_index`) in `struct micros_vm_region_store`, and add `shared_object`,
  `object_page_offset`, and `max_prot` to `struct micros_vm_region_node`.
  - Anonymous `MAP_SHARED` allocates a fresh object (`backing_key = 0`) shared
    across `fork()`, so pages faulted after `fork()` by either parent or child
    resolve to the same `VM_SHARED_RW` frame.
  - File-backed `MAP_SHARED` (`backing_key != 0`) requires a matching one-shot
    caller-bound authorization recorded by `MICROS_VM_MESSAGE_AUTHORIZE_SHARED`
    (`0x00050016`, accepted exclusively from `bindings.vfs`), enforcing
    `(prot & ~max_prot) == 0` on both `MMAP` and `MPROTECT`.
  - `mprotect()` and partial `munmap()` region splits update `object_page_offset`
    and `shared_object->ref_count` exactly; resident pages stay cached in
    `obj->page_root` (holding an object-owned `+1` reference) until the last
    region attached to that shared object is unmapped or exits, at which point
    VM drains `obj->page_root` via `MICROS_VM_DYNAMIC_RELEASE_SHARED_FRAME` and
    returns every frame to VM's free pool.
- Add `MICROS_VM_MESSAGE_POPULATE_PAGE` (`0x00050014`, 4096-byte READ grant)
  and `MICROS_VM_MESSAGE_MSYNC_CHECK` (`0x00050015`, zero-grant range coverage
  check). For `MAP_SHARED` regions, `POPULATE_PAGE` is accepted exclusively
  from `bindings.vfs` (matching exact `(target_endpoint, backing_key,
  file_page_index)`) via `MICROS_VFS_MAP_IO_POPULATE`, ensuring even an
  `O_RDONLY` mapper can never spoof initial or `MS_INVALIDATE` shared-object
  bytes; `POPULATE_PAGE` attaches directly to an already-resident shared object
  page without overwriting unsynced memory writes unless explicit
  `MICROS_VM_POPULATE_OVERWRITE` is requested for `MS_INVALIDATE`. Applications
  may call `POPULATE_PAGE` directly only for their own `MAP_PRIVATE` regions
  without overwrite.

### 3. VFS vnode packing, mapping pins, and `MICROS_VFS_MESSAGE_MAP_IO`

- Permit `TARGET(VM)` optionally in `MICROS_PRIVILEGE_PROFILE_VFS`
  (`kernel/boot/bootstrap_manifest_profiles.c`) and enable it in
  `kernel/boot/init_shell_bootstrap.c` for both RAMFS and MFS roots so VFS can
  call VM `AUTHORIZE_SHARED` while VM never calls VFS.
- Pack `struct micros_vfs_vnode` from 48 to 40 bytes (reclaiming one `.bss`
  page in MFS VFS) and add `uint16_t map_pins[8]` (`MICROS_VFS_MAP_PIN_CAPACITY = 8`,
  bit 15 = writable, bits `0..14` = 1-based vnode index) to
  `struct micros_vfs_process_record`, cloned on `FORK_PROCESS` and released on
  `EXEC_COMMIT` and `EXIT_PROCESS`/`detach`.
- Add `MICROS_VFS_MESSAGE_MAP_IO` (`0x00040027`) with five sub-commands:
  - `AUTH_PIN`: validates regular-file descriptor access, pins the vnode in
    `process->map_pins[]`, calls VM `AUTHORIZE_SHARED` for `MAP_SHARED`, and
    returns `(pin_id, access, file_size, vnode->node)`.
  - `UNPIN`: releases `process->map_pins[pin_id]` and vnode reference.
  - `PREAD` / `PWRITE`: positional read/write (for either `pin_id` or user `fd`
    via `MICROS_VFS_MAP_IO_USER_FD` flag) without modifying `open_file->position`;
    `PWRITE` supports `CLAMP_EOF` (preventing `msync` from extending a file past
    EOF) and `FSYNC` (`MS_SYNC`).
  - `POPULATE`: reads the authentic backing file page from RAMFS/MFS into
    `backend_page`, grants VM read access, and calls VM `POPULATE_PAGE` with
    `(caller, virtual_address, grant, flags, vnode->node, file_page_index)`.

### 4. Public POSIX `<sys/mman.h>` and `<unistd.h>`

- Expose `MS_ASYNC`, `MS_SYNC`, `MS_INVALIDATE`, `msync()`, `shm_open()`, and
  `shm_unlink()` in `include/posix/sys/mman.h`, and `pread()`/`pwrite()` in
  `include/posix/unistd.h`.
- `shm_open(name, oflag, mode)` validates single-component leading-`/` names,
  enforces `O_RDONLY`/`O_RDWR` and `O_CREAT`/`O_EXCL`/`O_TRUNC`, always sets
  `FD_CLOEXEC` and `O_NOFOLLOW`, and maps `"/<name>"` to sparse VFS backing
  file `"/.shm_<name>"` (unlinked by `shm_unlink()` while open descriptors and
  active mappings remain valid until closed/unmapped).
- `lib/posix/posix_mman.c` tracks per-process writable `MAP_SHARED` file
  mappings (with pin refcounts across partial `munmap` splits), populates file
  pages via `PREAD` + `POPULATE_PAGE` without moving `fd`'s seek offset, flushes
  on `msync()`, `munmap()`, `mprotect(..., PROT_NONE)`, and `exit()`, and
  validates all `msync()` ranges with `MICROS_VM_MESSAGE_MSYNC_CHECK`.

## Verification

- Native ASan/UBSan tests in `frame-ownership`, `user-address-space`,
  `vm-dynamic`, `vfs-core`, `vfs-service-core`, and `application-client` verify
  `VM_SHARED_RW` vs read-only COW `VM_SHARED` isolation, shared objects,
  `max_prot` enforcement, negative authority rejection (forged `backing_key`,
  non-VFS `AUTHORIZE_SHARED`, `O_RDONLY -> PROT_WRITE`), `MAP_IO` pin
  inheritance/teardown, and `pread`/`pwrite` seek preservation.
- Real RISC-V64 QEMU `test-qemu-posix-libc` and `test-qemu-mfs-root` verify
  `MAP_SHARED | MAP_ANONYMOUS` across `fork()`, `shm_open`/`shm_unlink` across
  `fork` + `exec` and unlink-while-mapped lifetime, file-backed `MAP_PRIVATE`
  and `MAP_SHARED` with post-`close(fd)` `msync(MS_SYNC)` + durable MFS reboot
  persistence, `mprotect` `EACCES`, partial `munmap`, `MAP_FIXED`, `pread` /
  `pwrite`, `resources=baseline`, MFS VFS `<= 80` pages, and VM `<= 200` pages.
