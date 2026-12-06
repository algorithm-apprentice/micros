# ADR-0154: Asynchronous File-Backed VM Page

- Status: Accepted
- Date: 2026-12-06
- Refines: ADR-0040, ADR-0049, ADR-0050, ADR-0153
- Supersedes in part: ADR-0050's immutable active ELF address-space inventory
  for one reserved, private file page after activation.

## Context

The MFS root can read an application's executable and ordinary file data
through VFS. VM needs an explicit file-data path that cannot deadlock if
VFS is calling VM for address-space work. MINIX uses asynchronous VM-to-VFS
requests for file-backed memory and keeps filesystem objects distinct from
VM mappings. `micros` uses a coalesced notification with a retained request
identity, plus existing direct grants for the bytes.

## Decision

The MFS boot profile supports one read-only, non-executable, private
file-backed page per active application. `MAP_FILE` selects a readable
regular-file descriptor and a page-aligned file offset below EOF. It
returns the fixed virtual address `0x40010000` on success; this is above the
maximum ELF extent and in its existing level-zero table. `UNMAP_FILE`
releases that page. The page counts against the existing resident-data
budget. This is a snapshot at page-in time: it has no shared write or
writeback, does not change the descriptor position, and survives an ordinary
descriptor close. Bytes after EOF are zero. Exit releases the page before
ordinary address-space teardown. RAMFS boot keeps its current authority.

### Asynchronous request

1. VFS resolves the exact caller and descriptor. One pending map owns the
   application reply token, file offset and descriptor for the lifetime of
   the blocked single-threaded caller. The normal PM exit protocol cannot
   begin while that application is blocked in VFS. VFS sends a short
   `PREPARE` call naming the exact application endpoint and a monotonic
   request identity. It then returns to its receive loop without replying
   to the application.
2. VM admits one request after checking the exact active application record,
   an empty file slot, and the resident page budget. It acknowledges admission
   and notifies exact VFS that the request needs its page. VM does not retain
   a VFS reply token or make any synchronous call back to VFS. It keeps
   serving its normal PM protocol.
3. VFS receives the event, reads up to one page through its filesystem
   transport into a resident bounce buffer, and zero-fills the rest. It
   revokes the MFS write grant before creating a separate read grant for VM.
   VFS sends `COMPLETE` with the same serial and application endpoint and
   either the exact grant or a terminal error. VM copies the data into its
   separate wired buffer, then installs a private page through its checked
   kernel operation. It clears the pending request before returning. VFS revokes
   its grant and completes the original application call.
4. An already mapped application or a second in-flight map receives an
   explicit state/busy result. Expected capacity and disk failures leave
   no mapping and do not advance a descriptor. A mismatched completion
   never consumes the outstanding request. Ordinary unmap and PM-ordered
   cleanup address the exact endpoint generation.

VFS may call VM and VM may notify VFS in the MFS root profile. The application
profile remains limited to PM and VFS. The kernel accepts only the bound VM
service with `MICROS_KERNEL_OPERATION_VM_FILE` for file-page install/removal.
It checks the live application mapping
and root, exact endpoint generation, the reserved empty slot, and source and
frame ownership. It copies a complete initialized page before installing an
R/U leaf in the inactive application root. The only added frame ownership is
the existing process-qualified `VM_WIRED` class. Removal validates the exact
tracked leaf and restores its frame before the application's root can be
released. The prepared ELF certificate is never edited before activation.

### Wire format

Application messages `MAP_FILE` and `UNMAP_FILE` use the VFS version-1 envelope.
`MAP_FILE` uses `[0..3] version`, `[4..7] zero`, `[8..11] descriptor`,
`[12..15] zero`, `[16..23] file offset`, `[24..47] zero`. `UNMAP_FILE` has
only the version and a zero tail. Successful `MAP_FILE` sets the address in
the usual VFS `position` field. Other operation fields are zero.

The private VM file protocol uses a versioned 48-byte payload. A control
request has `[0..3] version`, `[4..7] command`, `[8..15] serial`,
`[16..19] application endpoint`, `[20..23] grant`, `[24..27] status`, and
`[28..47] zero`. `PREPARE` carries a serial, `COMPLETE` carries the same
serial and either a grant or failure, and `UNMAP` and `EXIT` carry the
endpoint with no serial or grant. `EXIT` is idempotent for an already empty
slot on the exact stopped process. Results echo the command and serial with
a typed status at `[16..19]` and a zero tail.
Only kernel-authenticated source endpoints and reply/notification metadata
convey identity. Wire scalars are little-endian.

VM-only kernel operation 18 uses `a0` for install (1), ordinary remove (2),
or exit release (3), and `a1` for the application endpoint. Install uses
`a2` for the VM-selected frame and `a3` for the VM-wired source address.
Ordinary remove and exit release take the expected frame in `a2`, with `a3`
zero. Exit release may pass an expected frame of zero and succeeds only if
the reserved PTE is also empty. `a4..a6` are always zero. Install and ordinary
remove require a live application blocked on VFS. Exit release requires the
exact PM exit-stop transaction, endpoint generation, and thread. The source
address is resolved in VM's own root before any frame or page-table mutation.

## Scope and verification

This slice supplies a file-backed mapping and asynchronous byte transport.
The page is resident on return from `MAP_FILE`. General page faults, demand
page-in, dynamic regions, reclaim, shared writable mappings, and POSIX
`mmap`, `munmap` and `msync` remain Step 18 work under `SOM-04` and `SOM-14`.
There is no live endpoint restart in this static profile.

Native tests exercise request identity, handoff and failure completion. The MFS
root QEMU gate exercises actual private page contents, EOF zero-fill,
descriptor independence, unmap/reuse, capacity and exit teardown with the
real RISC-V64 page tables and VFS/MFS path. Parent and child simultaneously
map different bytes at the same virtual address. The kernel test inspects
both leaves for exact user/read permissions and distinct generation-owned
frames; the parent verifies its bytes again after the child exits.

## References

- [Persistent root](0153-vfs-mfs-root-filesystem.md)
- [Post-handoff ELF spawn and exit](0050-post-handoff-elf-spawn.md)
- [MINIX dependency analysis](../research/minix-dependency-analysis.md#vm-and-vfs)
- [Staged omissions](../research/posix-staged-omission-manifest.md)
