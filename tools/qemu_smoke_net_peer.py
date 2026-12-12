"""Deterministic in-process Layer-2 Ethernet peer for QEMU VirtIO-Net tests.

Connects to QEMU `-netdev dgram,id=net0,local.type=fd,local.str=<N>` via an
AF_UNIX SOCK_DGRAM socketpair (zero host ports, zero flakiness) and implements:
  - ARP responder for 10.0.2.2 (gateway/peer) and 10.0.2.3 (DNS server)
  - DHCPv4 server (UDP 67 -> 68) offering lease 10.0.2.16/24, gw 10.0.2.2, dns 10.0.2.3
  - ICMPv4 Echo responder for 10.0.2.2 and 10.0.2.3
  - UDPv4 echo server on 10.0.2.2:7777 (replies `b"udp4:" + payload`)
  - RFC 1035 DNS A + AAAA server on 10.0.2.3:53 (`peer.micros.test` -> 10.0.2.2, fd00::2)
  - TCPv4 server on 10.0.2.2:8080 (echoes `payload.upper()`, clean FIN/ACK, RST on closed ports)
  - IPv6 NDP Neighbor Advertisement responder for fd00::2 and peer link-local
  - ICMPv6 Echo responder for fd00::2
  - UDPv6 echo server on [fd00::2]:7778 (replies `b"udp6:" + payload`)
  - TCPv6 server on [fd00::2]:8081 (echoes `payload.upper()`, clean FIN/ACK, RST on closed ports)
"""

from __future__ import annotations

import selectors
import socket
import struct
import threading

PEER_MAC = bytes((0x52, 0x54, 0x00, 0xAA, 0xBB, 0x01))
PEER_IPV4 = bytes((10, 0, 2, 2))
DNS_IPV4 = bytes((10, 0, 2, 3))
LEASE_IPV4 = bytes((10, 0, 2, 16))
SUBNET_MASK = bytes((255, 255, 255, 0))
PEER_IPV6 = socket.inet_pton(socket.AF_INET6, "fd00::2")
PEER_LL6 = socket.inet_pton(socket.AF_INET6, "fe80::5054:ff:feaa:bb01")

ETH_ARP = 0x0806
ETH_IPV4 = 0x0800
ETH_IPV6 = 0x86DD

DHCP_MAGIC = bytes((99, 130, 83, 99))


def rfc1071_checksum(data: bytes) -> int:
    if len(data) & 1:
        data = data + b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) | data[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def ipv4_l4_checksum(src: bytes, dst: bytes, proto: int, payload: bytes) -> int:
    pseudo = src + dst + struct.pack("!BBH", 0, proto, len(payload))
    return rfc1071_checksum(pseudo + payload)


def ipv6_l4_checksum(src: bytes, dst: bytes, next_hdr: int, payload: bytes) -> int:
    pseudo = src + dst + struct.pack("!I3xB", len(payload), next_hdr)
    return rfc1071_checksum(pseudo + payload)


def encode_dns_name(name: str) -> bytes:
    out = bytearray()
    for part in name.strip(".").split("."):
        if not part:
            continue
        raw = part.encode("ascii")
        out.append(len(raw))
        out.extend(raw)
    out.append(0)
    return bytes(out)


class VirtioNetPeer:
    def __init__(self) -> None:
        self._peer_sock, self._qemu_sock = socket.socketpair(
            socket.AF_UNIX, socket.SOCK_DGRAM
        )
        self._peer_sock.setblocking(False)
        self._stop = threading.Event()
        self._thread: threading.Thread | None = None
        self._tcp: dict[tuple, dict] = {}
        self._client_tcp: dict[tuple, dict] = {}
        self._next_iss = 0x30405060
        self._next_cli_port = 55000
        self.stats = {
            "rx_frames": 0,
            "tx_frames": 0,
            "arp_replies": 0,
            "dhcp_offers": 0,
            "dhcp_acks": 0,
            "icmp4_replies": 0,
            "udp4_echoes": 0,
            "dns_replies": 0,
            "tcp4_accepts": 0,
            "ndp_replies": 0,
            "icmp6_replies": 0,
            "udp6_echoes": 0,
            "tcp6_accepts": 0,
        }

    @property
    def qemu_fd(self) -> int:
        return self._qemu_sock.fileno()

    def start(self) -> None:
        self._thread = threading.Thread(
            target=self._run, name="micros-net-peer", daemon=True
        )
        self._thread.start()

    def stop(self) -> None:
        self._stop.set()
        if self._thread is not None:
            self._thread.join(timeout=2.0)
            self._thread = None
        for sock in (self._peer_sock, self._qemu_sock):
            try:
                sock.close()
            except OSError:
                pass

    def _send_eth(self, dst_mac: bytes, ethertype: int, payload: bytes) -> None:
        frame = dst_mac + PEER_MAC + struct.pack("!H", ethertype) + payload
        if len(frame) < 60:
            frame = frame + b"\x00" * (60 - len(frame))
        try:
            self._peer_sock.send(frame)
            self.stats["tx_frames"] += 1
        except OSError:
            pass

    def _send_ipv4(
        self, dst_mac: bytes, src_ip: bytes, dst_ip: bytes, proto: int, payload: bytes
    ) -> None:
        total_len = 20 + len(payload)
        hdr = bytearray(
            struct.pack(
                "!BBHHHBBH4s4s",
                0x45,
                0,
                total_len,
                0x1234,
                0x4000,
                64,
                proto,
                0,
                src_ip,
                dst_ip,
            )
        )
        csum = rfc1071_checksum(bytes(hdr))
        struct.pack_into("!H", hdr, 10, csum)
        self._send_eth(dst_mac, ETH_IPV4, bytes(hdr) + payload)

    def _send_ipv6(
        self,
        dst_mac: bytes,
        src_ip: bytes,
        dst_ip: bytes,
        next_hdr: int,
        payload: bytes,
        hop_limit: int = 64,
    ) -> None:
        hdr = struct.pack(
            "!IHBB16s16s",
            0x60000000,
            len(payload),
            next_hdr,
            hop_limit,
            src_ip,
            dst_ip,
        )
        self._send_eth(dst_mac, ETH_IPV6, hdr + payload)

    def _send_udp4(
        self,
        dst_mac: bytes,
        src_ip: bytes,
        dst_ip: bytes,
        sport: int,
        dport: int,
        payload: bytes,
    ) -> None:
        udp = bytearray(struct.pack("!HHHH", sport, dport, 8 + len(payload), 0))
        udp.extend(payload)
        csum = ipv4_l4_checksum(src_ip, dst_ip, 17, bytes(udp))
        struct.pack_into("!H", udp, 6, csum if csum != 0 else 0xFFFF)
        self._send_ipv4(dst_mac, src_ip, dst_ip, 17, bytes(udp))

    def _send_udp6(
        self,
        dst_mac: bytes,
        src_ip: bytes,
        dst_ip: bytes,
        sport: int,
        dport: int,
        payload: bytes,
    ) -> None:
        udp = bytearray(struct.pack("!HHHH", sport, dport, 8 + len(payload), 0))
        udp.extend(payload)
        csum = ipv6_l4_checksum(src_ip, dst_ip, 17, bytes(udp))
        struct.pack_into("!H", udp, 6, csum if csum != 0 else 0xFFFF)
        self._send_ipv6(dst_mac, src_ip, dst_ip, 17, bytes(udp))

    def _send_tcp(
        self,
        version: int,
        dst_mac: bytes,
        src_ip: bytes,
        dst_ip: bytes,
        sport: int,
        dport: int,
        seq: int,
        ack: int,
        flags: int,
        payload: bytes = b"",
    ) -> None:
        seg = bytearray(
            struct.pack(
                "!HHIIBBHHH",
                sport,
                dport,
                seq & 0xFFFFFFFF,
                ack & 0xFFFFFFFF,
                0x50,
                flags,
                16384,
                0,
                0,
            )
        )
        seg.extend(payload)
        if version == 4:
            csum = ipv4_l4_checksum(src_ip, dst_ip, 6, bytes(seg))
            struct.pack_into("!H", seg, 16, csum)
            self._send_ipv4(dst_mac, src_ip, dst_ip, 6, bytes(seg))
        else:
            csum = ipv6_l4_checksum(src_ip, dst_ip, 6, bytes(seg))
            struct.pack_into("!H", seg, 16, csum)
            self._send_ipv6(dst_mac, src_ip, dst_ip, 6, bytes(seg))

    def _handle_arp(self, src_mac: bytes, payload: bytes) -> None:
        if len(payload) < 28:
            return
        htype, ptype, hlen, plen, op = struct.unpack("!HHBBH", payload[:8])
        if htype != 1 or ptype != 0x0800 or hlen != 6 or plen != 4 or op != 1:
            return
        sha = payload[8:14]
        spa = payload[14:18]
        tpa = payload[24:28]
        if tpa in (PEER_IPV4, DNS_IPV4):
            reply = (
                struct.pack("!HHBBH", 1, 0x0800, 6, 4, 2)
                + PEER_MAC
                + tpa
                + sha
                + spa
            )
            self._send_eth(src_mac, ETH_ARP, reply)
            self.stats["arp_replies"] += 1

    def _handle_dhcp(self, src_mac: bytes, payload: bytes) -> None:
        if len(payload) < 240 or payload[0] != 1 or payload[236:240] != DHCP_MAGIC:
            return
        xid = payload[4:8]
        chaddr = payload[28:44]
        msg_type = 0
        pos = 240
        while pos < len(payload):
            opt = payload[pos]
            pos += 1
            if opt == 255:
                break
            if opt == 0:
                continue
            if pos >= len(payload):
                break
            olen = payload[pos]
            pos += 1
            if pos + olen > len(payload):
                break
            if opt == 53 and olen >= 1:
                msg_type = payload[pos]
            pos += olen
        if msg_type == 1:
            reply_type = 2
            self.stats["dhcp_offers"] += 1
        elif msg_type == 3:
            reply_type = 5
            self.stats["dhcp_acks"] += 1
        else:
            return
        resp = bytearray(240)
        resp[0] = 2  # BOOTREPLY
        resp[1] = 1  # Ethernet
        resp[2] = 6
        resp[4:8] = xid
        resp[16:20] = LEASE_IPV4
        resp[20:24] = PEER_IPV4
        resp[28:44] = chaddr
        resp[236:240] = DHCP_MAGIC
        resp.extend(bytes((53, 1, reply_type)))
        resp.extend(bytes((54, 4)) + PEER_IPV4)
        resp.extend(bytes((51, 4)) + struct.pack("!I", 3600))
        resp.extend(bytes((1, 4)) + SUBNET_MASK)
        resp.extend(bytes((3, 4)) + PEER_IPV4)
        resp.extend(bytes((6, 4)) + DNS_IPV4)
        resp.append(255)
        self._send_udp4(
            b"\xff\xff\xff\xff\xff\xff",
            PEER_IPV4,
            b"\xff\xff\xff\xff",
            67,
            68,
            bytes(resp),
        )

    def _handle_dns(
        self, src_mac: bytes, src_ip: bytes, sport: int, payload: bytes
    ) -> None:
        if len(payload) < 12:
            return
        qid, flags, qdcount, _, _, _ = struct.unpack("!HHHHHH", payload[:12])
        if (flags & 0x8000) != 0 or qdcount < 1:
            return
        labels: list[str] = []
        off = 12
        while off < len(payload):
            llen = payload[off]
            off += 1
            if llen == 0:
                break
            if off + llen > len(payload):
                return
            labels.append(payload[off : off + llen].decode("ascii", errors="ignore").lower())
            off += llen
        if off + 4 > len(payload):
            return
        qtype, qclass = struct.unpack("!HH", payload[off : off + 4])
        qend = off + 4
        qname = ".".join(labels)
        question = payload[12:qend]
        rd = flags & 0x0100
        answer = b""
        ancount = 0
        rcode = 3  # NXDOMAIN
        if qclass == 1 and qname == "peer.micros.test":
            rcode = 0
            if qtype == 1:
                answer = struct.pack("!HHHIH", 0xC00C, 1, 1, 60, 4) + PEER_IPV4
                ancount = 1
            elif qtype == 28:
                answer = struct.pack("!HHHIH", 0xC00C, 28, 1, 60, 16) + PEER_IPV6
                ancount = 1
            elif qtype == 16:
                txt = b"v=micros-os;arch=riscv64"
                rdata = bytes((len(txt),)) + txt
                answer = struct.pack("!HHHIH", 0xC00C, 16, 1, 60, len(rdata)) + rdata
                ancount = 1
            elif qtype == 15:
                rdata = struct.pack("!H", 10) + encode_dns_name("mail.micros.test")
                answer = struct.pack("!HHHIH", 0xC00C, 15, 1, 60, len(rdata)) + rdata
                ancount = 1
            elif qtype == 2:
                rdata = encode_dns_name("ns1.micros.test")
                answer = struct.pack("!HHHIH", 0xC00C, 2, 1, 60, len(rdata)) + rdata
                ancount = 1
        elif qclass == 1 and qname == "www.micros.test":
            rcode = 0
            if qtype in (5, 1, 255):
                rdata = encode_dns_name("peer.micros.test")
                answer = struct.pack("!HHHIH", 0xC00C, 5, 1, 60, len(rdata)) + rdata
                ancount = 1
        elif qclass == 1 and qname == "2.2.0.10.in-addr.arpa":
            rcode = 0
            if qtype in (12, 255):
                rdata = encode_dns_name("peer.micros.test")
                answer = struct.pack("!HHHIH", 0xC00C, 12, 1, 60, len(rdata)) + rdata
                ancount = 1
        resp_flags = 0x8400 | rd | rcode
        hdr = struct.pack("!HHHHHH", qid, resp_flags, 1, ancount, 0, 0)
        self._send_udp4(src_mac, DNS_IPV4, src_ip, 53, sport, hdr + question + answer)
        self.stats["dns_replies"] += 1

    def _handle_ntp(
        self, src_mac: bytes, src_ip: bytes, sport: int, payload: bytes
    ) -> None:
        if len(payload) < 48:
            return
        mode = payload[0] & 0x07
        if mode != 3:
            return
        # Deterministic Stratum-1 NTPv4 reply: 2026-12-13 00:00:00 UTC (Unix 1797120000)
        ntp_sec = 1797120000 + 2208988800
        resp = bytearray(48)
        resp[0] = (0 << 6) | (4 << 3) | 4  # LI=0, VN=4, Mode=4 (server)
        resp[1] = 1  # Stratum 1
        resp[2] = payload[2]
        resp[3] = 0xEC  # Precision ~-20
        resp[12:16] = b"LOCL"
        struct.pack_into("!II", resp, 16, ntp_sec - 1, 0)  # Reference Timestamp
        resp[24:32] = payload[40:48]  # Originate Timestamp = client Transmit Timestamp
        struct.pack_into("!II", resp, 32, ntp_sec, 0)  # Receive Timestamp
        struct.pack_into("!II", resp, 40, ntp_sec, 0)  # Transmit Timestamp
        self._send_udp4(src_mac, PEER_IPV4, src_ip, 123, sport, bytes(resp))
        self.stats["ntp_replies"] = self.stats.get("ntp_replies", 0) + 1

    def _finish_ctrl_probe(self, ctrl_key: tuple, msg: bytes) -> None:
        ctrl = self._tcp.pop(ctrl_key, None)
        if ctrl is None:
            return
        version, guest_ip, guest_port, peer_ip, ctrl_port = ctrl_key
        self._send_tcp(
            version,
            ctrl["src_mac"],
            peer_ip,
            guest_ip,
            ctrl_port,
            guest_port,
            ctrl["snd_nxt"],
            ctrl["rcv_nxt"],
            0x19,  # PSH | ACK | FIN
            msg,
        )

    def _start_client_probe(
        self, ctrl_key: tuple, guest_mac: bytes, guest_ip: bytes, line: str
    ) -> None:
        parts = line.strip().split()
        if len(parts) == 2 and parts[0] == "PROBE_HTTP":
            mode = "http"
            target_port = int(parts[1])
            user = ""
            pw = ""
        elif len(parts) == 4 and parts[0] == "PROBE_RLOGIN":
            mode = "rlogin"
            target_port = int(parts[1])
            user = parts[2]
            pw = parts[3]
        else:
            self._finish_ctrl_probe(ctrl_key, b"EXT_BAD_CMD\n")
            return
        cli_port = self._next_cli_port
        self._next_cli_port += 1
        iss = self._next_iss
        self._next_iss = (self._next_iss + 0x10000) & 0xFFFFFFFF
        cli_key = (4, guest_ip, target_port, PEER_IPV4, cli_port)
        self._client_tcp[cli_key] = {
            "ctrl_key": ctrl_key,
            "src_mac": guest_mac,
            "mode": mode,
            "user": user,
            "pw": pw,
            "state": "SYN_SENT",
            "step": 0,
            "snd_nxt": (iss + 1) & 0xFFFFFFFF,
            "rcv_nxt": 0,
            "rx": bytearray(),
            "fin_sent": False,
        }
        self._send_tcp(
            4, guest_mac, PEER_IPV4, guest_ip, cli_port, target_port, iss, 0, 0x02
        )

    def _client_send(self, cli_key: tuple, c: dict, payload: bytes, fin: bool = False) -> None:
        _, guest_ip, target_port, peer_ip, cli_port = cli_key
        flags = 0x18 if payload else 0x10
        if fin:
            flags |= 0x01
            c["fin_sent"] = True
        self._send_tcp(
            4,
            c["src_mac"],
            peer_ip,
            guest_ip,
            cli_port,
            target_port,
            c["snd_nxt"],
            c["rcv_nxt"],
            flags,
            payload,
        )
        c["snd_nxt"] = (c["snd_nxt"] + len(payload) + (1 if fin else 0)) & 0xFFFFFFFF

    def _handle_client_tcp(
        self,
        cli_key: tuple,
        seq: int,
        ack: int,
        flags: int,
        data: bytes,
    ) -> None:
        c = self._client_tcp.get(cli_key)
        if c is None:
            return
        if (flags & 0x04) != 0:
            self._client_tcp.pop(cli_key, None)
            self._finish_ctrl_probe(c["ctrl_key"], b"EXT_RST\n")
            return
        if c["state"] == "SYN_SENT":
            if (flags & 0x12) == 0x12 and ack == c["snd_nxt"]:
                c["rcv_nxt"] = (seq + 1) & 0xFFFFFFFF
                c["state"] = "ESTAB"
                if c["mode"] == "http":
                    req1 = (
                        b"GET /out.txt HTTP/1.1\r\n"
                        b"Host: 10.0.2.16\r\n"
                        b"Connection: keep-alive\r\n\r\n"
                    )
                    self._client_send(cli_key, c, req1)
                else:
                    self._client_send(cli_key, c, b"")
            return
        if data:
            if seq == c["rcv_nxt"]:
                c["rcv_nxt"] = (c["rcv_nxt"] + len(data)) & 0xFFFFFFFF
                c["rx"].extend(data)
            self._client_send(cli_key, c, b"")

        rx_bytes = bytes(c["rx"])
        norm_rx = rx_bytes.replace(b"\r\n", b"\n")
        if c["mode"] == "http":
            if c["step"] == 0 and b"HTTP/1.1 200 OK" in rx_bytes and b"ALPHA PERSISTED" in rx_bytes:
                c["rx"].clear()
                c["step"] = 1
                req2 = (
                    b"GET /../etc/shadow HTTP/1.1\r\n"
                    b"Host: 10.0.2.16\r\n"
                    b"Connection: close\r\n\r\n"
                )
                self._client_send(cli_key, c, req2)
            elif c["step"] == 1 and b"HTTP/1.1 403 Forbidden" in rx_bytes:
                c["step"] = 2
        elif c["mode"] == "rlogin":
            if c["step"] == 0 and b"login: " in rx_bytes:
                c["rx"].clear()
                c["step"] = 1
                self._client_send(cli_key, c, (c["user"] + "\r\n").encode("ascii"))
            elif c["step"] == 1 and b"Password: " in rx_bytes:
                c["rx"].clear()
                c["step"] = 2
                self._client_send(cli_key, c, b"wrongpw\r\n")
            elif c["step"] == 2 and b"Login incorrect" in rx_bytes and b"login: " in rx_bytes:
                c["rx"].clear()
                c["step"] = 3
                self._client_send(
                    cli_key, c, b"\xff\xfb\x01" + (c["user"] + "\r\n").encode("ascii")
                )
            elif c["step"] == 3 and b"Password: " in rx_bytes:
                c["rx"].clear()
                c["step"] = 4
                self._client_send(cli_key, c, (c["pw"] + "\r\n").encode("ascii"))
            elif c["step"] == 4 and b"$ " in rx_bytes:
                c["rx"].clear()
                c["step"] = 5
                # Interactive VT100 line edit: Left x2, mid-line insert "D_", Ctrl-E, Enter -> "echo ED_OK"
                self._client_send(cli_key, c, b"echo EOK\x1b[D\x1b[DD_\x05\r")
            elif (
                c["step"] == 5
                and b"\nED_OK\n" in norm_rx
                and b"$ " in norm_rx.split(b"\nED_OK\n", 1)[1]
            ):
                c["rx"].clear()
                c["step"] = 6
                # Up arrow recalls "echo ED_OK", Backspace deletes 'K', type '2', Enter -> "echo ED_O2"
                self._client_send(cli_key, c, b"\x1b[A\x7f2\r")
            elif (
                c["step"] == 6
                and b"\nED_O2\n" in norm_rx
                and b"$ " in norm_rx.split(b"\nED_O2\n", 1)[1]
            ):
                c["rx"].clear()
                c["step"] = 7
                # Tab completes "hist" -> "history ", Enter lists recalled history
                self._client_send(cli_key, c, b"hist\t\r")
            elif (
                c["step"] == 7
                and b"2  echo ED_O2\n" in norm_rx
                and b"$ " in norm_rx.split(b"2  echo ED_O2\n", 1)[1]
            ):
                c["rx"].clear()
                c["step"] = 8
                self._client_send(cli_key, c, b"id -un; tty; uname -s; exit\r")

        if (flags & 0x01) != 0:
            c["rcv_nxt"] = (c["rcv_nxt"] + 1) & 0xFFFFFFFF
            self._client_send(cli_key, c, b"", fin=not c["fin_sent"])
            self._client_tcp.pop(cli_key, None)
            if c["mode"] == "http" and c["step"] == 2:
                self._finish_ctrl_probe(c["ctrl_key"], b"EXT_HTTP_OK\n")
            elif (
                c["mode"] == "rlogin"
                and c["step"] == 8
                and c["user"].encode("ascii") in rx_bytes
                and b"/dev/pts/" in rx_bytes
                and b"micros" in rx_bytes
            ):
                self._finish_ctrl_probe(c["ctrl_key"], b"EXT_RLOGIN_OK\n")
            else:
                self._finish_ctrl_probe(
                    c["ctrl_key"], f"EXT_FAIL step={c['step']}\n".encode("ascii")
                )

    def _handle_tcp(
        self,
        version: int,
        src_mac: bytes,
        src_ip: bytes,
        dst_ip: bytes,
        segment: bytes,
    ) -> None:
        if len(segment) < 20:
            return
        sport, dport, seq, ack, off_byte, flags, _, _, _ = struct.unpack(
            "!HHIIBBHHH", segment[:20]
        )
        hdr_len = (off_byte >> 4) * 4
        if hdr_len < 20 or hdr_len > len(segment):
            return
        data = segment[hdr_len:]
        listen_port = 8080 if version == 4 else 8081
        key = (version, src_ip, sport, dst_ip, dport)

        if key in self._client_tcp:
            self._handle_client_tcp(key, seq, ack, flags, data)
            return

        allowed_ports = (listen_port, 80, 8082) if version == 4 else (listen_port, 80)
        if dport not in allowed_ports:
            if (flags & 0x04) == 0:
                rst_ack = (seq + len(data) + (1 if (flags & 0x03) else 0)) & 0xFFFFFFFF
                self._send_tcp(
                    version, src_mac, dst_ip, src_ip, dport, sport, 0, rst_ack, 0x14
                )
            return

        if (flags & 0x04) != 0:
            self._tcp.pop(key, None)
            return

        if (flags & 0x02) != 0 and (flags & 0x10) == 0:
            iss = self._next_iss
            self._next_iss = (self._next_iss + 0x10000) & 0xFFFFFFFF
            rcv_nxt = (seq + 1) & 0xFFFFFFFF
            self._tcp[key] = {
                "src_mac": src_mac,
                "snd_nxt": (iss + 1) & 0xFFFFFFFF,
                "rcv_nxt": rcv_nxt,
                "http_buf": bytearray(),
                "http_sent": False,
                "probe_started": False,
            }
            self._send_tcp(
                version, src_mac, dst_ip, src_ip, dport, sport, iss, rcv_nxt, 0x12
            )
            self.stats["tcp4_accepts" if version == 4 else "tcp6_accepts"] += 1
            return

        conn = self._tcp.get(key)
        if conn is None:
            return
        if data:
            if seq == conn["rcv_nxt"]:
                conn["rcv_nxt"] = (conn["rcv_nxt"] + len(data)) & 0xFFFFFFFF
                if dport == 8082:
                    conn["http_buf"].extend(data)
                    self._send_tcp(
                        version,
                        src_mac,
                        dst_ip,
                        src_ip,
                        dport,
                        sport,
                        conn["snd_nxt"],
                        conn["rcv_nxt"],
                        0x10,
                    )
                    if not conn["probe_started"] and b"\n" in conn["http_buf"]:
                        conn["probe_started"] = True
                        line = bytes(conn["http_buf"]).decode("ascii", errors="replace")
                        self._start_client_probe(key, src_mac, src_ip, line)
                elif dport == 80:
                    conn["http_buf"].extend(data)
                    if not conn["http_sent"] and (
                        b"\r\n\r\n" in conn["http_buf"] or b"\n\n" in conn["http_buf"]
                    ):
                        conn["http_sent"] = True
                        req_bytes = bytes(conn["http_buf"])
                        if req_bytes.startswith(b"GET /hello "):
                            body = b"hello from micros\n"
                            resp = (
                                b"HTTP/1.1 200 OK\r\n"
                                b"Content-Type: text/plain\r\n"
                                b"Content-Length: " + str(len(body)).encode("ascii") + b"\r\n"
                                b"Connection: close\r\n\r\n" + body
                            )
                        elif req_bytes.startswith(b"GET /chunked "):
                            resp = (
                                b"HTTP/1.1 200 OK\r\n"
                                b"Transfer-Encoding: chunked\r\n"
                                b"Connection: close\r\n\r\n"
                                b"6\r\nchunk-\r\n3\r\nok\n\r\n0\r\n\r\n"
                            )
                        else:
                            resp = (
                                b"HTTP/1.1 404 Not Found\r\n"
                                b"Content-Length: 9\r\n"
                                b"Connection: close\r\n\r\n"
                                b"not found"
                            )
                        self._send_tcp(
                            version,
                            src_mac,
                            dst_ip,
                            src_ip,
                            dport,
                            sport,
                            conn["snd_nxt"],
                            conn["rcv_nxt"],
                            0x19,  # PSH | ACK | FIN
                            resp,
                        )
                        conn["snd_nxt"] = (conn["snd_nxt"] + len(resp) + 1) & 0xFFFFFFFF
                    else:
                        self._send_tcp(
                            version,
                            src_mac,
                            dst_ip,
                            src_ip,
                            dport,
                            sport,
                            conn["snd_nxt"],
                            conn["rcv_nxt"],
                            0x10,
                        )
                else:
                    echo = data.upper()
                    self._send_tcp(
                        version,
                        src_mac,
                        dst_ip,
                        src_ip,
                        dport,
                        sport,
                        conn["snd_nxt"],
                        conn["rcv_nxt"],
                        0x18,
                        echo,
                    )
                    conn["snd_nxt"] = (conn["snd_nxt"] + len(echo)) & 0xFFFFFFFF
            else:
                self._send_tcp(
                    version,
                    src_mac,
                    dst_ip,
                    src_ip,
                    dport,
                    sport,
                    conn["snd_nxt"],
                    conn["rcv_nxt"],
                    0x10,
                )
        if (flags & 0x01) != 0:
            conn["rcv_nxt"] = (conn["rcv_nxt"] + 1) & 0xFFFFFFFF
            if dport == 8082:
                self._send_tcp(
                    version,
                    src_mac,
                    dst_ip,
                    src_ip,
                    dport,
                    sport,
                    conn["snd_nxt"],
                    conn["rcv_nxt"],
                    0x10,
                )
                return
            fin_flags = 0x10 if conn.get("http_sent") else 0x11
            self._send_tcp(
                version,
                src_mac,
                dst_ip,
                src_ip,
                dport,
                sport,
                conn["snd_nxt"],
                conn["rcv_nxt"],
                fin_flags,
            )
            if (fin_flags & 0x01) != 0:
                conn["snd_nxt"] = (conn["snd_nxt"] + 1) & 0xFFFFFFFF
            self._tcp.pop(key, None)

    def _handle_ipv4(self, src_mac: bytes, packet: bytes) -> None:
        if len(packet) < 20:
            return
        ihl = (packet[0] & 0x0F) * 4
        if (packet[0] >> 4) != 4 or ihl < 20 or ihl > len(packet):
            return
        total_len = struct.unpack("!H", packet[2:4])[0]
        if total_len < ihl or total_len > len(packet):
            return
        proto = packet[9]
        src_ip = packet[12:16]
        dst_ip = packet[16:20]
        payload = packet[ihl:total_len]

        if proto == 17 and len(payload) >= 8:
            sport, dport, ulen, _ = struct.unpack("!HHHH", payload[:8])
            if ulen < 8 or ulen > len(payload):
                return
            upayload = payload[8:ulen]
            if dport == 67:
                self._handle_dhcp(src_mac, upayload)
            elif dst_ip == DNS_IPV4 and dport == 53:
                self._handle_dns(src_mac, src_ip, sport, upayload)
            elif dst_ip == PEER_IPV4 and dport == 123:
                self._handle_ntp(src_mac, src_ip, sport, upayload)
            elif dst_ip == PEER_IPV4 and dport == 7777:
                self._send_udp4(
                    src_mac, PEER_IPV4, src_ip, 7777, sport, b"udp4:" + upayload
                )
                self.stats["udp4_echoes"] += 1
        elif proto == 1 and dst_ip in (PEER_IPV4, DNS_IPV4) and len(payload) >= 8:
            if payload[0] == 8 and payload[1] == 0:
                reply = bytearray(payload)
                reply[0] = 0
                reply[2] = 0
                reply[3] = 0
                csum = rfc1071_checksum(bytes(reply))
                struct.pack_into("!H", reply, 2, csum)
                self._send_ipv4(src_mac, dst_ip, src_ip, 1, bytes(reply))
                self.stats["icmp4_replies"] += 1
        elif proto == 6 and dst_ip == PEER_IPV4:
            self._handle_tcp(4, src_mac, src_ip, dst_ip, payload)

    def _handle_ipv6(self, src_mac: bytes, packet: bytes) -> None:
        if len(packet) < 40 or (packet[0] >> 4) != 6:
            return
        plen = struct.unpack("!H", packet[4:6])[0]
        next_hdr = packet[6]
        src_ip = packet[8:24]
        dst_ip = packet[24:40]
        if 40 + plen > len(packet):
            return
        payload = packet[40 : 40 + plen]

        if next_hdr == 58 and len(payload) >= 8:
            itype = payload[0]
            if itype == 135 and len(payload) >= 24:
                target = payload[8:24]
                if target in (PEER_IPV6, PEER_LL6):
                    na = bytearray(
                        struct.pack("!BBHI16sBB6s", 136, 0, 0, 0x60000000, target, 2, 1, PEER_MAC)
                    )
                    csum = ipv6_l4_checksum(target, src_ip, 58, bytes(na))
                    struct.pack_into("!H", na, 2, csum)
                    self._send_ipv6(src_mac, target, src_ip, 58, bytes(na), hop_limit=255)
                    self.stats["ndp_replies"] += 1
            elif itype == 128 and payload[1] == 0 and dst_ip == PEER_IPV6:
                reply = bytearray(payload)
                reply[0] = 129
                reply[2] = 0
                reply[3] = 0
                csum = ipv6_l4_checksum(PEER_IPV6, src_ip, 58, bytes(reply))
                struct.pack_into("!H", reply, 2, csum)
                self._send_ipv6(src_mac, PEER_IPV6, src_ip, 58, bytes(reply))
                self.stats["icmp6_replies"] += 1
        elif next_hdr == 17 and dst_ip == PEER_IPV6 and len(payload) >= 8:
            sport, dport, ulen, _ = struct.unpack("!HHHH", payload[:8])
            if ulen >= 8 and ulen <= len(payload) and dport == 7778:
                upayload = payload[8:ulen]
                self._send_udp6(
                    src_mac, PEER_IPV6, src_ip, 7778, sport, b"udp6:" + upayload
                )
                self.stats["udp6_echoes"] += 1
        elif next_hdr == 6 and dst_ip == PEER_IPV6:
            self._handle_tcp(6, src_mac, src_ip, dst_ip, payload)

    def handle_frame(self, frame: bytes) -> None:
        if len(frame) < 14:
            return
        self.stats["rx_frames"] += 1
        src_mac = frame[6:12]
        ethertype = struct.unpack("!H", frame[12:14])[0]
        payload = frame[14:]
        if ethertype == ETH_ARP:
            self._handle_arp(src_mac, payload)
        elif ethertype == ETH_IPV4:
            self._handle_ipv4(src_mac, payload)
        elif ethertype == ETH_IPV6:
            self._handle_ipv6(src_mac, payload)

    def _run(self) -> None:
        sel = selectors.DefaultSelector()
        sel.register(self._peer_sock, selectors.EVENT_READ)
        try:
            while not self._stop.is_set():
                events = sel.select(0.05)
                for _, _ in events:
                    try:
                        frame = self._peer_sock.recv(2048)
                    except OSError:
                        return
                    if not frame:
                        return
                    self.handle_frame(frame)
        finally:
            sel.close()
