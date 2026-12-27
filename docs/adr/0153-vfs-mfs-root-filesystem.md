# ADR-0153: Static MFS Root Filesystem Through VFS

- Status: Accepted
- Date: 2026-12-06
- Refines: ADR-0043, ADR-0049, ADR-0151, ADR-0152
- Supersedes in part: ADR-0049's restriction of seven active services to test
  fixtures. The default RAMFS profile retains its six-service topology.

## Context

The journaled MFS service is independently verified over BLK. Milestone 8
next needs ordinary applications to use it through the production VFS
descriptor and executable-loading paths. As in MINIX VFS, the root mount
selects one filesystem endpoint, VFS owns pathname routing and open-file
positions, and backend inode references belong to VFS. The existing direct
grants require distinct application-to-VFS and VFS-to-filesystem hops.

## Decision

- Add an opt-in persistent root boot image. Its seven static services are
  launcher (1), VM (2), PM (3), TTY (4), BLK (5), VFS (6), and MFS (7).
  BLK is released after TTY; MFS after BLK; VFS after MFS. The existing
  six-service RAMFS boot remains available. Manifest and VM boot-database
  capacities and layouts are unchanged. TTY, PM and application authority
  are unchanged; in this topology VFS calls MFS instead of RAMFS. MFS calls
  BLK and serves the configured VFS endpoint. VFS has no raw BLK authority.
- VFS mounts the designated preformatted MFS volume before announcing
  readiness. A missing or invalid filesystem fails startup; boot does not
  format or overwrite volumes and does not fall back to RAMFS. The build
  generates a separate initial disk containing the checked production init,
  shell and commands. Subsequent boots use the same disk without rebuilding it.
- Keep the version-1 application ABI. VFS translates its internal filesystem
  operations to MFS for lookup, create, mkdir, read, write, enumeration, and
  reference release. Path resolution walks components with direct grants,
  starting from the process root or working directory, and clamps `..` at
  the process root. Intermediate references are released before returning.
  MFS inode numbers and generations remain opaque to applications. The mount
  root and open files keep exact references to the mounted server. Each live
  MFS vnode holds one backend reference; a duplicate lookup reference is
  immediately returned so a close never needs a batch of single-node calls.
  A terminal symlink counts as an existing target for exclusive create and
  `MKDIR` without resolving its destination.
- `GETDENTS` translates MFS directory entry types into the existing
  application record, including the symlink type for enumeration. MFS entries
  do not carry permission bits. Regular
  VFS I/O remains bounded by the existing transfer limit. Timestamps use the
  current baseline of zero until the system clock interface is available.
  A durable MFS write requires no extra application flush in this profile.
  Expected storage errors can return `IO` (-16) in the version-1 result
  message. A failed mandatory reference release remains a fatal invariant.
- MFS reserves the needed exact-direction BLK grants over disjoint resident
  read and write buffers before processing a request that can touch the block
  device. Exhaustion returns `NO_SPACE` before staging edits or submitting
  disk work. It revokes both grants before replying, including revoking the
  first if the second cannot be created. Ordinary release of a live inode
  reference does not need a grant; final reclaim of an open-unlinked inode
  reserves both directions before changing state.
- This slice retains one root mount per boot. Symlink traversal, live mount
  changes, application metadata and lock extensions, credentials, and
  asynchronous file-backed VM remain later outcomes. The MFS protocol and
  on-disk recovery format remain unchanged.

## Verification

Native tests exercise path component boundaries, grant directions, reference
cleanup, symlink existence checks, and sorted directory listings up to the
MFS directory limit. A dedicated QEMU workflow boots the ordinary application stack on MFS,
drives the shell over TTY, tests that grant exhaustion leaves a write retryable,
and checks that directory records, file contents, and mode survive a cold boot.
It also lists a preformatted directory whose hard-link names exceed one sort batch.
The RAMFS shell and existing VFS, MFS and BLK gates remain applicable.

## References

- [VFS service protocol](0049-vfs-service-and-application-io-protocol.md)
- [VirtIO block layer](0151-virtio-block-layer-and-user-block-service.md)
- [Persistent MFS](0152-persistent-minix-filesystem-and-durable-recovery.md)
- [MINIX VFS/MFS baseline](../archive/research/minix-vfs-mfs-filesystem-protocol.md)
- [Roadmap](../roadmap.md)
