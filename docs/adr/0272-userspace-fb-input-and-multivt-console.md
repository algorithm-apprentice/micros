# ADR-0272: Pure User-Space Framebuffer (`FB`), Input (`INPUT`), and Multi-VT Console

- Status: Accepted
- Date: 2026-12-22
- Context: Milestone 24.2 (MINIX 3 parity Phase 2 - Graphics, Input, and Virtual Terminals)

## Context

Milestone 24.1 ([ADR-0271](0271-pcie-ahci-e1000-and-xhci-userspace-drivers.md))
delivered pure user-space PCIe `AHCI` SATA, `Intel e1000` Gigabit Ethernet, and
`xHCI` USB 3.0 (`/sbin/xhcid`, `/sbin/lsusb`) drivers with least-privilege
`/sbin/pcid` BAR delegation and SEF Live Update. To reach MINIX 3 interactive
console, framebuffer, and input parity on RISC-V64 QEMU `virt`, `micros` needs:

1. **Hardware Framebuffer (`FB`, `/dev/fb0`, `/sbin/fbd`, `/sbin/fbctl`)**:
   - Real QEMU PCIe `bochs-display` (`1234:1111`, class `03:80:00`), owning BAR0
     linear VRAM and BAR2 Bochs VBE DISPI 16-bit control registers (`0x500..0x514`),
     delegated via `/sbin/pcid` to a dynamic `RS`-supervised `/sbin/fbd` daemon
     with SEF Live Update and a built-in `8x16` ASCII VGA bitmap font renderer.
2. **Hardware Input (`INPUT`, `/dev/input/event0`, `/sbin/inputd`)**:
   - Real QEMU VirtIO-MMIO `virtio-keyboard-device` (modern VirtIO v2, Device
     ID `18`), owned by a dynamic `RS`-supervised `/sbin/inputd` daemon receiving
     `1` MMIO page (`0x70:0` crash quiesce) + `1` DMA page (`struct
     virtio_input_dma` fits in 4 KiB),
     delivering standard Linux 24-byte `struct input_event` records (`EV_KEY`,
     `EV_SYN`) to `/dev/input/event0`, translating keycodes + `Alt+F1..F4` VT
     switch hotkeys, and supporting full SEF Live Update.
3. **Multi-VT Console (`/dev/tty0`, `/dev/tty1..tty4`, `/sbin/chvt`)**:
   - Four independent POSIX virtual terminals (`/dev/tty1..tty4`) plus
     `/dev/tty0` (active VT alias and `VT_GETSTATE` / `VT_ACTIVATE` /
     `VT_WAITACTIVE` `ioctl`s), full `termios` / `tty_ldisc` / `poll()`,
     active-VT hardware keyboard routing from `/sbin/inputd`, and live
     `80x25` text-console rendering onto `bochs-display` BAR0 VRAM in `/sbin/fbd`.

## First-Principles Constraints

1. **Zero kernel changes, zero new syscalls, zero new bootstrap manifest slots**:
   - `DEVICE_CONTROL` already provides `DEVICE_POLICY_MAX_WINDOWS = 4` and a
     `256`-page (`1 MiB`) static unmanaged MMIO VA aperture
     `[0x7fe00000, 0x7ff00000)`.
   - Mode `640 x 400 x 32bpp` (`XRGB8888`) uses `640 * 400 * 4 = 1,024,000 B` =
     `250` pages (`0xfa000`) of BAR0 VRAM plus `1` page (`0x1000`) of BAR2
     registers (`251 <= 256` MMIO pages, `0` DMA pages), matching an exact
     `80 x 25` text grid at `8 x 16` pixels per glyph. Modes `320 x 240 x 32bpp`
     (`75` pages) and `640 x 480 x 16bpp` (`RGB565`, `150` pages) also fit
     comfortably inside the `256`-page aperture.
   - Extend `struct rs_hw_policy` (`40 -> 64` bytes) with a second optional MMIO
     window (`mmio2_base`, `mmio2_length`, `quiesce2_offset`, `quiesce2_value`)
     and `/sbin/service up|update` with up to two `-M` flags so `RS` programs
     both BAR0 and BAR2 into `device_policy_spec.windows[0..1]`.
   - Generalize `pcie_bdf_mmio32_bar_slot()`, `pcie_assign_bar_and_enable()`
     (allowing up to `16 MiB` BAR0 inside Bus 0's naturally 16 MiB-aligned
     per-device slice), and `/sbin/pcid` / `/sbin/lspci --enable-bar <bdf>
     <0..5>` so secondary BARs (`1..5`) receive disjoint `16 KiB` slices in the
     unused top `128 MiB` (`[0x78000000, 0x80000000)`) of the `1 GiB` FDT
     `mmio32` aperture.
2. **Strictly acyclic IPC graph and bounded `VFS` resident budget (`<= 512` pages)**:
   - `VFS` never executes synchronous `CALL`s to dynamic user-space drivers:
     - `/dev/input/event0` uses a root-only `/proc/input_driver` write ring
       (same acyclic pattern as `/proc/rng_driver` in ADR-0265).
     - `/dev/fb0` uses a driver-pulled async bridge (`/proc/fb_driver`): client
       `read`/`write`/`pread`/`pwrite`/`FBIOPUT_VSCREENINFO` park in VFS without
       blocking VFS while `/sbin/fbd` polls `/proc/fb_driver`, touches hardware
       VRAM/VBE registers, and writes replies back; `FBIOGET_FSCREENINFO` and
       `FBIOGET_VSCREENINFO` are served directly from VFS's cached screeninfo
       published by `/sbin/fbd`. Driver disconnect or crash wakes any parked
       client immediately with `EIO`.
     - `/dev/tty1..tty4` use dedicated `struct vfs_vt` slots (`struct tty_ldisc`
       + `1 KiB` output ring + `VFS_WAITER_DEV` in `servers/vfs/vfs_fb_input.c`,
       always openable on the slave side even headless without altering
       `vfs_pty.c` invariants), paired with root-only VT master devices
       `/dev/vtm0..vtm4` and `/proc/vt` (`active=<n> gen=<g>`). All `80x25`
       cell grids, ANSI parsing, and `8x16` font bitmaps live strictly in
       `/sbin/fbd` (zero font or pixel storage in `VFS`).
3. **Repository budget and freestanding invariants**:
   - Preserve `/usr/include` at `108` headers (new internal protocol headers in
     `include/micros/{fb,input,vt}.h`; standard `ioctl` constants in existing
     `include/posix/sys/ioctl.h`), `/bin` at `169` entries (new daemons/tools in
     `/sbin`), `lib/bsd/*.c < 5,000` LOC, `/lib/ld.so <= 127` pages, and zero
     implicit RV64 memory libcalls in `lib/fb/` and `lib/virtio/virtio_input.c`
     (`tools/check_no_libcalls.py`).

## Decision

1. **Multi-window `RS` HW policy & multi-BAR `/sbin/pcid`**: support 2 MMIO
   windows in `struct rs_hw_policy` (`64` B) and `/sbin/lspci --enable-bar`.
2. **Freestanding driver libraries**:
   - `lib/fb/bochs_fb.{h,c}` + `lib/fb/font8x16.{h,c}` (`bochs-fb` CTest);
   - `lib/virtio/virtio_input.{h,c}` (`virtio-input` CTest).
3. **Acyclic `VFS` devices & `ioctl()`**:
   - `/dev/tty0`, `/dev/tty1..tty4`, `/dev/vtm0..vtm4`, `/proc/vt`;
   - `/dev/input/event0`, `/proc/input_driver`;
   - `/dev/fb0`, `/proc/fb_driver`;
   - `FBIOGET_FSCREENINFO`, `FBIOGET_VSCREENINFO`, `FBIOPUT_VSCREENINFO`,
     `EVIOCGNAME`, `VT_GETSTATE`, `VT_ACTIVATE`, `VT_WAITACTIVE`.
4. **Dynamic `RS`-supervised daemons & tools**:
   - `/sbin/fbd` (`bochs-display` + `/proc/fb_driver` + 4-VT `80x25` ANSI
     framebuffer console + `/var/run/fb.sock` + SEF Live Update) & `/sbin/fbctl`;
   - `/sbin/inputd` (`virtio-keyboard-device` + `/proc/input_driver` +
     `Alt+F1..F4` VT switch + `/dev/vtm0` injection + `/var/run/input.sock` +
     SEF Live Update) & `/sbin/chvt`.

## Verification

- Host ASan/UBSan CTests: `bochs-fb`, `virtio-input`, `rs-core`, `pci-bus`,
  `vfs-core`, plus full suite (`122/122`).
- `tools/check_no_libcalls.py` enforcing `lib/fb/` and `lib/virtio/virtio_input.c`.
- Real 4-hart QEMU gate (`test-qemu-fb-input-vt`) with `bochs-display,romfile=`,
  `virtio-keyboard-device`, and QEMU QMP socket:
  - `/sbin/pcid` BAR0+BAR2 delegation -> `/sbin/fbd` -> POSIX `/dev/fb0`
    `ioctl`/`pwrite`/`pread` + host-side QMP `screendump` PPM RGB pixel verification;
  - `/sbin/inputd` -> real QMP `send-key` hardware events drained from the
    VirtIO-Input eventq -> POSIX `/dev/input/event0` `struct input_event` +
    `EVIOCGNAME` + active `/dev/tty1` input + `Alt+F2` hardware VT switch ->
    `/dev/tty2` input + QMP `screendump` VT2 redraw verification;
  - Non-root `chvt` permission rejection (`EPERM`), SEF Live Update of both
    `/sbin/fbd` and `/sbin/inputd` (`lu_transfers=1`), `e2fsck -fn` 0 errors,
    and exact `resources=baseline`.
