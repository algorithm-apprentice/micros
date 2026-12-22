import subprocess


def parse_nm_symbol_address(output, symbol):
    addresses = []

    for line in output.splitlines():
        fields = line.split()
        if len(fields) < 3 or fields[-1] != symbol:
            continue
        try:
            addresses.append(int(fields[0], 16))
        except ValueError:
            continue
    if len(addresses) != 1:
        raise ValueError(
            f"expected exactly one defined symbol {symbol!r}, "
            f"found {len(addresses)}"
        )
    return addresses[0]


def resolve_symbol_address(nm, kernel, symbol):
    completed = subprocess.run(
        [nm, "-n", "--defined-only", str(kernel)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if completed.returncode != 0:
        detail = completed.stderr.strip() or "no diagnostic"
        raise RuntimeError(f"symbol inspection failed: {detail}")
    return parse_nm_symbol_address(completed.stdout, symbol)


def build_qemu_command(
    *,
    qemu,
    kernel,
    memory="128M",
    virtio_blk_drive=None,
    virtio_blk_extra=(),
    nvme_drive=None,
    ahci_drive=None,
    xhci_usb_drive=None,
    sd_drive=None,
    virtio_net=None,
    gem_net=None,
    e1000_net=None,
    virtio_rng=False,
    virtio_9p=(),
    loader_files=(),
    smp=1,
    machine="virt,aia=none",
):
    command = [
        qemu,
        "-machine",
        machine,
    ]
    if machine.startswith("virt"):
        command.extend(["-cpu", "rv64"])
    command.extend(
        [
            "-smp",
            str(smp),
            "-m",
            memory,
            "-display",
            "none",
            "-monitor",
            "none",
            "-serial",
            "stdio",
        ]
    )
    if virtio_net is None and gem_net is None and e1000_net is None:
        command.extend(["-nic", "none"])
    command.extend(
        [
            "-bios",
            "default",
            "-kernel",
            kernel,
            "-no-reboot",
        ]
    )
    need_modern_mmio = (
        virtio_blk_drive is not None
        or bool(virtio_blk_extra)
        or virtio_net is not None
        or bool(virtio_rng)
        or bool(virtio_9p)
    )
    if need_modern_mmio:
        command.extend(["-global", "virtio-mmio.force-legacy=false"])
    if virtio_blk_drive is not None:
        command.extend(
            [
                "-drive",
                f"file={virtio_blk_drive},if=none,format=raw,id=hd0",
                "-device",
                "virtio-blk-device,drive=hd0",
            ]
        )
    blk_start_idx = 1 if virtio_blk_drive is not None else 0
    for idx, extra_path in enumerate(virtio_blk_extra):
        hd_id = f"hd{blk_start_idx + idx}"
        command.extend(
            [
                "-drive",
                f"file={extra_path},if=none,format=raw,id={hd_id}",
                "-device",
                f"virtio-blk-device,drive={hd_id}",
            ]
        )
    if nvme_drive is not None:
        command.extend(
            [
                "-drive",
                f"file={nvme_drive},if=none,format=raw,id=nvme0",
                "-device",
                "nvme,drive=nvme0,serial=micros0",
            ]
        )
    if ahci_drive is not None:
        command.extend(
            [
                "-drive",
                f"file={ahci_drive},if=none,format=raw,id=sata0",
                "-device",
                "ich9-ahci,id=ahci0",
                "-device",
                "ide-hd,drive=sata0,bus=ahci0.0",
            ]
        )
    if xhci_usb_drive is not None:
        command.extend(
            [
                "-device",
                "qemu-xhci,id=xhci0",
                "-device",
                "usb-kbd,bus=xhci0.0",
                "-drive",
                f"file={xhci_usb_drive},if=none,format=raw,id=usbdisk0",
                "-device",
                "usb-storage,drive=usbdisk0,bus=xhci0.0",
            ]
        )
    if sd_drive is not None:
        command.extend(
            [
                "-drive",
                f"if=sd,format=raw,file={sd_drive}",
            ]
        )
    if virtio_net is not None:
        if virtio_net == "user":
            netdev = "user,id=net0"
        elif virtio_net.startswith("fd:"):
            fd_str = virtio_net[3:]
            netdev = f"dgram,id=net0,local.type=fd,local.str={fd_str}"
        else:
            raise ValueError(f"unsupported virtio_net spec: {virtio_net!r}")
        command.extend(
            [
                "-netdev",
                netdev,
                "-device",
                "virtio-net-device,netdev=net0,mac=52:54:00:12:34:56",
            ]
        )
    if gem_net is not None:
        if gem_net == "user":
            netdev = "user,id=net0"
        elif gem_net.startswith("fd:"):
            fd_str = gem_net[3:]
            netdev = f"dgram,id=net0,local.type=fd,local.str={fd_str}"
        else:
            raise ValueError(f"unsupported gem_net spec: {gem_net!r}")
        command.extend(
            [
                "-netdev",
                netdev,
                "-net",
                "nic,model=cadence_gem,macaddr=52:54:00:12:34:56,netdev=net0",
            ]
        )
    if e1000_net is not None:
        if e1000_net == "user":
            netdev = "user,id=net0"
        elif e1000_net.startswith("fd:"):
            fd_str = e1000_net[3:]
            netdev = f"dgram,id=net0,local.type=fd,local.str={fd_str}"
        else:
            raise ValueError(f"unsupported e1000_net spec: {e1000_net!r}")
        command.extend(
            [
                "-netdev",
                netdev,
                "-device",
                "e1000,netdev=net0,mac=52:54:00:12:34:56,romfile=",
            ]
        )
    if virtio_rng:
        command.extend(
            [
                "-object",
                "rng-random,id=rng0,filename=/dev/urandom",
                "-device",
                "virtio-rng-device,rng=rng0",
            ]
        )
    for index, spec in enumerate(virtio_9p):
        if ":" not in spec:
            raise ValueError(f"invalid virtio_9p spec (expected tag:path): {spec!r}")
        tag, host_dir = spec.split(":", 1)
        if not tag or len(tag) > 31 or "/" in tag or not host_dir:
            raise ValueError(f"invalid virtio_9p spec: {spec!r}")
        fs_id = f"fs{index}"
        command.extend(
            [
                "-fsdev",
                f"local,id={fs_id},path={host_dir},security_model=none",
                "-device",
                f"virtio-9p-device,fsdev={fs_id},mount_tag={tag}",
            ]
        )
    for spec in loader_files:
        if ":" not in spec:
            raise ValueError(f"invalid loader_file spec (expected addr:path): {spec!r}")
        addr_str, file_path = spec.split(":", 1)
        addr_val = int(addr_str, 0)
        command.extend(
            [
                "-device",
                f"loader,file={file_path},addr=0x{addr_val:x},force-raw=true",
            ]
        )
    return command
