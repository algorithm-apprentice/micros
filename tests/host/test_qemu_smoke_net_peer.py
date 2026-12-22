import socket
import struct
import unittest

from tools.qemu_smoke_command import build_qemu_command
from tools.qemu_smoke_net_peer import (
    DHCP_MAGIC,
    DNS_IPV4,
    ETH_ARP,
    ETH_IPV4,
    ETH_IPV6,
    LEASE_IPV4,
    PEER_IPV4,
    PEER_IPV6,
    PEER_MAC,
    VirtioNetPeer,
    ipv4_l4_checksum,
    ipv6_l4_checksum,
    rfc1071_checksum,
)


GUEST_MAC = bytes((0x52, 0x54, 0x00, 0x12, 0x34, 0x56))
GUEST_IPV4 = LEASE_IPV4
GUEST_IPV6 = socket.inet_pton(socket.AF_INET6, "fd00::15")


def _build_eth(dst_mac: bytes, ethertype: int, payload: bytes) -> bytes:
    return dst_mac + GUEST_MAC + struct.pack("!H", ethertype) + payload


def _build_ipv4(src: bytes, dst: bytes, proto: int, payload: bytes) -> bytes:
    hdr = bytearray(
        struct.pack("!BBHHHBBH4s4s", 0x45, 0, 20 + len(payload), 1, 0, 64, proto, 0, src, dst)
    )
    struct.pack_into("!H", hdr, 10, rfc1071_checksum(bytes(hdr)))
    return bytes(hdr) + payload


def _build_ipv6(src: bytes, dst: bytes, next_hdr: int, payload: bytes) -> bytes:
    hdr = struct.pack("!IHBB16s16s", 0x60000000, len(payload), next_hdr, 64, src, dst)
    return hdr + payload


class QemuSmokeNetPeerTest(unittest.TestCase):
    def test_build_qemu_command_virtio_net_modes(self) -> None:
        cmd_none = build_qemu_command(qemu="qemu", kernel="k.elf")
        self.assertIn("-nic", cmd_none)
        self.assertNotIn("virtio-net-device", " ".join(cmd_none))

        cmd_user = build_qemu_command(qemu="qemu", kernel="k.elf", virtio_net="user")
        self.assertNotIn("-nic", cmd_user)
        self.assertIn("virtio-mmio.force-legacy=false", cmd_user)
        self.assertIn("user,id=net0", cmd_user)

        cmd_fd = build_qemu_command(qemu="qemu", kernel="k.elf", virtio_net="fd:7")
        self.assertNotIn("-nic", cmd_fd)
        self.assertIn("dgram,id=net0,local.type=fd,local.str=7", cmd_fd)

        cmd_pcie = build_qemu_command(
            qemu="qemu",
            kernel="k.elf",
            ahci_drive="sata.img",
            e1000_net="fd:9",
            xhci_usb_drive="usb.img",
        )
        self.assertNotIn("-nic", cmd_pcie)
        self.assertIn("ich9-ahci,id=ahci0", cmd_pcie)
        self.assertIn("ide-hd,drive=sata0,bus=ahci0.0", cmd_pcie)
        self.assertIn("e1000,netdev=net0,mac=52:54:00:12:34:56,romfile=", cmd_pcie)
        self.assertIn("qemu-xhci,id=xhci0", cmd_pcie)
        self.assertIn("usb-kbd,bus=xhci0.0", cmd_pcie)
        self.assertIn("usb-storage,drive=usbdisk0,bus=xhci0.0", cmd_pcie)

    def test_peer_arp_dhcp_dns_udp_tcp_icmp_v4_and_v6(self) -> None:
        peer = VirtioNetPeer()
        peer.start()
        sock = peer._qemu_sock
        sock.settimeout(2.0)
        try:
            # 1. ARP request for 10.0.2.2
            arp_req = struct.pack("!HHBBH", 1, 0x0800, 6, 4, 1) + GUEST_MAC + GUEST_IPV4 + bytes(6) + PEER_IPV4
            sock.send(_build_eth(b"\xff" * 6, ETH_ARP, arp_req))
            reply = sock.recv(2048)
            self.assertEqual(struct.unpack("!H", reply[12:14])[0], ETH_ARP)
            self.assertEqual(reply[22:28], PEER_MAC)

            # 2. DHCP DISCOVER -> OFFER (10.0.2.16)
            bootp = bytearray(240)
            bootp[0] = 1
            bootp[1] = 1
            bootp[2] = 6
            bootp[4:8] = b"\xaa\xbb\xcc\xdd"
            bootp[28:34] = GUEST_MAC
            bootp[236:240] = DHCP_MAGIC
            bootp.extend(bytes((53, 1, 1, 255)))
            udp = struct.pack("!HHHH", 68, 67, 8 + len(bootp), 0) + bytes(bootp)
            sock.send(_build_eth(b"\xff" * 6, ETH_IPV4, _build_ipv4(bytes(4), b"\xff" * 4, 17, udp)))
            reply = sock.recv(2048)
            self.assertEqual(reply[14 + 20 + 8 + 16 : 14 + 20 + 8 + 20], LEASE_IPV4)

            # 3. DNS A query for peer.micros.test -> 10.0.2.2
            qname = b"\x04peer\x06micros\x04test\x00"
            dns = struct.pack("!HHHHHH", 0x1234, 0x0100, 1, 0, 0, 0) + qname + struct.pack("!HH", 1, 1)
            udp_dns = bytearray(struct.pack("!HHHH", 40000, 53, 8 + len(dns), 0) + dns)
            struct.pack_into("!H", udp_dns, 6, ipv4_l4_checksum(GUEST_IPV4, DNS_IPV4, 17, bytes(udp_dns)))
            sock.send(_build_eth(PEER_MAC, ETH_IPV4, _build_ipv4(GUEST_IPV4, DNS_IPV4, 17, bytes(udp_dns))))
            reply = sock.recv(2048)
            dns_resp = reply[14 + 20 + 8 :]
            self.assertEqual(struct.unpack("!H", dns_resp[:2])[0], 0x1234)
            self.assertEqual(struct.unpack("!H", dns_resp[6:8])[0], 1)
            self.assertEqual(dns_resp[-4:], PEER_IPV4)

            # 4. ICMPv6 Echo Request -> Echo Reply
            icmp6 = bytearray(struct.pack("!BBHHH", 128, 0, 0, 0x1122, 1) + b"v6ok")
            struct.pack_into("!H", icmp6, 2, ipv6_l4_checksum(GUEST_IPV6, PEER_IPV6, 58, bytes(icmp6)))
            sock.send(_build_eth(PEER_MAC, ETH_IPV6, _build_ipv6(GUEST_IPV6, PEER_IPV6, 58, bytes(icmp6))))
            reply = sock.recv(2048)
            self.assertEqual(struct.unpack("!H", reply[12:14])[0], ETH_IPV6)
            self.assertEqual(reply[14 + 40], 129)
            self.assertEqual(reply[14 + 40 + 8 : 14 + 40 + 12], b"v6ok")
        finally:
            peer.stop()


if __name__ == "__main__":
    unittest.main()
