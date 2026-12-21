#!/usr/bin/env -S python3.15 -E -S -B

"""Drive the unified 11-service self-hosting full-POSIX OS (4-hart SMP + MFS + VirtIO-Net + DS/SCHED/RS) across two boots."""

import argparse
import os
from pathlib import Path
import shutil
import sys
import tempfile

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools import qemu_smoke_cli
from tools.run_qemu_blk_reboot import build_smoke_argv
from tools.run_qemu_ext2_root import verify_host_ext2


PASS = "MICROS_FULL_OS_TEST_PASS init=production shell=foreground resources=baseline"
M20_BENCH_PASS = "MICROS_M20_BENCH_PASS async_vfs=senda speedup=4h_lt_1h bkl=0 order_violations=0"
BOOT1_PASS = "MICROS_OS_FULL_BOOT1_PASS elf_pages=large spawn=28x24 smp=4harts mfs=written net=v4v6dns"
BOOT2_PASS = "MICROS_OS_FULL_BOOT2_PASS persisted=ok net=ok"
SUITE_NAMES = ("all", "core", "net", "toolchain")
SHARD_SUITES = ("core", "net", "toolchain")
MAX_TTY_COMMAND_BYTES = 254

PS_CHECK_STEP = (
    "ps | awk -v s=$$ 'NR==1&&$0==\"PID PPID STATE COMMAND\"{h=1} /^1 0 RUN init$/{i=1} $1==s&&$2==1&&$3==\"RUN\"&&$4==\"sh\"{x=1} $2==s&&$3==\"RUN\"&&$4==\"ps\"{p=1} END{print \"PS_OK=\" h i x p}'",
    ("PS_OK=1111",),
)

_PREAMBLE_ALICE = (
    (
        'groupadd dev && useradd -m -g dev -s /bin/sh alice && printf "secret2\\nsecret2\\n" | passwd alice && echo PRE_U_OK',
        ("PRE_U_OK",),
    ),
)
_PREAMBLE_PERSIST_FILES = (
    (
        'printf "ALPHA PERSISTED\\n" > /persist/out.txt && printf "/* C17_SELFHOST */\\nint main(void){return 0;}\\n" > /persist/hello.c && echo PRE_F_OK',
        ("PRE_F_OK",),
    ),
)
_EPILOGUE_UMOUNT_RUN = (
    ("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",)),
)
_BOOT2_ETC_CORE_STEP = (
    "find /etc -type f | sort",
    (
        "/etc/.pwd.lock",
        "/etc/fstab",
        "/etc/group",
        "/etc/hostname",
        "/etc/motd",
        "/etc/passwd",
        "/etc/profile",
        "/etc/rc",
        "/etc/rc.conf",
        "/etc/rc.d/crond",
        "/etc/rc.d/httpd",
        "/etc/rc.d/sshd",
        "/etc/rc.d/syslogd",
        "/etc/rc.shutdown",
        "/etc/resolv.conf",
        "/etc/shadow",
        "/etc/sudoers",
        "/etc/syslog.conf",
    ),
)
_BOOT2_ETC_NET_STEP = (
    "find /etc/ssh /etc/ssl /etc/wireguard -type f | sort",
    (
        "/etc/ssh/ssh_host_ed25519_key",
        "/etc/ssh/ssh_host_ed25519_key.pub",
        "/etc/ssl/ca.key",
        "/etc/ssl/ca.pem",
        "/etc/ssl/server.key",
        "/etc/ssl/server.pem",
        "/etc/wireguard/wg0.conf",
    ),
)

# Exact contiguous domain partition of _all_boot_steps(1) [0..275) and _all_boot_steps(2) [0..257).
# Each entry is (start, end, domain) where domain is "common", "core", "net", or "toolchain".
BOOT2_ETC_STEP_INDEX = 46
BOOT1_DOMAIN_SLICES = (
    (0, 1, "common"),       # uname -s
    (1, 3, "core"),         # /sbin/osfulltest boot1 + /persist seed files
    (3, 4, "toolchain"),    # Clang/LLD PIE hello
    (4, 8, "net"),          # IPv4 host/ping/nc/httpget
    (8, 16, "core"),        # /usr/include SDK + /dev + /proc/version/mounts
    (16, 21, "toolchain"),  # ar/nm/strings/.so/dlopen + IEEE-754 math + SDK app
    (21, 29, "core"),       # multi-user alice/passwd/su + ps -e + /proc/services
    (29, 41, "net"),        # httpd/rlogind + RS supervised crasher/web
    (41, 51, "core"),       # gzip/pax/tar/sha256sum/base64/free/reboot perm
    (51, 53, "net"),        # ifconfig eth0 + /proc/net
    (53, 54, "core"),       # top -b -n 1
    (54, 68, "net"),        # SSH-2/SFTP/SCP + TLS 1.3/X.509/HTTPS
    (68, 90, "core"),       # syslogd/crond + sticky/chroot + mkfs.mfs + /etc/rc + shebangs + shutdown
    (90, 94, "net"),        # dig + ntpdate + arp + route
    (94, 97, "core"),       # ulimit / rlimit
    (97, 104, "toolchain"), # readelf/objdump/strace/mdb/ET_CORE
    (104, 113, "core"),     # dynamic mounts (tmpfs/MS_BIND/remount)
    (113, 126, "net"),      # route/arp/ifconfig mtu + fwctl/conntrack
    (126, 144, "toolchain"),# Stage N6 perf/vmstat + Stage N7 ASLR/PIE/ld.so/ldd
    (144, 158, "core"),     # Stage N8 visudo/sudo + pledge/unveil/sandbox
    (158, 169, "net"),      # Stage N9 WireGuard wg0 VPN
    (169, 202, "core"),     # Stage N10 swap/OOM + N11 containers/cgroups + N12 SMP locks + N13 loopback/MCRYPT1
    (202, 249, "net"),      # Stage N14 NetNS/NAT + N15 live RS NET/SCHED reincarnation + N16 L2 bridge/IPv6 fwd
    (249, 253, "toolchain"),# Stage N18 Clang/LLD DWARF v4 + mdb source debugging
    (253, 289, "core"),     # Stage N20 M17 + Stage N21 M18 5-service RS recovery + M23.1 RS Live Update + M23.2 RTC/PCI/MIB services
    (289, 291, "common"),   # ps + exit
)

BOOT2_DOMAIN_SLICES = (
    (0, 1, "common"),       # uname -s
    (1, 2, "core"),         # /sbin/osfulltest boot2
    (2, 6, "toolchain"),    # Clang/LLD PIE hello/dlhost/fpcalc/sdkapp
    (6, 13, "core"),        # persisted alice login/su/sticky/passwd/userdel
    (13, 17, "toolchain"),  # ar/strip/nm/strings
    (17, 21, "net"),        # IPv6 host/ping/nc/httpget
    (21, 31, "core"),       # /usr/include/sys + /dev + /proc/{uptime,cpuinfo,meminfo,platform,services}
    (31, 37, "net"),        # httpd/rlogind + netstat/ifconfig
    (37, 38, "core"),       # top -bn1 -p 1
    (38, 46, "net"),        # stop daemons + RS crasher/web
    (46, 47, "core"),       # find /etc (core subset in core shard, full in all; net checks crypto subset)
    (47, 48, "net"),        # /etc/resolv.conf
    (48, 49, "toolchain"),  # /bin/[ -x /usr/libexec/osfull/hello ]
    (49, 50, "core"),       # wc -l /etc/passwd
    (50, 51, "toolchain"),  # basename /usr/libexec/osfull/hello
    (51, 61, "core"),       # persisted gzip/sha256sum/tar/base64/free/poweroff/halt perm
    (61, 75, "net"),        # persisted SSH-2/SFTP/SCP + TLS 1.3 HTTPS
    (75, 98, "core"),       # persisted syslogd/crond + sticky/chroot + fsck.mfs + /etc/rc + shutdown + shebangs
    (98, 102, "net"),       # dig + ntpdate + arp + route
    (102, 105, "core"),     # ulimit / rlimit
    (105, 112, "toolchain"),# readelf/objdump/strace/mdb/ET_CORE
    (112, 120, "core"),     # dynamic mounts + <sys/mount.h>
    (120, 131, "net"),      # fwctl/route/arp
    (131, 147, "toolchain"),# Stage N6 perf/vmstat + Stage N7 ASLR/PIE/ld.so/ldd
    (147, 161, "core"),     # Stage N8 visudo/sudo + pledge/unveil/sandbox
    (161, 170, "net"),      # Stage N9 WireGuard wg0 persistence
    (170, 202, "core"),     # Stage N10 swap + N11 containers + N12 SMP locks + N13 loopback/MCRYPT1
    (202, 243, "net"),      # Stage N14 NetNS/NAT + N15 live RS NET/SCHED + N16 L2 bridge/IPv6 fwd
    (243, 247, "toolchain"),# Stage N18 Clang/LLD DWARF v4 + mdb cold-reboot source debugging
    (247, 255, "core"),     # Stage N20 persisted M17 + Stage N21 persisted M18 crash-recovery durability
    (255, 257, "common"),   # ps + exit
)


def _all_boot_steps(boot_number):
    is_boot1 = boot_number == 1
    probe_cmd = "/sbin/osfulltest boot1" if is_boot1 else "/sbin/osfulltest boot2"
    probe_pass = BOOT1_PASS if is_boot1 else BOOT2_PASS
    if is_boot1:
        commands = (
            ("uname -s", ("micros",)),
            (probe_cmd, (M20_BENCH_PASS, probe_pass)),
            (
                'printf "ALPHA PERSISTED\\n" > /persist/out.txt && printf "/* C17_SELFHOST */\\nint main(void){return 0;}\\n" > /persist/hello.c && echo PRE_F_OK',
                ("PRE_F_OK",),
            ),
            ("/usr/libexec/osfull/hello", ("OSFULL_HELLO=37",)),
            (
                "host peer.micros.test",
                ("peer.micros.test has address 10.0.2.2", "peer.micros.test has IPv6 address fd00::2"),
            ),
            (
                "ping -q -c 1 10.0.2.2",
                (
                    "PING 10.0.2.2 (10.0.2.2): 16 data bytes",
                    "--- 10.0.2.2 ping statistics ---",
                    "1 packets transmitted, 1 received, 0% packet loss",
                ),
            ),
            (
                'echo "hello-net" | nc 10.0.2.2 8080',
                ("HELLO-NET",),
            ),
            (
                "httpget http://peer.micros.test/hello && awk '/^cpu[0-9]+ / && $7+0>0{n++}END{print \"PLIC_SMP=\" (n>=2)}' /proc/stat",
                ("hello from micros", "PLIC_SMP=1"),
            ),
            ("find /usr/include -type f | wc -l | tr -d ' '", ("108",)),
            ("grep -q _XOPEN_UNIX /usr/include/unistd.h && echo SDK_OK", ("SDK_OK",)),
            ("test -c /dev/null && test -c /dev/urandom && test -b /dev/vdb && test -b /dev/vdb1 && test -x /bin/mkfs.vfat && test -x /bin/mkfs.ext2 && test -L /proc/self && echo DEV_OK", ("DEV_OK",)),
            ("echo silence >/dev/null && dd if=/dev/zero bs=16 count=1 2>/dev/null | wc -c | tr -d ' '", ("16",)),
            ("ls /dev | grep -q urandom && echo DEV_LS_OK", ("DEV_LS_OK",)),
            ("readlink /proc/self >/dev/null && echo RL_OK", ("RL_OK",)),
            ("cat /proc/version", ("micros 0.1.0 riscv64 (POSIX.1-2024 + XSI)",)),
            ("grep -q '^ext2 / ext2 rw 0 0$' /proc/mounts && echo PROC_MNT_OK", ("PROC_MNT_OK",)),
            (
                'ar t /usr/libexec/osfull/libcalc.a && nm -g /usr/libexec/osfull/libcalc.a | grep -q " T calc" && echo AR_NM_OK',
                ("calc.o", "AR_NM_OK"),
            ),
            (
                'nm -g /usr/libexec/osfull/libplug.so | grep -q " T pfn" && strings /usr/libexec/osfull/libplug.so | grep -q SO_V1 && echo SO_INSP_OK',
                ("SO_INSP_OK",),
            ),
            ("/usr/libexec/osfull/dlhost", ("DL_SO=66",)),
            ("/usr/libexec/osfull/fpcalc", ("FP_OK=1.4142 1.0000 32.0 6.50 1",)),
            ("/usr/libexec/osfull/sdkapp", ("SDK_ERR=2", "SDK_SELF=43 4 main")),
            (
                'groupadd dev && useradd -m -g dev -s /bin/sh alice && printf "secret1\\nsecret1\\n" | passwd alice && echo U1_OK',
                ("U1_OK",),
            ),
            (
                "su - alice -c 'id -un && pwd && echo hi > $HOME/note && cat $HOME/note'",
                ("alice", "/home/alice", "hi"),
            ),
            (
                "su alice -c 'cat /etc/shadow 2>/dev/null || echo SHADOW_OK'",
                ("SHADOW_OK",),
            ),
            (
                "su alice -c 'useradd x 2>/dev/null || echo ADMIN_OK'",
                ("ADMIN_OK",),
            ),
            (
                'su alice -c \'printf "secret1\\nsecret2\\nsecret2\\n" | passwd\' && echo SPW_OK',
                ("SPW_OK",),
            ),
            (
                'printf "rootpw\\nrootpw\\n" | passwd root && su alice -c \'printf "rootpw\\n" | su root -c "id -un"\'',
                ("root",),
            ),
            (
                "ps -e | awk '/\\[(ds|sched|rs)\\]/{c++} END{print \"SVC_CP=\" c}'",
                ("SVC_CP=3",),
            ),
            (
                "awk '/^(ds|sched|rs) online/{c++} END{print \"CP_LIVE=\" c}' /proc/services",
                ("CP_LIVE=3",),
            ),
            (
                "httpd -p 8080 -d /persist -q -P /tmp/httpd.pid & while [ ! -f /tmp/httpd.pid ]; do :; done && httpget http://127.0.0.1:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            ('echo "PROBE_HTTP 8080" | nc -w 20 10.0.2.2 8082', ("EXT_HTTP_OK",)),
            (
                'rlogind -p 2323 -q -P /tmp/rlogind.pid & while [ ! -f /tmp/rlogind.pid ]; do :; done && printf "alice\\nsecret2\\nid -un; tty; pwd; exit\\n" | nc -w 20 127.0.0.1 2323 | awk \'/alice/{a=1} /\\/dev\\/pts\\/0/{t=1} /\\/home\\/alice/{h=1} END{print "RL_LOOP=" a t h}\'',
                ("RL_LOOP=111",),
            ),
            ('echo "PROBE_RLOGIN 2323 alice secret2" | nc -w 20 10.0.2.2 8082', ("EXT_RLOGIN_OK",)),
            ("kill $(cat /tmp/httpd.pid) $(cat /tmp/rlogind.pid) && wait && echo DAEMONS_STOPPED", ("DAEMONS_STOPPED",)),
            (
                "/sbin/service up -r 2 crasher /usr/libexec/osfull/crasher >/dev/null && while [ ! -f /tmp/c.ok ]; do :; done && cat /tmp/c.ok",
                ("HEALED",),
            ),
            (
                "/sbin/service list | grep -q 'service crasher state=running .*instance=2 restarts=1/2' && /sbin/service down crasher && rm /tmp/c.once /tmp/c.ok",
                ("service crasher down",),
            ),
            (
                "/sbin/service up -r 2 web /bin/httpd -p 8080 -d /persist -q -P /tmp/web.pid >/dev/null && while [ ! -f /tmp/web.pid ]; do :; done && httpget http://127.0.0.1:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                'read P1 < /tmp/web.pid; rm /tmp/web.pid; kill -9 $P1; while [ ! -f /tmp/web.pid ]; do :; done; read P2 < /tmp/web.pid; [ "$P1" != "$P2" ] && httpget http://127.0.0.1:8080/out.txt',
                ("ALPHA PERSISTED",),
            ),
            (
                "su alice -c '/sbin/service down web 2>/dev/null || echo SVC_PERM_OK'",
                ("SVC_PERM_OK",),
            ),
            (
                "rm /tmp/web.pid && /sbin/service restart web | grep -q 'state=running .*instance=3 restarts=2/2' && while [ ! -f /tmp/web.pid ]; do :; done && httpget http://127.0.0.1:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                "/sbin/service restart web | grep -q 'pid=0 state=failed .*restarts=3/2' && grep -q 'service web state=failed .*restarts=3/2' /proc/services && /sbin/service down web && rm /tmp/web.pid",
                ("service web down",),
            ),
            (
                "gzip -k -9 /persist/out.txt && gzip -t /persist/out.txt.gz && zcat /persist/out.txt.gz",
                ("ALPHA PERSISTED",),
            ),
            (
                "pax -w /persist/out.txt /persist/hello.c 2>/dev/null | gzip -c | gunzip -c | pax | grep -q hello.c && echo PAX_GZ_OK",
                ("PAX_GZ_OK",),
            ),
            (
                "tar -czf /persist/bundle.tar.gz -C /persist out.txt hello.c && tar -tzf /persist/bundle.tar.gz | grep -q hello.c && echo TAR1_OK",
                ("TAR1_OK",),
            ),
            (
                "mkdir /tmp/untar && tar -xzf /persist/bundle.tar.gz -C /tmp/untar && cmp /persist/out.txt /tmp/untar/out.txt && rm -rf /tmp/untar && echo TAR_X_OK",
                ("TAR_X_OK",),
            ),
            (
                "sha256sum /persist/out.txt /persist/bundle.tar.gz > /persist/sums.txt && sha256sum -c -q /persist/sums.txt && echo SHA_OK",
                ("SHA_OK",),
            ),
            (
                'printf "micros-riscv64" | base64',
                ("bWljcm9zLXJpc2N2NjQ=",),
            ),
            (
                'printf "bWljcm9zLXJpc2N2NjQ=\\n" | base64 -d && echo ""',
                ("micros-riscv64",),
            ),
            (
                "free -k | awk '/^Mem:/ && $2>16000 && $4>0 {print \"FREE_OK\"}'",
                ("FREE_OK",),
            ),
            (
                "free -h -v | grep -q 'VFS:' && echo FREE_VFS_OK",
                ("FREE_VFS_OK",),
            ),
            (
                "su alice -c 'reboot 2>/dev/null || echo REBOOT_PERM_OK'",
                ("REBOOT_PERM_OK",),
            ),
            (
                'ifconfig eth0 | awk \'/inet 10\\.0\\.2\\.16/ {a=1} /RX packets/ {b=1} END{print "IF1=" a b}\'',
                ("IF1=11",),
            ),
            (
                'ls /proc/net | awk \'/^(arp|dev|route|tcp|udp)$/{c++} END{print "PNET=" c}\'',
                ("PNET=5",),
            ),
            (
                'top -b -n 1 | awk \'/load average:/ {l=1} /KiB Mem:/ && $3>16000 {m=1} /3 control-plane online/ {s=1} END{print "TOP1=" l m s}\'',
                ("TOP1=111",),
            ),
            (
                'ssh-keygen -t ed25519 -f /etc/ssh/ssh_host_ed25519_key -N "" -q && ssh-keygen -l -f /etc/ssh/ssh_host_ed25519_key | grep -q \'256 SHA256:\' && echo SSHK1_OK',
                ("SSHK1_OK",),
            ),
            (
                'su - alice -c \'ssh-keygen -t ed25519 -f $HOME/.ssh/id_ed25519 -N "" -q && cp $HOME/.ssh/id_ed25519.pub $HOME/.ssh/authorized_keys\' && echo SSHK2_OK',
                ("SSHK2_OK",),
            ),
            (
                'sshd -p 2222 -q -P /tmp/sshd.pid & while [ ! -f /tmp/sshd.pid ]; do :; done && ssh -p 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=accept-new -o BatchMode=yes alice@127.0.0.1 "id -un; uname -s"',
                ("alice", "micros"),
            ),
            (
                'ssh -p 2222 -i /home/alice/.ssh/id_ed25519 -t -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1 "tty" | grep -q \'/dev/pts/\' && echo SSH_PTY_OK',
                ("SSH_PTY_OK",),
            ),
            (
                "scp -P 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes /persist/out.txt alice@127.0.0.1:/home/alice/cp.txt && echo SCP_UP_OK",
                ("SCP_UP_OK",),
            ),
            (
                "scp -P 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1:/home/alice/cp.txt /tmp/cp.dl && echo SCP_DN_OK",
                ("SCP_DN_OK",),
            ),
            (
                "cmp /persist/out.txt /tmp/cp.dl && rm /tmp/cp.dl && echo SCP_CMP_OK",
                ("SCP_CMP_OK",),
            ),
            (
                'printf "pwd\\nstat cp.txt\\nexit\\n" | sftp -P 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1 | grep -q \'Remote working directory:\' && echo SFTP1_OK',
                ("SFTP1_OK",),
            ),
            (
                "kill $(cat /tmp/sshd.pid) && wait && echo SSHD_STOP_OK",
                ("SSHD_STOP_OK",),
            ),
            (
                'certgen --ca --cn "Micros Root CA" --out-cert /etc/ssl/ca.pem --out-key /etc/ssl/ca.key -q && echo TLS_CA_OK',
                ("TLS_CA_OK",),
            ),
            (
                "certgen --cn localhost --san DNS:localhost --san IP:127.0.0.1 --ca-cert /etc/ssl/ca.pem --ca-key /etc/ssl/ca.key --out-cert /etc/ssl/server.pem --out-key /etc/ssl/server.key -q && echo TLS_SRV_OK",
                ("TLS_SRV_OK",),
            ),
            (
                "certgen --verify /etc/ssl/server.pem --ca-cert /etc/ssl/ca.pem --host 127.0.0.1 && echo TLS_VFY_OK",
                ("verify: OK", "TLS_VFY_OK"),
            ),
            (
                "httpd --tls -p 8443 -d /persist --cert /etc/ssl/server.pem --key /etc/ssl/server.key -q -P /tmp/httpsd.pid & while [ ! -f /tmp/httpsd.pid ]; do :; done && httpget https://127.0.0.1:8443/out.txt --cacert /etc/ssl/ca.pem",
                ("ALPHA PERSISTED",),
            ),
            (
                "kill $(cat /tmp/httpsd.pid) && wait && echo HTTPSD_STOP_OK",
                ("HTTPSD_STOP_OK",),
            ),
            (
                "/sbin/service up -r 2 syslogd /bin/syslogd -q -P /var/run/syslogd.pid >/dev/null && while [ ! -f /var/run/syslogd.pid ]; do :; done && echo SLD_UP_OK",
                ("SLD_UP_OK",),
            ),
            (
                "logger -t authchk -p auth.warn AUTH_AUDIT_1 && while [ ! -s /var/log/auth.log ]; do :; done && grep -q AUTH_AUDIT_1 /var/log/auth.log && echo SLD_LOG_OK",
                ("SLD_LOG_OK",),
            ),
            (
                'printf "30 14 15 6 * id -un > /home/alice/cron.out\\n" | crontab -u alice - && crontab -u alice -l | grep -q cron.out && echo CT_OK',
                ("CT_OK",),
            ),
            (
                "crond -1 -q -T 1781533800 && cat /home/alice/cron.out && while [ ! -s /var/log/cron.log ]; do :; done && grep -q alice /var/log/cron.log && echo CRON_RUN_OK",
                ("alice", "CRON_RUN_OK"),
            ),
            (
                "/sbin/service down syslogd && rm -f /var/run/syslogd.pid /var/run/log && echo SLD_DOWN_OK",
                ("service syslogd down", "SLD_DOWN_OK"),
            ),
            (
                "logger -t fbchk -p user.notice SYSLOG_FB1 && grep -q SYSLOG_FB1 /tmp/syslog && rm -f /tmp/syslog && echo SLD_FB_OK",
                ("SLD_FB_OK",),
            ),
            (
                "su alice -c 'ln /etc/shadow /tmp/hl1 2>/dev/null || echo HL_DENY_OK'",
                ("HL_DENY_OK",),
            ),
            (
                "su alice -c 'ln -s /etc/passwd /tmp/asym && echo x > /tmp/asquat' && sh -c 'cat /tmp/asym 2>/dev/null || echo SYM_DENY_OK'",
                ("SYM_DENY_OK",),
            ),
            (
                "sh -c 'echo y >> /tmp/asquat' 2>/dev/null || echo REG_DENY_OK; cat /tmp/asquat && rm /tmp/asym /tmp/asquat",
                ("REG_DENY_OK", "x"),
            ),
            (
                "mkdir -p /persist/jail/bin /persist/jail/lib && for f in pwd cat id sh; do ln /bin/$f /persist/jail/bin/$f; done && for l in ld.so libedit.so.0; do ln /lib/$l /persist/jail/lib/$l; done && echo JAIL_OK > /persist/jail/hi && echo JAIL_SET",
                ("JAIL_SET",),
            ),
            (
                "ln -s /etc/passwd /persist/jail/esc && chroot /persist/jail /bin/pwd && chroot /persist/jail /bin/cat /hi && chroot --userspec=alice:dev /persist/jail /bin/id -u",
                ("/", "JAIL_OK", "1000"),
            ),
            (
                "chroot /persist/jail /bin/cat /esc 2>/dev/null || echo CHR_ESC_OK",
                ("CHR_ESC_OK",),
            ),
            (
                "chroot /persist/jail /bin/cat /proc/version 2>/dev/null || su alice -c 'chroot /persist/jail /bin/pwd 2>/dev/null || echo CHR_ISO_OK'",
                ("CHR_ISO_OK",),
            ),
            (
                "mkfs.mfs -b 64 /persist/v.mfs && fsck.mfs -n /persist/v.mfs",
                (
                    "mkfs.mfs: formatted /persist/v.mfs: 64 blocks (256 KiB), 1024 inodes, 16 data blocks",
                    "fsck.mfs: /persist/v.mfs: clean (errors=0 fixed=0 inodes=1/1024 blocks=49/64)",
                ),
            ),
            (
                "mkfs.mfs -q -b 64 /persist/v.mfs 2>/dev/null || echo MKFS_GUARD_OK",
                ("MKFS_GUARD_OK",),
            ),
            (
                "printf '\\002' | dd of=/persist/v.mfs bs=1 seek=36 count=1 conv=notrunc 2>/dev/null && fsck.mfs -n /persist/v.mfs; echo FSCK1_RC=$?",
                (
                    "fsck.mfs: /persist/v.mfs: ERRORS (errors=2 fixed=0 inodes=1/1024 blocks=49/64)",
                    "FSCK1_RC=4",
                ),
            ),
            (
                "cat /var/run/rc.booted && echo 'rc_profile=\"stage_m3\"' >> /etc/rc.conf",
                ("hostname=micros", "rc_profile=default"),
            ),
            (
                "{ echo '#!/bin/sh'; echo 'echo SHBANG:$1'; } > /tmp/sb.sh && chmod 0755 /tmp/sb.sh && /tmp/sb.sh OK1",
                ("SHBANG:OK1",),
            ),
            (
                "{ echo '#!/bin/awk -f'; echo 'BEGIN { print \"AWKBANG:\" ARGV[1] }'; } > /tmp/ab.awk && chmod 0755 /tmp/ab.awk && /tmp/ab.awk OK2",
                ("AWKBANG:OK2",),
            ),
            (
                "echo 'echo NOSHB:$1' > /tmp/ns.sh && chmod 0755 /tmp/ns.sh && /tmp/ns.sh OK3 && env /tmp/ns.sh OK4 && rm /tmp/sb.sh /tmp/ab.awk /tmp/ns.sh",
                ("NOSHB:OK3", "NOSHB:OK4"),
            ),
            (
                "/etc/rc.d/syslogd start && /etc/rc.d/syslogd restart && /etc/rc.d/syslogd status && /etc/rc.shutdown && shutdown -k now maint && echo RC1_SD_OK",
                (
                    "syslogd is running",
                    "shutdown: system going down for poweroff [dry-run] now (maint)",
                    "RC1_SD_OK",
                ),
            ),
            (
                "grep -q 'maint' /tmp/syslog && rm -f /tmp/syslog && su alice -c 'shutdown -h now 2>/dev/null || echo SD1_PERM_OK'",
                ("SD1_PERM_OK",),
            ),
            (
                "dig +short peer.micros.test TXT && dig +short peer.micros.test MX && dig +short -x 10.0.2.2",
                ('"v=micros-os;arch=riscv64"', "10 mail.micros.test", "peer.micros.test"),
            ),
            (
                "ntpdate -q 10.0.2.2 | grep -q 'stratum 1' && ntpdate 10.0.2.2 >/dev/null && date +%Y",
                ("2026",),
            ),
            (
                "arp -n | grep -q '52:54:00:aa:bb:01' && route -n | grep -q '10\\.0\\.2\\.2' && echo N1_AR_OK",
                ("N1_AR_OK",),
            ),
            (
                "su alice -c 'ntpdate 10.0.2.2 2>/dev/null || echo NTP_PERM_OK'",
                ("NTP_PERM_OK",),
            ),
            (
                "type ulimit && ulimit -n && ulimit -f",
                ("ulimit is a shell builtin", "32", "unlimited"),
            ),
            (
                "grep -q 'Max open files' /proc/self/limits && ( ulimit -Sn 5 && ulimit -Sn && grep -q 'Max open files .* 5 ' /proc/self/limits ) && echo N2_SH_OK",
                ("5", "N2_SH_OK"),
            ),
            (
                "sh -c 'ulimit -Sf 1 && dd if=/dev/zero of=/tmp/ulim.bin bs=512 count=2 2>/dev/null || echo N2_FSIZE_OK' 2>/dev/null && wc -c < /tmp/ulim.bin | tr -d ' ' && rm /tmp/ulim.bin",
                ("N2_FSIZE_OK", "512"),
            ),
            (
                "readelf -h -l -s /bin/dbgutils | awk '/Machine:.*RISC-V/{m=1} /EXEC/{e=1} /LOAD/{l=1} /_start/{s=1} END{print \"RE1=\" m e l s}'",
                ("RE1=1111",),
            ),
            (
                "objdump -d /usr/libexec/osfull/libplug.so | awk '/<pfn>:/{f=1} /(addi|add|mul|ret|jalr|c\\.)/{i=1} END{print \"OD1=\" f i}'",
                ("OD1=11",),
            ),
            (
                "strace -e write -o /tmp/st1.log /bin/echo STRACE_N3_OK && grep -q 'VFS:WRITE.*STRACE_N3_OK' /tmp/st1.log && rm /tmp/st1.log && echo ST1_OK",
                ("STRACE_N3_OK", "ST1_OK"),
            ),
            (
                "strace -c /bin/ps 2>&1 | grep -q 'total' && echo STC1_OK",
                ("STC1_OK",),
            ),
            (
                "mdb -b -ex 'b _start' -ex run -ex regs -ex si -ex disas -ex c /bin/ps | awk '/Breakpoint 1 hit/{b=1} /sepc.*<_start>/{r=1} /Stopped \\(signal 5\\)/{s=1} /exited with status 0/{e=1} END{print \"MDB1=\" b r s e}'",
                ("MDB1=1111",),
            ),
            (
                "sh -c 'cd /tmp && ulimit -c 64 && sh -c \"kill -SEGV \\$\\$\"; true' 2>/dev/null; readelf -n /tmp/core | grep -q 'PRSTATUS:.*signal=11' && echo CR1_OK",
                ("CR1_OK",),
            ),
            (
                "mdb -b -ex regs -ex bt -ex disas /bin/sh /tmp/core | awk '/Core dump loaded:/{c=1} /sepc/{r=1} /#0 /{b=1} END{print \"CORE1=\" c r b}' && rm /tmp/core",
                ("CORE1=111",),
            ),
            (
                "mount | grep -q 'tmpfs on /run type tmpfs' && df -k /run | awk '/tmpfs/ && $2==64{ok=1}END{exit !ok}' && echo MNT1_AUTO_OK",
                ("MNT1_AUTO_OK",),
            ),
            (
                "mount -t tmpfs -o size=8k,noexec,nosuid tmpfs /mnt && ( cd /mnt && pwd ) && dd if=/dev/zero of=/mnt/a bs=4096 count=2 2>/dev/null && echo MNT1_TMP_OK",
                ("/mnt", "MNT1_TMP_OK"),
            ),
            (
                "dd if=/dev/zero of=/mnt/b bs=4096 count=1 2>/dev/null || echo MNT1_Q_OK",
                ("MNT1_Q_OK",),
            ),
            (
                "rm /mnt/a && printf '#!/bin/sh\\necho OK_EX\\n' > /mnt/t && chmod 0755 /mnt/t && ( /mnt/t 2>/dev/null || echo MNT1_NX_OK ) && mount -o remount,exec /mnt && /mnt/t",
                ("MNT1_NX_OK", "OK_EX"),
            ),
            (
                "ln /mnt/t /tmp/xdev 2>/dev/null || ( mount -o remount,ro /mnt && ( touch /mnt/ro 2>/dev/null || echo MNT1_RO_OK ) )",
                ("MNT1_RO_OK",),
            ),
            (
                "( cd /mnt && ( umount /mnt 2>/dev/null || echo MNT1_BSY_OK ) ) && umount /mnt && echo MNT1_UM_OK",
                ("MNT1_BSY_OK", "MNT1_UM_OK"),
            ),
            (
                "mount --bind -r /etc /mnt && test -r /mnt/fstab && ( touch /mnt/nope 2>/dev/null || echo MNT1_BND_OK ) && umount /mnt",
                ("MNT1_BND_OK",),
            ),
            (
                "su alice -c 'mount -t tmpfs tmpfs /mnt 2>/dev/null || echo MNT1_PRM_OK'",
                ("MNT1_PRM_OK",),
            ),
            (
                "echo VOLATILE > /run/boot1.flag && cat /run/boot1.flag && umount /run && echo MNT1_RUN_UM_OK",
                ("VOLATILE", "MNT1_RUN_UM_OK"),
            ),
            (
                "ls /proc/net | awk '/^(arp|conntrack|ctl|dev|fw|route|tcp|udp)$/{c++} END{print \"PNET5=\" c}'",
                ("PNET5=8",),
            ),
            (
                "route add -net 192.168.50.0/24 gw 10.0.2.2 metric 25 && route add -host 192.168.50.42 gw 10.0.2.2 && echo RT1_ADD_OK",
                ("RT1_ADD_OK",),
            ),
            (
                "route -n | awk '/192\\.168\\.50\\.0.*UG/{n=1} /192\\.168\\.50\\.42.*UGH/{h=1} END{print \"RT1=\" n h}' && route del -host 192.168.50.42 && route del -net 192.168.50.0/24",
                ("RT1=11",),
            ),
            (
                "arp -s 10.0.2.99 52:54:00:aa:bb:cc && arp -n | grep -q '10\\.0\\.2\\.99 .*52:54:00:aa:bb:cc .*CM' && arp -d 10.0.2.99 && echo ARP1_OK",
                ("ARP1_OK",),
            ),
            (
                "ifconfig eth0 mtu 1400 && ifconfig eth0 | grep -q 'mtu 1400' && ifconfig eth0 down && ( ping -q -c 1 10.0.2.2 >/dev/null 2>&1 || echo IF1_DN_OK )",
                ("IF1_DN_OK",),
            ),
            (
                "ifconfig eth0 mtu 1500 up && ping -q -c 1 10.0.2.2 >/dev/null && echo IF1_UP_OK",
                ("IF1_UP_OK",),
            ),
            (
                "httpd -p 8080 -d /persist -q -P /tmp/fw_httpd.pid & while [ ! -f /tmp/fw_httpd.pid ]; do :; done && fwctl enable && fwctl policy in reject",
                (),
            ),
            (
                'httpget http://peer.micros.test/hello && echo "PROBE_HTTP 8080" | nc -w 10 10.0.2.2 8082',
                ("hello from micros", "EXT_RST"),
            ),
            (
                'fwctl add in allow ipv4 tcp iface eth0 src 10.0.2.0/24 dport 8080 syn && echo "PROBE_HTTP 8080" | nc -w 10 10.0.2.2 8082',
                ("EXT_HTTP_OK",),
            ),
            (
                "fwctl status | awk '/enabled \\(in=reject, out=allow, skip-lo=on\\)/{s=1} /reject=[1-9]/{r=1} /8080:8080.*syn *[1-9]/{h=1} END{print \"FW1_ST=\" s r h}'",
                ("FW1_ST=111",),
            ),
            (
                "fwctl conntrack | grep -q ESTABLISHED && echo FW1_CT_OK",
                ("FW1_CT_OK",),
            ),
            (
                "fwctl flush && fwctl policy in allow && fwctl disable && kill $(cat /tmp/fw_httpd.pid) && wait && rm -f /tmp/fw_httpd.pid && echo FW1_CLN_OK",
                ("FW1_CLN_OK",),
            ),
            (
                "su alice -c 'fwctl enable 2>/dev/null || ifconfig eth0 down 2>/dev/null || route add -host 1.2.3.4 gw 10.0.2.2 2>/dev/null || arp -s 10.0.2.50 52:54:00:11:22:33 2>/dev/null || echo FW1_PRM_OK'",
                ("FW1_PRM_OK",),
            ),
            # Stage N6 (ADR-0243): kernel perf profiler, /proc/{stat,vmstat,perf/*}, perf & vmstat
            (
                "awk '/^cpu0 /{c0=1} /^cpu3 /{c3=1} /^intr [1-9]/{i=1} /^ctxt [1-9]/{c=1} /^syscalls [1-9]/{s=1} /^page_faults [1-9]/{f=1} /^tlb_shootdowns [1-9]/{t=1} END{print \"PSTAT1=\" c0 c3 i c s f t}' /proc/stat",
                ("PSTAT1=1111111",),
            ),
            (
                "awk '/^nr_total_pages [1-9]/{t=1} /^nr_free_pages [1-9]/{f=1} /^pgfault [1-9]/{p=1} /^pgalloc_zero [1-9]/{z=1} /^pgcow_split [1-9]/{c=1} /^vm_mmap [1-9]/{m=1} END{print \"VSTAT1=\" t f p z c m}' /proc/vmstat",
                ("VSTAT1=111111",),
            ),
            (
                "grep -q '^MemTotal:' /proc/meminfo && grep -q '^syscall 3 call [1-9]' /proc/perf/stat && echo PINF1_OK",
                ("PINF1_OK",),
            ),
            (
                "vmstat -s | grep -q 'COW frame splits' && vmstat -c | grep -q '^cpu3 ' && perf list | grep -q 'sample/pc-ra' && echo VMST1_OK",
                ("VMST1_OK",),
            ),
            (
                "perf stat -- /bin/echo PERF1_STAT | awk '/^PERF1_STAT$/{e=1} /syscalls/{s=1} /Top syscalls:/{t=1} END{print \"PST1=\" e s t}'",
                ("PST1=111",),
            ),
            (
                "perf record -c 1 -e /bin/sh -o /tmp/p1.data -- /bin/sh -c 'i=0; while [ $i -lt 200 ]; do i=$((i+1)); done' >/dev/null && echo PREC1_OK",
                ("PREC1_OK",),
            ),
            (
                "perf report -i /tmp/p1.data -g -n 10 | awk '/# Samples: [1-9]/{s=1} /Overhead.*Samples.*Mode.*PID.*Symbol/{h=1} END{print \"PRPT1=\" s h}' && rm /tmp/p1.data",
                ("PRPT1=11",),
            ),
            (
                "su alice -c 'vmstat -s >/dev/null && perf stat -- /bin/true >/dev/null && { cat /proc/perf/samples 2>/dev/null || echo PERF1_NS_OK; } && { echo start 2>/dev/null >/proc/perf/ctl || echo PERF1_NC_OK; }'",
                ("PERF1_NS_OK", "PERF1_NC_OK"),
            ),
            # Stage N7 (ADR-0244): ChaCha20 ASLR, /proc/<pid>/maps, PIE ET_DYN + PT_INTERP, /lib/ld.so, DT_NEEDED, Full RELRO, and ldd
            ("cat /proc/sys/kernel/randomize_va_space", ("2",)),
            (
                "awk '/\\[image\\]/{i=1} /\\[guard\\]/{g=1} /\\[anon\\]/{a=1} /\\[stack\\]/{s=1} END{print \"MAPS1=\" i g a s}' /proc/self/maps",
                ("MAPS1=1111",),
            ),
            (
                'A1=$(awk \'/\\[guard\\]/{print $1}\' /proc/self/maps); A2=$(awk \'/\\[guard\\]/{print $1}\' /proc/self/maps); [ -n "$A1" ] && [ "$A1" != "$A2" ] && echo ASLR1_DIFF_OK',
                ("ASLR1_DIFF_OK",),
            ),
            (
                'echo 0 > /proc/sys/kernel/randomize_va_space && D1=$(awk \'/\\[guard\\]/{print $1}\' /proc/self/maps) && D2=$(awk \'/\\[guard\\]/{print $1}\' /proc/self/maps) && [ "$D1" = "$D2" ] && echo 2 > /proc/sys/kernel/randomize_va_space && echo ASLR1_DET_OK',
                ("ASLR1_DET_OK",),
            ),
            (
                "/usr/libexec/osfull/dynapp",
                ("DYN_OK=29 1",),
            ),
            (
                "ldd -v /usr/libexec/osfull/dynapp | awk '/type=PIE relro=yes bind_now=yes/{h=1}/libmid\\.so => .*osfull\\/libmid\\.so/{m=1}/libbase\\.so => .*osfull\\/libbase\\.so/{b=1}/\\/lib\\/ld\\.so => \\/lib\\/ld\\.so/{l=1}END{print \"LDD1=\"h m b l}'",
                ("LDD1=1111",),
            ),
            (
                "readelf -h -l -d /usr/libexec/osfull/dynapp | awk '/DYN/{d=1} /\\/lib\\/ld\\.so/{i=1} /GNU_RELRO/{r=1} /NEEDED.*\\[libmid\\.so\\]/{n=1} /RUNPATH.*\\[\\/usr\\/libexec\\/osfull\\]/{p=1} END{print \"RE_PIE1=\" d i r n p}'",
                ("RE_PIE1=11111",),
            ),
            (
                "/lib/ld.so --list /usr/libexec/osfull/dynapp | awk '/libbase\\.so =>/{b=1} /libmid\\.so =>/{m=1} /\\[pie\\].*dynapp/{p=1} END{print \"LDSO1=\" b m p}'",
                ("LDSO1=111",),
            ),
            (
                "ldd /bin/ps | grep -q 'not a dynamic executable' && echo NOPIE1_OK",
                ("NOPIE1_OK",),
            ),
            (
                "su alice -c 'cat /proc/self/maps >/dev/null && { cat /proc/1/maps 2>/dev/null || echo MAPS1_ISO_OK; } && { echo 0 2>/dev/null >/proc/sys/kernel/randomize_va_space || echo ASLR1_PRM_OK; }'",
                ("MAPS1_ISO_OK", "ASLR1_PRM_OK"),
            ),
            # Stage N8 (ADR-0245): pledge/unveil/NO_NEW_PRIVS sandboxing (/bin/sandbox, <sys/sandbox.h>) and sudo/visudo (/etc/sudoers)
            (
                'visudo -c && { printf "bad syntax\\n" > /tmp/bs && chmod 0440 /tmp/bs && visudo -c -f /tmp/bs 2>/dev/null || echo VSBAD_OK; } && rm -f /tmp/bs',
                ("/etc/sudoers: parsed OK", "VSBAD_OK"),
            ),
            (
                "su alice -c 'visudo -c 2>/dev/null || echo VSP1_OK' && { cp /etc/sudoers /tmp/ws && chmod 0644 /tmp/ws && visudo -c -f /tmp/ws 2>/dev/null || echo VSW_OK; } && rm -f /tmp/ws",
                ("VSP1_OK", "VSW_OK"),
            ),
            (
                'chmod 0640 /etc/sudoers && printf "%%dev ALL=(ALL:ALL) ALL\\nalice ALL=(root) NOPASSWD: /bin/id\\n" >> /etc/sudoers && chmod 0440 /etc/sudoers && visudo -c',
                ("/etc/sudoers: parsed OK",),
            ),
            (
                "syslogd -q -n 4 -P /var/run/syslogd.pid & while [ ! -f /var/run/syslogd.pid ]; do :; done && su alice -c 'sudo -n /bin/id -u' && echo SUDO_NPW_OK",
                ("0", "SUDO_NPW_OK"),
            ),
            (
                'su alice -c \'sudo -n /bin/cat /etc/shadow 2>/dev/null || echo SUDO_NPW_DENY\' && su alice -c \'printf "secret2\\n" | LD_LIBRARY_PATH=/tmp sudo /bin/sh -c "echo \\$SUDO_USER:\\${LD_LIBRARY_PATH:-CLEAN}:\\$(id -u)"\'',
                ("SUDO_NPW_DENY", "alice:CLEAN:0"),
            ),
            (
                'su alice -c \'printf "w1\\nw2\\nw3\\n" | sudo /bin/echo NO 2>/dev/null || echo SUDO_BPW_OK\' && wait && su alice -c \'printf "secret2\\n" | sudo -l | grep -q NOPASSWD && echo SUDO_LST_OK\'',
                ("SUDO_BPW_OK", "SUDO_LST_OK"),
            ),
            (
                "grep -q 'COMMAND=/bin/id' /var/log/auth.log && rm -f /var/run/syslogd.pid /var/run/log && echo SUDO_AUD1_OK",
                ("SUDO_AUD1_OK",),
            ),
            (
                "su alice -c 'sandbox -N -- /bin/sudo -n /bin/id 2>/dev/null || echo NNP_SUDO_OK'",
                ("NNP_SUDO_OK",),
            ),
            (
                'sandbox -p "stdio" -- /bin/echo SB_STDIO_OK && sh -c \'sandbox -p "stdio" -- /bin/cat /etc/passwd 2>/dev/null; echo "SB_KILL=$?"\' 2>/dev/null',
                ("SB_STDIO_OK", "SB_KILL=159"),
            ),
            (
                'sandbox -e -p "stdio" -- /bin/cat /etc/passwd 2>/dev/null; echo "SB_ERR=$?"',
                ("SB_ERR=1",),
            ),
            (
                "ln -s /etc/passwd /tmp/sbesc && sandbox -u /tmp:rwc -u /persist/out.txt:r -- /bin/cat /persist/out.txt && { sandbox -u /tmp:rwc -- /bin/cat /etc/passwd 2>/dev/null || echo UV1_DENY_OK; }",
                ("ALPHA PERSISTED", "UV1_DENY_OK"),
            ),
            (
                "{ sandbox -u /tmp:rwc -- /bin/cat /tmp/../etc/passwd 2>/dev/null || echo UV1_DOT_OK; } && { sandbox -u /tmp:rwc -- /bin/cat /tmp/sbesc 2>/dev/null || echo UV1_SYM_OK; } && rm -f /tmp/sbesc",
                ("UV1_DOT_OK", "UV1_SYM_OK"),
            ),
            (
                'sandbox -N -p "stdio rpath" -u /proc:r -- /bin/cat /proc/self/status | awk \'/^NoNewPrivs:\\t1$/{n=1} /^Sandbox:.*pledge=.*unveil=/{s=1} END{print "SB_PROC1=" n s}\'',
                ("SB_PROC1=11",),
            ),
            (
                '/usr/libexec/osfull/sbdemo && sh -c \'/usr/libexec/osfull/sbdemo kill 2>/dev/null; echo "SBD1_KILL=$?"\' 2>/dev/null',
                ("SBDEMO_OK=1", "SBD1_KILL=159"),
            ),
            # Stage N9 (ADR-0246) Boot 1: WireGuard L3 VPN tunnel (wg0), Noise_IKpsk2, /proc/net/wg, /bin/wg
            (
                'ls /proc/net | awk \'/^(arp|conntrack|ctl|dev|fw|route|tcp|udp|wg)$/{c++} END{print "PNET9=" c}\'',
                ("PNET9=9",),
            ),
            (
                "echo 'dwdtCnMYpX08FsFyUbJmRd9ML4frwJkqsXf7pR25LCo=' | wg pubkey",
                ("hSDwCYkwp1R0i33ctD73Wg2/Og0mOBr066SpjqqbTmo=",),
            ),
            (
                "K=$(wg genkey) && P=$(printf '%s\\n' \"$K\" | wg pubkey) && [ ${#K} -eq 44 ] && [ ${#P} -eq 44 ] && printf '[Interface]\\nPrivateKey = %s\\nListenPort = 51820\\n' \"$K\" > /etc/wireguard/wg0.conf && echo WG_K1_OK",
                ("WG_K1_OK",),
            ),
            (
                "printf 'Address = 10.200.0.2/24, fd10:200::2/64\\nMTU = 1420\\n[Peer]\\nPublicKey = 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08=\\n' >> /etc/wireguard/wg0.conf && echo WG_C1_OK",
                ("WG_C1_OK",),
            ),
            (
                "printf 'PresharedKey = WlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlpaWlo=\\nEndpoint = 10.0.2.2:51820\\nAllowedIPs = 10.200.0.0/24, fd10:200::/64\\n' >> /etc/wireguard/wg0.conf && chmod 0600 /etc/wireguard/wg0.conf && echo WG_C2_OK",
                ("WG_C2_OK",),
            ),
            (
                "wg setconf wg0 /etc/wireguard/wg0.conf && ifconfig wg0 | grep -q POINTOPOINT && route -n | grep -q '10\\.200\\.0\\.0.*wg0' && echo WG_UP1_OK",
                ("WG_UP1_OK",),
            ),
            (
                'ping -q -c 1 10.200.0.1 | grep -q "1 received" && echo "wg-v4" | nc -u -w 3 10.200.0.1 7777 && echo "wg-tcp" | nc -w 5 10.200.0.1 8080',
                ("udp4:wg-v4", "WG-TCP"),
            ),
            (
                'httpget http://10.200.0.1/hello && ping -q -6 -c 1 fd10:200::1 | grep -q "1 received" && echo WG_V6_OK',
                ("hello from micros", "WG_V6_OK"),
            ),
            (
                'echo "sec" | nc -u -w 3 10.200.0.1 7779 && awk \'/wg0 UP.*handshakes=[1-9].*replay_drops=[1-9].*ckr_drops=[1-9]/{o=1} /peer .*psk=yes session=up/{p=1} END{print "WG_SEC1=" o p}\' /proc/net/wg',
                ("wg-sec-ok", "WG_SEC1=11"),
            ),
            (
                'su alice -c \'wg show wg0 | grep -q "(hidden)" && { wg down wg0 2>/dev/null || echo WG_PRM1_OK; }\' && { grep -q WlpaWlpa /proc/net/wg || echo WG_NLEAK1_OK; }',
                ("WG_PRM1_OK", "WG_NLEAK1_OK"),
            ),
            (
                "fwctl enable && fwctl add out drop ipv4 icmp iface wg0 && { ping -q -c 1 -W 300 10.200.0.1 >/dev/null 2>&1 || echo WG_FW1_OK; } && fwctl flush && fwctl disable && wg down wg0 && echo WG_DN1_OK",
                ("WG_FW1_OK", "WG_DN1_OK"),
            ),
            # Stage N10 (ADR-0247) Boot 1: Elastic Virtual Memory (VM -> BLK Swap, Clock reclaim, true mlock, fork of swapped pages, OOM SIGKILL, /bin/{mkswap,swapon,swapoff})
            (
                "dd if=/dev/zero of=/persist/swapfile bs=4096 count=1 seek=512 2>/dev/null && chmod 600 /persist/swapfile && mkswap -L micros-swp /persist/swapfile && swapon -p 5 /persist/swapfile",
                ("Setting up swapspace version 1, size = 2048 KiB (512 pages)",),
            ),
            (
                'swapon -s | grep -q "/persist/swapfile.*2048.*5" && free | grep -q "Swap:.*2048" && grep -q "SwapTotal:.*2048 kB" /proc/meminfo && echo SWP1_ON_OK',
                ("SWP1_ON_OK",),
            ),
            (
                "{ rm /persist/swapfile 2>/dev/null || echo SWP1_PIN_OK; } && su alice -c 'swapon /persist/swapfile 2>/dev/null || echo SWP1_PERM_OK' && su alice -c 'swapoff /persist/swapfile 2>/dev/null || echo SWP1_OFFP_OK'",
                ("SWP1_PIN_OK", "SWP1_PERM_OK", "SWP1_OFFP_OK"),
            ),
            (
                "echo 2048 > /proc/sys/vm/reclaim_limit && /usr/libexec/osfull/swapdemo over && echo 0 > /proc/sys/vm/reclaim_limit",
                ("OVER_OK=2176",),
            ),
            (
                "echo 24 > /proc/sys/vm/reclaim_limit && /usr/libexec/osfull/swapdemo cmf && echo 0 > /proc/sys/vm/reclaim_limit",
                ("CMF_OK=32",),
            ),
            (
                'awk \'/^pswpin [1-9]/{i=1} /^pswpout [1-9]/{o=1} /^pgscan_clock [1-9]/{c=1} /^pgrefault_minor [1-9]/{m=1} END{print "SWP1_STAT=" i o c m}\' /proc/vmstat',
                ("SWP1_STAT=1111",),
            ),
            (
                'swapoff /persist/swapfile && free | grep -q "Swap:.*0.*0.*0" && sh -c \'/usr/libexec/osfull/swapdemo oom; echo "SWP1_OOM=$?"\' 2>/dev/null && grep -q "^oom_kill [1-9]" /proc/vmstat && echo SWP1_DONE',
                ("SWP1_OOM=137", "SWP1_DONE"),
            ),
            # Stage N11 (ADR-0248) Boot 1: OS Containers (UTS/PID/Mount namespaces + Cgroup v2 + /bin/{hostname,unshare,cgctl})
            (
                "hostname && unshare -u --hostname box1 sh -c 'hostname; uname -n; cat /proc/sys/kernel/hostname' && hostname && cat /proc/sys/kernel/hostname",
                ("micros", "box1", "box1", "box1", "micros", "micros"),
            ),
            (
                "su alice -c 'hostname bad 2>/dev/null || echo HN_PERM' && su alice -c 'unshare -u true 2>/dev/null || echo UNSH_PERM' && su alice -c 'cgctl create bad 2>/dev/null || echo CG_PERM'",
                ("HN_PERM", "UNSH_PERM", "CG_PERM"),
            ),
            (
                "unshare -pf sh -c 'echo CPID=$$; readlink /proc/self; grep -q \"pid:\\[1\\]\" /proc/self/ns && ps > /tmp/cps && grep -c RUN /tmp/cps && rm /tmp/cps'",
                ("CPID=1", "2", "2"),
            ),
            (
                "unshare -pf sh -c 'sleep 30 & echo PID1_SPAWN' && echo PID1_CAS_OK",
                ("PID1_SPAWN", "PID1_CAS_OK"),
            ),
            (
                "mkdir -p /tmp/cpriv && unshare -m sh -c 'mount -t tmpfs priv /tmp/cpriv && echo secret > /tmp/cpriv/f && grep -q /tmp/cpriv /proc/mounts && cat /tmp/cpriv/f'",
                ("secret",),
            ),
            (
                "! test -f /tmp/cpriv/f && ! grep -q /tmp/cpriv /proc/mounts && rmdir /tmp/cpriv && echo MNT_CLEAN_OK",
                ("MNT_CLEAN_OK",),
            ),
            (
                "cgctl create box && cgctl set box pids.max 2 && cgctl set box cpu.weight 250 && cgctl list | grep -q 'box.*0.*2.*250' && grep -q 'box' /proc/cgroups && echo CG1_OK",
                ("CG1_OK",),
            ),
            (
                'cgctl run box /usr/libexec/osfull/cgdemo pids && cgctl set box memory.max 64k && sh -c \'cgctl run box /usr/libexec/osfull/cgdemo oom; echo "CG_OOM=$?"\' 2>/dev/null && cgctl stat box | grep -q "box.*64.*1.*250" && echo CG1_OOM_OK',
                ("CG_PIDS_OK", "CG_OOM=137", "CG1_OOM_OK"),
            ),
            (
                "cgctl set box memory.max max && cgctl set box pids.max 1 && unshare -pf --cgroup box /bin/true && echo CG_P1_OK",
                ("CG_P1_OK",),
            ),
            (
                "cgctl set box pids.max max && unshare -mupf --hostname box1 --cgroup box sh -c 'hostname; cat /proc/self/cgroup; echo P=$$' && /usr/libexec/osfull/cgdemo setns && cgctl delete box && echo CONT1_DONE",
                ("box1", "0::/box", "P=1", "SETNS_OK", "CONT1_DONE"),
            ),
            # Stage N12 (ADR-0249) Boot 1: Fine-grained rank-ordered SMP locks, BKL-free fast paths, /proc/lockstat, CPU affinity, and /bin/taskset
            (
                "/usr/libexec/osfull/smpdemo pin && /usr/libexec/osfull/smpdemo mt && taskset -c 2 /usr/libexec/osfull/smpdemo cpu && taskset -c 1,3 /bin/sh -c '/usr/libexec/osfull/smpdemo mask'",
                ("PIN_OK", "MT_AFF_OK", "CPU=2", "MASK=0xa"),
            ),
            (
                "taskset -p 1 && taskset -pc 1 && su alice -c 'taskset -pc 0 1 >/dev/null 2>&1 || echo TS_PERM_OK'",
                ("pid 1's current affinity mask: f", "pid 1's current affinity list: 0-3", "TS_PERM_OK"),
            ),
            (
                'sh -c \'sleep 30 & P=$!; taskset -pc 2 $P >/dev/null && taskset -pc $P | grep -q "list: 2" && kill $P && wait && echo TS_PID_OK\' 2>/dev/null',
                ("TS_PID_OK",),
            ),
            (
                "awk '/^kernel\\t0\\t0\\t/{k=1}/^objects\\t1\\t[1-9]/{o=1}/^mm\\t2\\t[1-9]/{m=1}/^grant\\t3\\t[1-9]/{g=1}/^irq\\t3\\t[1-9]/{q=1}/^futex\\t4\\t[1-9]/{f=1}/^ipc\\t4\\t[1-9]/{i=1}END{print \"LS1A=\"k o m g q f i}' /proc/lockstat",
                ("LS1A=1111111",),
            ),
            (
                "awk '/^perf\\t6\\t[1-9]/{p=1}/^(rq0|rq3)\\t5\\t[1-9]/{r++}/^bkl_bypass_(syscalls|timers|futex_wakes|grants|ipc) [1-9]/{b++}/^affinity_migrations [1-9]/{a=1}/^order_violations 0$/{v=1}END{print \"LS1B=\"p r b a v}' /proc/lockstat",
                ("LS1B=12511",),
            ),
            # Stage N13 (ADR-0250) Boot 1: Loopback block devices (/dev/loop0), MCRYPT1 ChaCha20-Poly1305 AEAD encrypted volumes (/dev/mapper/vault), keyslots, secondary mount -t mfs, /proc/blk, <sys/blkdev.h>, /bin/losetup, and /bin/cryptsetup
            (
                "/usr/libexec/osfull/blkdemo",
                ("FREE_LOOP=0",),
            ),
            (
                "dd if=/dev/zero of=/persist/vault.img bs=4096 count=72 2>/dev/null && losetup -f --show /persist/vault.img && test -b /dev/loop0 && { rm /persist/vault.img 2>/dev/null || echo LP1_PIN_OK; }",
                ("/dev/loop0", "LP1_PIN_OK"),
            ),
            (
                "su alice -c 'losetup -d /dev/loop0 2>/dev/null || echo LP1_PRM_OK' && grep -q 'loop0.*attached.*294912' /proc/blk && echo LP1_OK",
                ("LP1_PRM_OK", "LP1_OK"),
            ),
            (
                "echo alpha-pass > /tmp/k1 && echo beta-pass > /tmp/k2 && echo bad-pass > /tmp/kbad && echo K1_OK",
                ("K1_OK",),
            ),
            (
                "cryptsetup luksFormat -i 32 -q -d /tmp/k1 /dev/loop0 && cryptsetup luksDump /dev/loop0 | grep -q 'chacha20-poly1305' && cryptsetup luksAddKey -i 32 -d /tmp/k1 --new-key-file /tmp/k2 /dev/loop0 && echo CR1_FMT_OK",
                ("Key slot 1 enabled.", "CR1_FMT_OK"),
            ),
            (
                "{ cryptsetup luksOpen -d /tmp/kbad /dev/loop0 vault 2>/dev/null || echo CR1_BPW_OK; } && cryptsetup luksOpen -d /tmp/k1 /dev/loop0 vault && test -b /dev/mapper/vault && echo CR1_OPN1",
                ("CR1_BPW_OK", "CR1_OPN1"),
            ),
            (
                "cryptsetup status vault | grep -q active && grep -q 'vault.*active.*chacha20-poly1305' /proc/blk && echo CR1_OPN_OK",
                ("CR1_OPN_OK",),
            ),
            (
                "mkfs.mfs -q /dev/mapper/vault && mount -t mfs /dev/mapper/vault /mnt && grep -q '/dev/mapper/vault /mnt mfs rw' /proc/mounts && echo CR1_MNT_OK",
                ("CR1_MNT_OK",),
            ),
            (
                "mkdir /mnt/secrets && echo MCRYPT1_PERSIST_42 > /mnt/secrets/flag.txt && cat /mnt/secrets/flag.txt && { cryptsetup luksClose vault 2>/dev/null || echo CR1_BSY_OK; }",
                ("MCRYPT1_PERSIST_42", "CR1_BSY_OK"),
            ),
            (
                "umount /mnt && fsck.mfs -n -q /dev/mapper/vault && cryptsetup luksClose vault && cryptsetup luksKillSlot -d /tmp/k2 /dev/loop0 0",
                ("Key slot 0 disabled.",),
            ),
            (
                "losetup -d /dev/loop0 && rm -f /tmp/k1 /tmp/k2 /tmp/kbad && test ! -e /dev/loop0 && test ! -e /dev/mapper/vault && echo N13_B1_OK",
                ("N13_B1_OK",),
            ),
            # Stage N14 (ADR-0251) Boot 1: Network namespaces (CLONE_NEWNET / unshare -n), veth pairs, dual-stack IPv4/IPv6 cross-ns traffic, L3 forwarding, stateful SNAT/masquerade & DNAT port forwarding, /proc/net/{netns,nat}, and /bin/ip
            (
                "{ echo '#!/bin/sh'; echo 'grep -q \"net:\\[1\\]\" /proc/self/ns || exit 11'; echo '! grep -q eth0 /proc/net/dev || exit 12'; } > /persist/ct_net.sh && echo CTN1",
                ("CTN1",),
            ),
            (
                "{ echo 'httpd -p 8080 -d /persist -q -P /tmp/h1.pid &'; echo 'while [ ! -f /tmp/h1.pid ]; do :; done'; echo 'while [ ! -f /tmp/c1.go ]; do :; done'; } >> /persist/ct_net.sh && echo CTN2",
                ("CTN2",),
            ),
            (
                "{ echo 'ip addr add 10.201.1.2/24 dev eth0 && ip addr add fd01:1::2/64 dev eth0'; echo 'ip link set eth0 up && ip route add default via 10.201.1.1'; } >> /persist/ct_net.sh && echo CTN3",
                ("CTN3",),
            ),
            (
                "{ echo 'echo RDY > /tmp/c1.rdy'; echo 'while [ ! -f /tmp/c1.snat ]; do :; done'; echo 'ping -q -c 1 10.0.2.2 >/dev/null || exit 13'; } >> /persist/ct_net.sh && echo CTN4",
                ("CTN4",),
            ),
            (
                "{ echo 'echo ct-snat | nc -w 5 10.0.2.2 8080 > /tmp/c1.out'; echo 'httpget http://10.0.2.2/hello >> /tmp/c1.out'; } >> /persist/ct_net.sh && echo CTN5",
                ("CTN5",),
            ),
            (
                "echo 'ip nat masq off 2>/dev/null || echo C1_PRM_OK >> /tmp/c1.out' >> /persist/ct_net.sh && echo CTN5B",
                ("CTN5B",),
            ),
            (
                "{ echo 'echo DONE > /tmp/c1.done'; echo 'while [ ! -f /tmp/c1.stop ]; do :; done'; echo 'read HP < /tmp/h1.pid; kill $HP && wait'; } >> /persist/ct_net.sh && chmod 755 /persist/ct_net.sh && echo CTN6",
                ("CTN6",),
            ),
            (
                "httpd -p 8080 -d /persist -q -P /tmp/h0.pid & while [ ! -f /tmp/h0.pid ]; do :; done && echo N14_H0_OK",
                ("N14_H0_OK",),
            ),
            (
                "unshare -n /persist/ct_net.sh & while [ ! -f /tmp/h1.pid ]; do :; done && echo N14_DUAL8080",
                ("N14_DUAL8080",),
            ),
            (
                "ip link add veth0 type veth peer name eth0 netns 1 && ip addr add 10.201.1.1/24 dev veth0 && ip addr add fd01:1::1/64 dev veth0 && ip link set veth0 up && echo GO > /tmp/c1.go",
                (),
            ),
            (
                "while [ ! -f /tmp/c1.rdy ]; do :; done && ip netns list | grep -q 'peer=eth0 peer_ns=1' && ip addr show | grep -q '10\\.201\\.1\\.1/24' && echo N14_VETH_OK",
                ("N14_VETH_OK",),
            ),
            (
                "ip netns exec 1 ip addr show | grep -q '10\\.201\\.1\\.2/24' && nsenter -n=1 fwctl status | grep -q 'in=allow' && nsenter -n=1 wg show wg0 | grep -q 'state: DOWN' && echo N14_NSE_OK",
                ("N14_NSE_OK",),
            ),
            (
                "getconf _POSIX_VERSION | grep -q 202405 && getconf _XOPEN_SHM | grep -q 1 && echo GC_CONS_OK",
                ("GC_CONS_OK",),
            ),
            (
                "ping -q -c 1 10.201.1.2 | grep -q '1 received' && ping -q -6 -c 1 fd01:1::2 | grep -q '1 received' && httpget http://10.201.1.2:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                'ip nat forward on && ip nat masq on && ip nat dnat add tcp 18080 10.201.1.2:8080 && echo "PROBE_HTTP 18080" | nc -w 10 10.0.2.2 8082',
                ("EXT_HTTP_OK",),
            ),
            (
                "echo SNAT > /tmp/c1.snat && while [ ! -f /tmp/c1.done ]; do :; done && cat /tmp/c1.out",
                ("CT-SNAT", "hello from micros", "C1_PRM_OK"),
            ),
            (
                'ip nat show | awk \'/ip_forward=1 masquerade=1.*snat_pkts=[1-9].*dnat_pkts=[1-9]/{o=1} /dnat 1 .*ext_port=18080/{d=1} END{print "N14_NAT=" o d}\'',
                ("N14_NAT=11",),
            ),
            (
                "su alice -c 'unshare -n true 2>/dev/null || echo N14_UPRM' && su alice -c 'ip nat masq off 2>/dev/null || echo N14_NPRM'",
                ("N14_UPRM", "N14_NPRM"),
            ),
            (
                "echo STOP > /tmp/c1.stop && read H0 < /tmp/h0.pid && kill $H0 && wait && ip nat flush && ip nat masq off && ip nat forward off && echo N14_STOP_OK",
                ("N14_STOP_OK",),
            ),
            (
                "! grep -q 'ns id=1' /proc/net/netns && ! grep -q veth0 /proc/net/dev && rm -f /tmp/h0.pid /tmp/h1.pid /tmp/c1.* && echo N14_B1_OK",
                ("N14_B1_OK",),
            ),
            # Stage N15 (ADR-0254) Boot 1: Live RS core-service reincarnation (NET & SCHED), DS endpoint rotation, and VFS reconnect
            (
                "awk '/^service net state=running .*instance=1 restarts=0\\/4$/{n=1} /^service sched state=running .*instance=1 restarts=0\\/4$/{s=1} END{print \"N15_REG=\" n s}' /proc/services",
                ("N15_REG=11",),
            ),
            (
                "{ /sbin/service down net 2>/dev/null || echo N15_NDN; } && { /sbin/service down sched 2>/dev/null || echo N15_SDN; }",
                ("N15_NDN", "N15_SDN"),
            ),
            (
                "su alice -c '{ echo crash 2>/dev/null >/proc/net/ctl || echo N15_AP1; } && { echo crash 2>/dev/null >/proc/perf/ctl || echo N15_AP2; }'",
                ("N15_AP1", "N15_AP2"),
            ),
            (
                "awk '/^service net /{print $4} /^service sched /{print $4}' /proc/services > /tmp/n15.ep && echo N15_EP0",
                ("N15_EP0",),
            ),
            (
                "httpd -p 18889 -d /persist -q -P /tmp/rs_h.pid & while [ ! -f /tmp/rs_h.pid ]; do :; done && httpget http://127.0.0.1:18889/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                "echo crash > /proc/net/ctl && read HP < /tmp/rs_h.pid && kill $HP && wait && rm -f /tmp/rs_h.pid && echo N15_NCRASH_OK",
                ("N15_NCRASH_OK",),
            ),
            (
                "awk 'NR==FNR{a[NR]=$1;next} /^service net state=running /{o=($4!=a[1]&&$5==\"instance=2\"&&$6==\"restarts=1/4\")} END{print \"N15_N1=\" o+0}' /tmp/n15.ep /proc/services",
                ("N15_N1=1",),
            ),
            (
                'ping -q -c 1 10.0.2.2 >/dev/null && echo "after-crash" | nc 10.0.2.2 8080 && httpget http://10.0.2.2/hello',
                ("AFTER-CRASH", "hello from micros"),
            ),
            (
                "/sbin/service restart net | grep -q 'state=running .*instance=3 restarts=2/4' && ping -q -c 1 10.0.2.2 >/dev/null && ping -q -6 -c 1 fd00::2 >/dev/null && echo N15_NRST_OK",
                ("N15_NRST_OK",),
            ),
            (
                "echo crash > /proc/perf/ctl && perf stat -- /bin/true >/dev/null && grep -q '^order_violations 0$' /proc/lockstat && echo N15_SCRASH_OK",
                ("N15_SCRASH_OK",),
            ),
            (
                "awk 'NR==FNR{a[NR]=$1;next} /^sched online /{d=$3} /^service sched state=running /{o=($4!=a[2]&&$4==d&&$5==\"instance=2\"&&$6==\"restarts=1/4\")} END{print \"N15_S1=\" o+0}' /tmp/n15.ep /proc/services",
                ("N15_S1=1",),
            ),
            (
                "/sbin/service restart sched | grep -q 'state=running .*instance=3 restarts=2/4' && grep -q '^order_violations 0$' /proc/lockstat && rm -f /tmp/n15.ep && echo N15_SRST_OK",
                ("N15_SRST_OK",),
            ),
            # Stage N16 (ADR-0255) Boot 1: Runtime sysconf(_SC_IPV6/_SC_RAW_SOCKETS), L2 virtual bridge + FDB, per-netns FW, and IPv6 L3 forwarding
            (
                'getconf _POSIX_VERSION && getconf NPROCESSORS_ONLN && sandbox -p stdio -- /bin/getconf _POSIX_VERSION && su alice -c "getconf NPROCESSORS_ONLN" && { sandbox -e -p stdio -- /bin/free 2>/dev/null || echo N16_VM_DENY; }',
                ("202405", "4", "202405", "4", "N16_VM_DENY"),
            ),
            (
                'unshare -n sh -c "echo x >/tmp/n16_1.r; while [ ! -f /tmp/n16.stop ]; do :; done" & while [ ! -f /tmp/n16_1.r ]; do :; done && echo N16_NS1_OK',
                ("N16_NS1_OK",),
            ),
            (
                'unshare -n sh -c "echo x >/tmp/n16_2.r; while [ ! -f /tmp/n16.stop ]; do :; done" & while [ ! -f /tmp/n16_2.r ]; do :; done && echo N16_NS2_OK',
                ("N16_NS2_OK",),
            ),
            (
                "ip link add br0 type bridge && ip addr add 10.202.0.1/24 dev br0 && ip addr add fd02::1/64 dev br0 && ip link set br0 up && echo N16_BR0_OK",
                ("N16_BR0_OK",),
            ),
            (
                "ip link add veth1 type veth peer name eth0 netns 1 && ip link add veth2 type veth peer name eth0 netns 2 && ip link set veth1 master br0 up && ip link set veth2 master br0 up && echo N16_VETH_OK",
                ("N16_VETH_OK",),
            ),
            (
                'nsenter -n=1 sh -c "ip addr add 10.202.0.2/24 dev eth0 && ip addr add fd02::2/64 dev eth0 && ip link set eth0 up" && echo N16_IP1_OK',
                ("N16_IP1_OK",),
            ),
            (
                'nsenter -n=2 sh -c "ip addr add 10.202.0.3/24 dev eth0 && ip addr add fd02::3/64 dev eth0 && ip link set eth0 up" && echo N16_IP2_OK',
                ("N16_IP2_OK",),
            ),
            (
                'nsenter -n=2 httpd -p 8089 -d /etc -q -P /tmp/n16_h2.pid & while [ ! -f /tmp/n16_h2.pid ]; do :; done && nsenter -n=1 sh -c "ping -q -c 2 10.202.0.3 >/dev/null && ping -q -6 -c 2 fd02::3 >/dev/null && httpget http://10.202.0.3:8089/hostname"',
                ("micros",),
            ),
            (
                'ip bridge show | awk \'/bridge .*name=br0 .*ports=2 fdb=2 fdb_hits=[1-9]/{b=1} /fdb bridge=br0 .*port=veth[12]/{f++} END{ok=(f>=2); print "N16_FDB=" b ok}\'',
                ("N16_FDB=11",),
            ),
            (
                'nsenter -n=1 sh -c "fwctl enable && fwctl add in drop ipv4 icmp iface eth0" && { ping -q -c 1 -W 200 10.202.0.2 >/dev/null || echo N16_FW1_BLK; } && ping -q -c 1 10.202.0.3 >/dev/null && echo N16_FW_ISO',
                ("N16_FW1_BLK", "N16_FW_ISO"),
            ),
            (
                'fwctl status | grep -q "firewall: disabled" && nsenter -n=1 sh -c "{ arp -s 10.0.2.99 52:54:00:11:22:33 2>/dev/null || echo N16_ARP_PRM; } && { wg flush wg0 2>/dev/null || echo N16_WG_PRM; } && fwctl flush && fwctl disable"',
                ("N16_ARP_PRM", "N16_WG_PRM"),
            ),
            (
                "ip link set veth1 nomaster && ip link set veth2 nomaster && ip link del br0 && ip addr add fd01:1::1/64 dev veth1 && ip addr add fd01:2::1/64 dev veth2 && ip nat forward6 on && echo N16_V6R_OK",
                ("N16_V6R_OK",),
            ),
            (
                'nsenter -n=1 sh -c "ip addr add fd01:1::2/64 dev eth0 && ip -6 route add default via fd01:1::1 dev eth0" && nsenter -n=2 sh -c "ip addr add fd01:2::2/64 dev eth0 && ip -6 route add default via fd01:2::1 dev eth0" && echo N16_V6C_OK',
                ("N16_V6C_OK",),
            ),
            (
                'nsenter -n=1 sh -c "ping -q -6 -c 1 fd01:2::2 >/dev/null && ip -6 route show | grep -q \'default via fd01:1::1\'" && ip nat show | grep -q "ipv6_forward=1 v6_fwd_pkts=[1-9]" && echo N16_FWD6_OK',
                ("N16_FWD6_OK",),
            ),
            (
                'read H2 < /tmp/n16_h2.pid && kill $H2 && echo STOP > /tmp/n16.stop && wait && ip nat forward6 off && rm -f /tmp/n16* && ! grep -q "ns id=1" /proc/net/netns && ! grep -q "name=br0" /proc/net/bridge && echo N16_CLN_OK',
                ("N16_CLN_OK",),
            ),
            # Stage N18 (ADR-0257) Boot 1: Clang/LLD -gdwarf-4 .debug_line + /lib/ld.so PIE ASLR rendezvous + /bin/mdb source debugging
            (
                'readelf -S /usr/libexec/osfull/m14_2 | grep -q "\\.debug_line" && readelf -wL /usr/libexec/osfull/m14_2 | grep -q "/usr/libexec/osfull/m14_2.c" && echo M142_ELF_OK',
                ("M142_ELF_OK",),
            ),
            (
                'mdb -b -ex "b m14_2.c:3" -ex run -ex bt -ex list -ex finish -ex "del 1" -ex next -ex next -ex c /usr/libexec/osfull/m14_2 > /tmp/m142.out && echo M142_RUN_OK',
                ("M142_RUN_OK",),
            ),
            (
                'awk \'/Breakpoint 1 hit.*<helper\\+.*m14_2\\.c:3/{a=1}/#1 .*<main\\+.*m14_2\\.c:7/{b=1}/=> +3.*int y = x \\+ 10;/{c=1}/m14_2\\.c:8/{d=1}/m14_2\\.c:9/{e=1}/M14_2_RUN=80/{f=1}/exited with status 0/{g=1}END{print "M142_B1=" a b c d e f g}\' /tmp/m142.out',
                ("M142_B1=1111111",),
            ),
            (
                "rm -f /tmp/m142.out && echo M142_CLN_OK",
                ("M142_CLN_OK",),
            ),
            # Stage N20 (ADR-0264 / M17) Boot 1: 48 MiB concurrent multi-process RAM, 64/128 GiB high-VA COW fork, 9 MiB streaming PIE, 6 MiB chunked swap
            (
                "/usr/libexec/osfull/m17mem",
                ("M17_MEM_OK=48M_64G_128G",),
            ),
            (
                'gunzip -c /usr/libexec/osfull/bigpie.gz > /tmp/bp && chmod 0755 /tmp/bp && [ "$(wc -c < /tmp/bp)" -ge 9437184 ] && /tmp/bp && rm -f /tmp/bp && echo M17_P2',
                ("M17_PIE_OK=9M", "M17_P2"),
            ),
            (
                "dd if=/dev/zero of=/tmp/bswp bs=4096 count=1 seek=1536 2>/dev/null && chmod 600 /tmp/bswp && mkswap /tmp/bswp && swapon /tmp/bswp && grep -q 'SwapTotal:.*6144 kB' /proc/meminfo && swapoff /tmp/bswp && rm -f /tmp/bswp && echo M17_CSWP_OK",
                ("Setting up swapspace version 1, size = 6144 KiB (1536 pages)", "M17_CSWP_OK"),
            ),
            ('fc -l | grep -q "M17_CSWP_OK" && echo HIST_OK', ("HIST_OK",)),
            ("echo H4_ALPHA", ("H4_ALPHA",)),
            ("fc -s ALPHA=BETA echo 2>/dev/null", ("H4_BETA",)),
            ("expr 6 '*' 7", ("42",)),
            ("ls /bin | wc -l | tr -d ' '", ("169",)),
            # Stage N21 (ADR-0265) Boot 1: 5-service RS live fault recovery (BLK, TTY, MFS, NET, SCHED) & dynamic /sbin/virtio-rngd
            (
                'awk \'/^service (blk|tty|mfs|net|sched) state=running /{c++} END{print "N21_REG=" c}\' /proc/services',
                ("N21_REG=5",),
            ),
            (
                '! cat /proc/service_ctl 2>/dev/null && ! su alice -c "echo crash blk > /proc/service_ctl" 2>/dev/null && echo N21_PERM_OK',
                ("N21_PERM_OK",),
            ),
            (
                'dd if=/dev/zero of=/tmp/n21swp bs=4096 count=16 2>/dev/null && chmod 600 /tmp/n21swp && mkswap /tmp/n21swp >/dev/null && swapon /tmp/n21swp && echo "N21_PRE_BLK" > /persist/n21.txt && echo N21_SWP_UP',
                ("N21_SWP_UP",),
            ),
            (
                'echo "crash blk" > /proc/service_ctl && /sbin/service status blk | grep -q restarts=1/4 && grep -q N21_PRE_BLK /persist/n21.txt && echo "N21_POST_BLK" >> /persist/n21.txt && echo N21_BLK_OK',
                ("N21_BLK_OK",),
            ),
            (
                'echo "crash mfs" > /proc/service_ctl && /sbin/service status mfs | grep -q restarts=1/4 && grep -q N21_POST_BLK /persist/n21.txt && echo "N21_POST_MFS" >> /persist/n21.txt && swapoff /tmp/n21swp && rm -f /tmp/n21swp && echo N21_MFS_OK',
                ("N21_MFS_OK",),
            ),
            (
                'stty -a >/dev/null && echo "crash tty" > /proc/service_ctl && /sbin/service status tty | grep -q restarts=1/4 && stty -a | grep -q icanon && echo N21_TTY_OK',
                ("N21_TTY_OK",),
            ),
            (
                'N0=$(/sbin/service status net | awk \'{print $6}\'); S0=$(/sbin/service status sched | awk \'{print $6}\'); echo "crash net" > /proc/service_ctl && echo "crash sched" > /proc/service_ctl && echo N21_NS_CRASHED',
                ("N21_NS_CRASHED",),
            ),
            (
                '[ "$(/sbin/service status net | awk \'{print $6}\')" != "$N0" ] && [ "$(/sbin/service status sched | awk \'{print $6}\')" != "$S0" ] && echo N21_NS_OK',
                ("N21_NS_OK",),
            ),
            (
                'PA=$(awk \'/^rng/{print $5}\' /proc/platform); /sbin/service up -r 2 -M ${PA#base=}:0x1000:0x70:0 -D 1 rng /sbin/virtio-rngd -P /tmp/r.pid -S /tmp/r.st >/dev/null && while [ ! -f /tmp/r.pid ]; do :; done && echo N21_RNG_UP',
                ("N21_RNG_UP",),
            ),
            (
                'grep -q driver=virtio-rngd /proc/platform && B0=$(awk \'/^rng/{print $7}\' /proc/platform) && dd if=/dev/random bs=32 count=1 >/dev/null 2>&1 && B1=$(awk \'/^rng/{print $7}\' /proc/platform) && [ "${B1#bytes=}" -gt "${B0#bytes=}" ] && echo N21_RNG_IO',
                ("N21_RNG_IO",),
            ),
            # Stage N23.1 (ADR-0269): RS Live Update with SEF state transfer + automatic rollback on /sbin/virtio-rngd
            (
                'P0=$(cat /tmp/r.pid); rm -f /tmp/r.pid; /sbin/service update rng /sbin/virtio-rngd -P /tmp/r.pid -S /tmp/r.st | grep -q "instance=2 restarts=0/2 updates=1" && while [ ! -f /tmp/r.pid ]; do :; done && echo N23_LU_OK',
                ("N23_LU_OK",),
            ),
            (
                '[ "$(cat /tmp/r.pid)" != "$P0" ] && grep -q lu_transfers=1 /tmp/r.st && grep -q "service rng .*restarts=0/2 updates=1" /proc/services && dd if=/dev/random bs=32 count=1 >/dev/null 2>&1 && echo N23_LU_ST',
                ("N23_LU_ST",),
            ),
            (
                'P1=$(cat /tmp/r.pid); ! /sbin/service update rng /usr/libexec/osfull/lufail reject 2>/dev/null && while ! grep -q lu_rollbacks=1 /tmp/r.st; do :; done && [ "$(cat /tmp/r.pid)" = "$P1" ] && echo N23_LU_RB1',
                ("N23_LU_RB1",),
            ),
            (
                '! /sbin/service update rng /usr/libexec/osfull/lufail crash 2>/dev/null && while ! grep -q lu_rollbacks=2 /tmp/r.st; do :; done && dd if=/dev/random bs=32 count=1 >/dev/null 2>&1 && echo N23_LU_RB2',
                ("N23_LU_RB2",),
            ),
            (
                '! /sbin/service update -t 500 rng /bin/sleep 5 2>/dev/null && ! /sbin/service update rng /no/bin 2>/dev/null && /sbin/service status rng | grep -q "instance=2 restarts=0/2 updates=1" && echo N23_LU_RB3',
                ("N23_LU_RB3",),
            ),
            (
                'P0=$(cat /tmp/r.pid); rm -f /tmp/r.pid; kill -9 $P0; while [ ! -f /tmp/r.pid ]; do :; done; [ "$(cat /tmp/r.pid)" != "$P0" ] && /sbin/service status rng | grep -q restarts=1/2 && echo N21_RNG_RSP',
                ("N21_RNG_RSP",),
            ),
            (
                '/sbin/service down rng >/dev/null && rm -f /tmp/r.pid /tmp/r.st && ! grep -q driver=virtio-rngd /proc/platform && dd if=/dev/random bs=16 count=1 >/dev/null 2>&1 && echo N21_RNG_DN',
                ("N21_RNG_DN",),
            ),
            # Stage N23.2 (ADR-0270): goldfish-rtc hardware wall clock + independent PCI (pcid/lspci) & MIB (mibd/sysctl) services with SEF Live Update
            (
                'RB=$(awk \'/^rtc/{sub(/base=/,"",$4);print $4}\' /proc/platform); /sbin/service up -r 2 -M $RB:0x1000 rtc /sbin/goldfish-rtcd -P /tmp/t.p -S /tmp/t.s >/dev/null && while [ ! -f /tmp/t.p ]; do :; done && [ "$(date +%Y)" -ge 2026 ] && echo N23_RTC_OK',
                ("N23_RTC_OK",),
            ),
            (
                'rm -f /tmp/t.p; /sbin/service update rtc /sbin/goldfish-rtcd -P /tmp/t.p -S /tmp/t.s | grep -q updates=1 && while [ ! -f /tmp/t.p ]; do :; done && grep -q lu_transfers=1 /tmp/t.s && echo N23_RTC_LU',
                ("N23_RTC_LU",),
            ),
            (
                '/sbin/service down rtc >/dev/null && rm -f /tmp/t.p /tmp/t.s && PB=$(awk \'/^pcie/{sub(/base=/,"",$4);sub(/size=/,"",$5);print $4":"$5}\' /proc/platform) && echo N23_RTC_DN',
                ("N23_RTC_DN",),
            ),
            (
                '/sbin/service up -r 2 -M $PB pci /sbin/pcid -P /tmp/p.p -S /tmp/p.s >/dev/null && while [ ! -f /tmp/p.p ]; do :; done && /sbin/lspci -vn | grep -q "00:00\\.0 .*1b36:0008" && echo N23_PCI_OK',
                ("N23_PCI_OK",),
            ),
            (
                '! su alice -c "/sbin/lspci --claim 00:00.0 evil" 2>/dev/null && /sbin/lspci --claim 00:00.0 hostbr >/dev/null && rm -f /tmp/p.p && /sbin/service update pci /sbin/pcid -P /tmp/p.p -S /tmp/p.s | grep -q updates=1 && echo N23_PCI_LU',
                ("N23_PCI_LU",),
            ),
            (
                'while [ ! -f /tmp/p.p ]; do :; done; /sbin/lspci -v | grep -q hostbr && grep -q lu_transfers=1 /tmp/p.s && /sbin/lspci --release 00:00.0 >/dev/null && /sbin/service down pci >/dev/null && rm -f /tmp/p.p /tmp/p.s /var/run/pci.sock && echo N23_PCI_DN',
                ("N23_PCI_DN",),
            ),
            (
                '/sbin/service up -r 2 mib /sbin/mibd -P /tmp/m.p -S /tmp/m.s >/dev/null && while [ ! -f /tmp/m.p ]; do :; done && /sbin/sysctl -n hw.machine_arch | grep -q "^riscv64$" && /sbin/sysctl -a | grep -q "hw.ncpu = 4" && echo N23_MIB_UP',
                ("N23_MIB_UP",),
            ),
            (
                '! su alice -c "/sbin/sysctl -w minix.debug_level=7" 2>/dev/null && /sbin/sysctl -w minix.debug_level=7 | grep -q "= 7$" && rm -f /tmp/m.p && /sbin/service update mib /sbin/mibd -P /tmp/m.p -S /tmp/m.s | grep -q updates=1 && echo N23_MIB_LU',
                ("N23_MIB_LU",),
            ),
            (
                'while [ ! -f /tmp/m.p ]; do :; done; /sbin/sysctl -w kern.hostname=box23 >/dev/null && [ "$(hostname)" = box23 ] && /sbin/sysctl -w kern.hostname=micros >/dev/null && [ "$(hostname)" = micros ] && echo N23_MIB_HN',
                ("N23_MIB_HN",),
            ),
            (
                '! unshare -u --hostname c1 /sbin/sysctl -w minix.debug_level=9 2>/dev/null && ! /sbin/sysctl -w minix.debug_level=4294967303 2>/dev/null && ! /sbin/sysctl -w vm.reclaim_limit=-1 2>/dev/null && echo N23_MIB_SEC',
                ("N23_MIB_SEC",),
            ),
            (
                '[ "$(/sbin/sysctl -n minix.debug_level)" = 7 ] && [ "$(/sbin/sysctl -n minix.mib.lu_transfers)" = 1 ] && /sbin/service down mib >/dev/null && rm -f /tmp/m.p /tmp/m.s /var/run/mib.sock && echo N23_MIB_DN',
                ("N23_MIB_DN",),
            ),
            PS_CHECK_STEP,
            ("exit", (PASS,)),
        )
    else:
        commands = (
            ("uname -s", ("micros",)),
            (probe_cmd, (probe_pass,)),
            ("/usr/libexec/osfull/hello", ("OSFULL_HELLO=37",)),
            ("/usr/libexec/osfull/dlhost", ("DL_SO=66",)),
            ("/usr/libexec/osfull/fpcalc", ("FP_OK=1.4142 1.0000 32.0 6.50 1",)),
            ("/usr/libexec/osfull/sdkapp", ("SDK_ERR=2", "SDK_SELF=43 4 main")),
            ("su - alice -c 'id -u && cat $HOME/note'", ("1000", "hi")),
            ('printf "secret2\\nid -un\\nexit\\n" | login alice', ("alice",)),
            ('su alice -c \'printf "badpw\\n" | su root -c id 2>/dev/null || echo BAD_SU_OK\'', ("BAD_SU_OK",)),
            ("touch /tmp/rootf && su alice -c 'rm -f /tmp/rootf 2>/dev/null || echo STICKY_OK' && rm -f /tmp/rootf", ("STICKY_OK",)),
            ("passwd -l alice && passwd -S alice && passwd -u alice && passwd -S alice", ("alice L", "alice P")),
            ("useradd -m tmpusr && test -d /home/tmpusr && userdel -r tmpusr && echo UDEL_OK", ("UDEL_OK",)),
            ('grep -q "^alice:" /etc/passwd && echo PWDB_OK', ("PWDB_OK",)),
            ("ar t /usr/libexec/osfull/libcalc.a", ("calc.o",)),
            ("strip -o /tmp/tutils /bin/tutils && /tmp/tutils strings /usr/libexec/osfull/libplug.so | grep -q SO_V1 && echo STRIP_OK", ("STRIP_OK",)),
            ('nm /bin/tutils | grep -q " T _start" && echo NM_ELF_OK', ("NM_ELF_OK",)),
            ('cd /tmp && ar x /usr/libexec/osfull/libcalc.a calc.o && nm -g calc.o | grep -q " T calc" && rm calc.o /tmp/tutils && cd / && echo ARX_OK', ("ARX_OK",)),
            ("host -6 peer.micros.test", ("peer.micros.test has IPv6 address fd00::2",)),
            (
                "ping -q -6 -c 1 fd00::2",
                (
                    "PING fd00::2 (fd00::2): 16 data bytes",
                    "--- fd00::2 ping statistics ---",
                    "1 packets transmitted, 1 received, 0% packet loss",
                ),
            ),
            ('echo "v6-net" | nc -6 fd00::2 8081', ("V6-NET",)),
            ("httpget -6 http://peer.micros.test/chunked", ("chunk-ok",)),
            ("find /usr/include/sys -type f | wc -l | tr -d ' '", ("37",)),
            ("grep -q pthread_create /usr/include/pthread.h && echo SDK2_OK", ("SDK2_OK",)),
            ("test -c /dev/zero && test -c /dev/full && test -b /dev/vdb && test -b /dev/vdb1 && test -d /proc/1 && echo DEV2_OK", ("DEV2_OK",)),
            ("dd if=/dev/urandom bs=16 count=1 2>/dev/null | wc -c | tr -d ' '", ("16",)),
            ("cat /proc/uptime | grep -q '\\.' && echo UPTIME_OK", ("UPTIME_OK",)),
            ("grep -q riscv64 /proc/cpuinfo && echo CPU_OK", ("CPU_OK",)),
            (
                "awk '/^VfsVnodesTotal:.*512$/{v=1}/^ram_fdt_bytes.*: [1-9]/{f=1}/^ram_managed_bytes.*: [1-9]/{m=1}/^ram_clamped_bytes.*: [0-9]/{c=1}END{print \"PM=\" v f m c}' /proc/meminfo /proc/platform",
                ("PM=1111",),
            ),
            ("grep -q 'Pid:' /proc/self/status && echo PROC_SELF_OK", ("PROC_SELF_OK",)),
            (
                "ps -e | awk '/\\[(vm|pm|tty|blk|vfs|mfs|net|ds|sched|rs)\\]/{c++} END{print \"ALL_SVC=\" c}'",
                ("ALL_SVC=10",),
            ),
            (
                "awk '/^sched online .*load_samples=[1-9]/ || /^rs online endpoint=0x/ || /^ds online$/ {c++} END{print \"CP_TEL=\" c}' /proc/services",
                ("CP_TEL=3",),
            ),
            (
                "httpd -p 8080 -d /persist -q -P /tmp/httpd.pid & while [ ! -f /tmp/httpd.pid ]; do :; done && httpget http://127.0.0.1:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            ('echo "PROBE_HTTP 8080" | nc -w 20 10.0.2.2 8082', ("EXT_HTTP_OK",)),
            (
                'rlogind -p 2323 -q -P /tmp/rlogind.pid & while [ ! -f /tmp/rlogind.pid ]; do :; done && printf "alice\\nsecret2\\nid -un; tty; pwd; exit\\n" | nc -w 20 127.0.0.1 2323 | awk \'/alice/{a=1} /\\/dev\\/pts\\/0/{t=1} /\\/home\\/alice/{h=1} END{print "RL_LOOP=" a t h}\'',
                ("RL_LOOP=111",),
            ),
            ('echo "PROBE_RLOGIN 2323 alice secret2" | nc -w 20 10.0.2.2 8082', ("EXT_RLOGIN_OK",)),
            (
                'netstat -lnt | awk \'/0\\.0\\.0\\.0:8080 .*LISTEN/{h=1} /0\\.0\\.0\\.0:2323 .*LISTEN/{r=1} END{print "NS_LIVE=" h r}\'',
                ("NS_LIVE=11",),
            ),
            (
                'ifconfig -s | awk \'/^lo / {l=1} /^eth0 .*10\\.0\\.2\\.16/ {e=1} END{print "IFS=" l e}\'',
                ("IFS=11",),
            ),
            (
                'top -bn1 -p 1 | awk \'/load average:/ {l=1} /^ *1 / {p=1} END{print "TOP2=" l p}\'',
                ("TOP2=11",),
            ),
            ("kill $(cat /tmp/httpd.pid) $(cat /tmp/rlogind.pid) && wait && echo DAEMONS_STOPPED", ("DAEMONS_STOPPED",)),
            (
                "/sbin/service up -r 2 crasher /usr/libexec/osfull/crasher >/dev/null && while [ ! -f /tmp/c.ok ]; do :; done && cat /tmp/c.ok",
                ("HEALED",),
            ),
            (
                "/sbin/service list | grep -q 'service crasher state=running .*instance=2 restarts=1/2' && /sbin/service down crasher && rm /tmp/c.once /tmp/c.ok",
                ("service crasher down",),
            ),
            (
                "/sbin/service up -r 2 web /bin/httpd -p 8080 -d /persist -q -P /tmp/web.pid >/dev/null && while [ ! -f /tmp/web.pid ]; do :; done && httpget http://127.0.0.1:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                'read P1 < /tmp/web.pid; rm /tmp/web.pid; kill -9 $P1; while [ ! -f /tmp/web.pid ]; do :; done; read P2 < /tmp/web.pid; [ "$P1" != "$P2" ] && httpget http://127.0.0.1:8080/out.txt',
                ("ALPHA PERSISTED",),
            ),
            (
                "su alice -c '/sbin/service down web 2>/dev/null || echo SVC_PERM_OK'",
                ("SVC_PERM_OK",),
            ),
            (
                "rm /tmp/web.pid && /sbin/service restart web | grep -q 'state=running .*instance=3 restarts=2/2' && while [ ! -f /tmp/web.pid ]; do :; done && httpget http://127.0.0.1:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                "/sbin/service restart web | grep -q 'pid=0 state=failed .*restarts=3/2' && grep -q 'service web state=failed .*restarts=3/2' /proc/services && /sbin/service down web && rm /tmp/web.pid",
                ("service web down",),
            ),
            (
                "find /etc -type f | sort",
                (
                    "/etc/.pwd.lock",
                    "/etc/fstab",
                    "/etc/group",
                    "/etc/hostname",
                    "/etc/motd",
                    "/etc/passwd",
                    "/etc/profile",
                    "/etc/rc",
                    "/etc/rc.conf",
                    "/etc/rc.d/crond",
                    "/etc/rc.d/httpd",
                    "/etc/rc.d/sshd",
                    "/etc/rc.d/syslogd",
                    "/etc/rc.shutdown",
                    "/etc/resolv.conf",
                    "/etc/shadow",
                    "/etc/ssh/ssh_host_ed25519_key",
                    "/etc/ssh/ssh_host_ed25519_key.pub",
                    "/etc/ssl/ca.key",
                    "/etc/ssl/ca.pem",
                    "/etc/ssl/server.key",
                    "/etc/ssl/server.pem",
                    "/etc/sudoers",
                    "/etc/syslog.conf",
                    "/etc/wireguard/wg0.conf",
                ),
            ),
            ("cat /etc/resolv.conf | grep 10.0.2.3", ("nameserver 10.0.2.3",)),
            ("/bin/[ -x /usr/libexec/osfull/hello ] && echo EXEC_OK", ("EXEC_OK",)),
            ("wc -l < /etc/passwd | tr -d ' '", ("2",)),
            ("basename /usr/libexec/osfull/hello", ("hello",)),
            (
                "gzip -l /persist/out.txt.gz | grep -q out.txt && gunzip -f /persist/out.txt.gz && cat /persist/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                "gzip -k /persist/hello.c && zcat /persist/hello.c.gz | grep -q C17_SELFHOST && rm /persist/hello.c.gz && echo GZ2_OK",
                ("GZ2_OK",),
            ),
            (
                "sha256sum -c -q /persist/sums.txt && echo SHA2_OK",
                ("SHA2_OK",),
            ),
            (
                "mkdir /tmp/u2 && tar -xzf /persist/bundle.tar.gz -C /tmp/u2 && cmp /persist/hello.c /tmp/u2/hello.c && rm -rf /tmp/u2 && echo TAR2_OK",
                ("TAR2_OK",),
            ),
            (
                "tar -tzvf /persist/bundle.tar.gz 2>/dev/null | grep -q 'out.txt' && echo TV_OK",
                ("TV_OK",),
            ),
            (
                "tar -cf - -C /persist out.txt | tar -tf - | grep -q out.txt && echo TAR_PIPE_OK",
                ("TAR_PIPE_OK",),
            ),
            (
                'printf "micros-boot2" | base64 -w 0 | base64 -d && echo ""',
                ("micros-boot2",),
            ),
            (
                "free -m -t | awk '/^Mem:/ && $2>=16 && $4>0 {m=1} /^Total:/ {t=1} END{print \"FREE2=\" m t}'",
                ("FREE2=11",),
            ),
            (
                "su alice -c 'poweroff 2>/dev/null || echo POWEROFF_PERM_OK'",
                ("POWEROFF_PERM_OK",),
            ),
            (
                "su alice -c 'halt 2>/dev/null || echo HALT_PERM_OK'",
                ("HALT_PERM_OK",),
            ),
            (
                'sshd -p 2222 -q -P /tmp/sshd.pid & while [ ! -f /tmp/sshd.pid ]; do :; done && netstat -lnt | grep -q \'0\\.0\\.0\\.0:2222 .*LISTEN\' && echo SSHD2_OK',
                ("SSHD2_OK",),
            ),
            (
                'ssh -p 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1 "echo SSH_BOOT2_OK; exit 9"; echo SSH_RC=$?',
                ("SSH_BOOT2_OK", "SSH_RC=9"),
            ),
            (
                'printf "secret2\\n" | ssh -p 2222 -i /nonexistent -q -o StrictHostKeyChecking=yes alice@127.0.0.1 "id -un"',
                ("alice",),
            ),
            (
                'ssh -p 2222 -i /etc/ssh/ssh_host_ed25519_key -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1 "echo BAD" 2>/dev/null || echo SSH_DENY_OK',
                ("SSH_DENY_OK",),
            ),
            (
                'ssh -p 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1 "pwd; uname -m"',
                ("/home/alice", "riscv64"),
            ),
            (
                'printf "get cp.txt /tmp/sf.dl\\nrm cp.txt\\nexit\\n" | sftp -P 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes alice@127.0.0.1 && echo SFTP2_OK',
                ("SFTP2_OK",),
            ),
            (
                "cmp /persist/out.txt /tmp/sf.dl && rm /tmp/sf.dl && mkdir /tmp/sd && cp /persist/out.txt /tmp/sd/f && echo SFTP2_CMP_OK",
                ("SFTP2_CMP_OK",),
            ),
            (
                "scp -r -P 2222 -i /home/alice/.ssh/id_ed25519 -q -o StrictHostKeyChecking=yes -o BatchMode=yes /tmp/sd alice@127.0.0.1:/home/alice/sd && echo SCPR_OK",
                ("SCPR_OK",),
            ),
            (
                "cmp /persist/out.txt /home/alice/sd/f && rm -rf /tmp/sd /home/alice/sd && echo SCPR_CMP_OK",
                ("SCPR_CMP_OK",),
            ),
            (
                "kill $(cat /tmp/sshd.pid) && wait && echo SSHD2_STOP_OK",
                ("SSHD2_STOP_OK",),
            ),
            (
                'httpd --tls -p 8443 -d /persist --cert /etc/ssl/server.pem --key /etc/ssl/server.key -q -P /tmp/httpsd.pid & while [ ! -f /tmp/httpsd.pid ]; do :; done && netstat -lnt | grep -q \'0\\.0\\.0\\.0:8443 .*LISTEN\' && echo HTTPS2_LISTEN_OK',
                ("HTTPS2_LISTEN_OK",),
            ),
            (
                "httpget https://127.0.0.1:8443/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                "certgen --verify /etc/ssl/server.pem --ca-cert /etc/ssl/ca.pem --host evil.test 2>/dev/null || echo TLS_DENY_OK",
                ("TLS_DENY_OK",),
            ),
            (
                "kill $(cat /tmp/httpsd.pid) && wait && echo HTTPSD2_STOP_OK",
                ("HTTPSD2_STOP_OK",),
            ),
            (
                "grep -q AUTH_AUDIT_1 /var/log/auth.log && grep -q alice /var/log/cron.log && cat /home/alice/cron.out && echo LOG2_PERSIST_OK",
                ("alice", "LOG2_PERSIST_OK"),
            ),
            (
                "syslogd -q -n 2 -P /var/run/syslogd.pid & while [ ! -f /var/run/syslogd.pid ]; do :; done && echo SLD2_UP_OK",
                ("SLD2_UP_OK",),
            ),
            (
                "su alice -c 'logger -t userchk -p user.info ALICE_LOG2' && crond -1 -q -T 1781533800 && wait && echo SLD2_DONE_OK",
                ("SLD2_DONE_OK",),
            ),
            (
                "grep -q ALICE_LOG2 /var/log/messages && crontab -u alice -l | grep -q cron.out && echo SLD2_CHK_OK",
                ("SLD2_CHK_OK",),
            ),
            (
                "logger -t fbchk -p user.notice SYSLOG_FB2 && grep -q SYSLOG_FB2 /tmp/syslog && rm -f /tmp/syslog && echo SLD2_FB_OK",
                ("SLD2_FB_OK",),
            ),
            (
                "crontab -u alice -r && su alice -c 'crontab -u root -l 2>/dev/null || echo CT_PERM_OK'",
                ("CT_PERM_OK",),
            ),
            (
                "su alice -c 'ln /etc/passwd /tmp/hl2 2>/dev/null || echo HL2_DENY_OK'",
                ("HL2_DENY_OK",),
            ),
            (
                "su alice -c 'ln -s /etc/passwd /tmp/asym2 && cat /tmp/asym2 >/dev/null && echo SYM2_SELF_OK'",
                ("SYM2_SELF_OK",),
            ),
            (
                "cat /tmp/asym2 2>/dev/null || echo SYM2_ROOT_DENY",
                ("SYM2_ROOT_DENY",),
            ),
            (
                "rm /tmp/asym2 && chroot /persist/jail /bin/pwd && chroot /persist/jail /bin/cat /hi && chroot --userspec=alice:dev /persist/jail /bin/id -g",
                ("/", "JAIL_OK", "1000"),
            ),
            (
                "echo pwd | chroot /persist/jail 2>/dev/null",
                ("/",),
            ),
            (
                "chroot /persist/jail /bin/cat /../etc/passwd 2>/dev/null || echo CHR2_DOTDOT_OK",
                ("CHR2_DOTDOT_OK",),
            ),
            (
                "chroot /persist/jail /bin/cat /dev/null 2>/dev/null || echo CHR2_DEV_OK",
                ("CHR2_DEV_OK",),
            ),
            (
                "chroot --userspec=alice /persist/jail /bin/cat /hi && su alice -c 'chroot /persist/jail /bin/pwd 2>/dev/null || echo CHR2_PERM_OK'",
                ("JAIL_OK", "CHR2_PERM_OK"),
            ),
            (
                "su alice -c 'echo own > /tmp/aown && ln /tmp/aown /tmp/aown2 && cat /tmp/aown2 && rm /tmp/aown /tmp/aown2' && rm -rf /persist/jail",
                ("own",),
            ),
            (
                "fsck.mfs -y /persist/v.mfs; echo FSCK2_FIX=$?",
                (
                    "fsck.mfs: /persist/v.mfs: REPAIRED (errors=2 fixed=2 inodes=1/1024 blocks=49/64)",
                    "FSCK2_FIX=1",
                ),
            ),
            (
                "printf '\\001' | dd of=/persist/v.mfs bs=1 seek=8197 count=1 conv=notrunc 2>/dev/null && fsck.mfs -y /persist/v.mfs; echo FSCK2_ZMAP=$?",
                (
                    "fsck.mfs: /persist/v.mfs: REPAIRED (errors=1 fixed=1 inodes=1/1024 blocks=49/64)",
                    "FSCK2_ZMAP=1",
                ),
            ),
            (
                "fsck.mfs -n /persist/v.mfs && rm /persist/v.mfs && echo MFS2_CLEAN_OK",
                (
                    "fsck.mfs: /persist/v.mfs: clean (errors=0 fixed=0 inodes=1/1024 blocks=49/64)",
                    "MFS2_CLEAN_OK",
                ),
            ),
            (
                "cat /var/run/rc.booted",
                ("hostname=micros", "rc_profile=stage_m3"),
            ),
            (
                "/etc/rc.d/httpd start && /etc/rc.d/httpd restart && /etc/rc.d/httpd status && httpget http://127.0.0.1:8080/out.txt && /etc/rc.shutdown && echo RC2_SD_OK",
                ("httpd is running", "ALPHA PERSISTED", "RC2_SD_OK"),
            ),
            (
                "/etc/rc.d/httpd status || echo RC2_STOP_OK",
                ("httpd is stopped", "RC2_STOP_OK"),
            ),
            (
                "shutdown -k -r +5 reboot_chk && su alice -c 'shutdown -k now 2>/dev/null || echo SD2_PERM_OK'",
                (
                    "shutdown: system going down for reboot [dry-run] in 5 minute(s) (reboot_chk)",
                    "SD2_PERM_OK",
                ),
            ),
            (
                "{ echo '#!/bin/sh -e'; echo 'echo SH2:$#:$1'; } > /tmp/s2.sh && chmod 0755 /tmp/s2.sh && /tmp/s2.sh A B && env /tmp/s2.sh C D && rm /tmp/s2.sh && test ! -f /var/run/rc.booted && ls /etc/rc.d | wc -l | tr -d ' '",
                ("SH2:2:A", "SH2:2:C", "4"),
            ),
            (
                "dig +short peer.micros.test A && dig +short peer.micros.test AAAA && dig +short www.micros.test CNAME",
                ("10.0.2.2", "fd00::2", "peer.micros.test"),
            ),
            (
                "dig +short peer.micros.test NS && ntpdate -q 10.0.2.2 >/dev/null && ntpdate 10.0.2.2 >/dev/null && date +%Y",
                ("ns1.micros.test", "2026"),
            ),
            (
                "arp -a 10.0.2.2 | grep -q '52:54:00:aa:bb:01' && route -n | grep -q '127\\.0\\.0\\.0' && echo N2_AR_OK",
                ("N2_AR_OK",),
            ),
            (
                "su alice -c 'ntpdate 10.0.2.2 2>/dev/null || echo NTP2_PERM_OK'",
                ("NTP2_PERM_OK",),
            ),
            (
                "type ulimit && ulimit -n && ulimit -f",
                ("ulimit is a shell builtin", "32", "unlimited"),
            ),
            (
                "grep -q 'Max open files' /proc/self/limits && ( ulimit -Sn 5 && ulimit -Sn && grep -q 'Max open files .* 5 ' /proc/self/limits ) && echo N2_SH_OK",
                ("5", "N2_SH_OK"),
            ),
            (
                "sh -c 'ulimit -Sf 1 && dd if=/dev/zero of=/tmp/ulim.bin bs=512 count=2 2>/dev/null || echo N2_FSIZE_OK' 2>/dev/null && wc -c < /tmp/ulim.bin | tr -d ' ' && rm /tmp/ulim.bin",
                ("N2_FSIZE_OK", "512"),
            ),
            (
                "readelf -h -l -s /usr/libexec/osfull/libplug.so | awk '/DYN/{d=1} /DYNAMIC/{y=1} /pfn/{p=1} END{print \"RE2=\" d y p}'",
                ("RE2=111",),
            ),
            (
                "objdump -d -t /usr/libexec/osfull/libfplug.so | awk '/<fplug>:/{f=1} /(sd|ld|addi|jal|ret|c\\.)/{i=1} END{print \"OD2=\" f i}'",
                ("OD2=11",),
            ),
            (
                "strace -e open -o /tmp/st2.log /bin/cat /etc/hostname && grep -q 'VFS:OPEN(\"/etc/hostname\"' /tmp/st2.log && rm /tmp/st2.log && echo ST2_OK",
                ("micros", "ST2_OK"),
            ),
            (
                "strace -c /bin/ps 2>&1 | grep -q 'total' && echo STC2_OK",
                ("STC2_OK",),
            ),
            (
                "mdb -b -ex start -ex 'x/2i $pc' -ex si -ex 'set $a0 = 0' -ex c /bin/ps | awk '/Stopped \\(signal 5\\)/{s++} /exited with status 0/{e=1} END{print \"MDB2=\" (s>=2) e}'",
                ("MDB2=11",),
            ),
            (
                "sh -c 'cd /tmp && ulimit -c 64 && sh -c \"kill -ABRT \\$\\$\"; true' 2>/dev/null; readelf -n /tmp/core | grep -q 'PRSTATUS:.*signal=6' && echo CR2_OK",
                ("CR2_OK",),
            ),
            (
                "mdb -b -ex regs -ex bt -ex 'x/1xg $sp' /bin/sh /tmp/core | awk '/Core dump loaded:/{c=1} /sepc/{r=1} /#0 /{b=1} END{print \"CORE2=\" c r b}' && rm /tmp/core",
                ("CORE2=111",),
            ),
            (
                "test ! -e /run/boot1.flag && mount | grep -q 'tmpfs on /run type tmpfs' && df -k /run | awk '/tmpfs/ && $2==64{ok=1}END{exit !ok}' && echo MNT2_VOL_OK",
                ("MNT2_VOL_OK",),
            ),
            (
                "/usr/libexec/osfull/mtdemo",
                ("MT_C=0 1 0 1 0",),
            ),
            (
                "mount -a && mount --bind -r /persist /mnt && cmp /persist/out.txt /mnt/out.txt && ( rm -f /mnt/out.txt 2>/dev/null || echo MNT2_RO_OK ) && umount /mnt",
                ("MNT2_RO_OK",),
            ),
            (
                "mount -o remount,nodev / && { cat /dev/null 2>/tmp/ndv.e || echo MNT2_NDV_OK; } && mount -o remount,dev / && cat /dev/null && rm /tmp/ndv.e",
                ("MNT2_NDV_OK",),
            ),
            (
                "umount / 2>/dev/null || echo MNT2_UMR_OK",
                ("MNT2_UMR_OK",),
            ),
            (
                "mount -t tmpfs -o size=16k tmpfs /mnt && mkdir /mnt/data && mount --bind -r /persist /mnt/data && df -k | grep -q '/mnt/data' && echo MNT2_NEST_OK",
                ("MNT2_NEST_OK",),
            ),
            (
                "{ umount /mnt 2>/dev/null || echo MNT2_CHLD_OK; } && { rmdir /mnt 2>/dev/null || echo MNT2_MP_OK; } && umount /mnt/data && rmdir /mnt/data && umount /mnt && echo MNT2_NEST_UM_OK",
                ("MNT2_CHLD_OK", "MNT2_MP_OK", "MNT2_NEST_UM_OK"),
            ),
            (
                "su alice -c 'umount /run 2>/dev/null || echo MNT2_PRM_OK' && umount /run && echo MNT2_RUN_UM_OK",
                ("MNT2_PRM_OK", "MNT2_RUN_UM_OK"),
            ),
            (
                "fwctl status | grep -q 'firewall: disabled' && echo FW2_DEF_OK",
                ("FW2_DEF_OK",),
            ),
            (
                "fwctl enable && fwctl policy in reject && ping -q -6 -c 1 fd00::2 >/dev/null && httpget -6 http://peer.micros.test/chunked",
                ("chunk-ok",),
            ),
            (
                "httpd -p 8080 -d /persist -q -P /tmp/fw2_httpd.pid & while [ ! -f /tmp/fw2_httpd.pid ]; do :; done && fwctl add in allow ipv4 tcp iface eth0 dport 8080",
                (),
            ),
            (
                'fwctl insert 1 in reject ipv4 tcp iface eth0 dport 8080 && echo "PROBE_HTTP 8080" | nc -w 10 10.0.2.2 8082',
                ("EXT_RST",),
            ),
            (
                'fwctl del 2 && fwctl conntrack flush && echo "PROBE_HTTP 8080" | nc -w 10 10.0.2.2 8082',
                ("EXT_HTTP_OK",),
            ),
            (
                "fwctl skip-lo off && ( httpget http://127.0.0.1:8080/out.txt 2>/dev/null || echo FW2_LO_BLK_OK ) && fwctl skip-lo on && httpget http://127.0.0.1:8080/out.txt",
                ("FW2_LO_BLK_OK", "ALPHA PERSISTED"),
            ),
            (
                "fwctl zero && fwctl status | grep -q 'in-default=0/0B' && fwctl flush && fwctl policy in allow && fwctl disable && echo FW2_RST_OK",
                ("FW2_RST_OK",),
            ),
            (
                "kill $(cat /tmp/fw2_httpd.pid) && wait && rm -f /tmp/fw2_httpd.pid && echo FW2_CLN_OK",
                ("FW2_CLN_OK",),
            ),
            (
                "route add default gw 10.0.2.9 metric 50 && route -n | grep -q '10\\.0\\.2\\.9 .*UG .*50' && route del default gw 10.0.2.9 && route -n | grep -q '10\\.0\\.2\\.2 .*UG .*100' && echo RT2_OK",
                ("RT2_OK",),
            ),
            (
                "arp -s 10.0.2.77 52:54:00:11:22:33 && arp -F && arp -n | grep -q '10\\.0\\.2\\.77 .*CM' && arp -F all && { arp -d 10.0.2.77 2>/dev/null || echo ARP2_FL_OK; }",
                ("ARP2_FL_OK",),
            ),
            (
                "su alice -c 'route add -host 1.2.3.4 gw 10.0.2.2 2>/dev/null || arp -s 10.0.2.50 52:54:00:11:22:33 2>/dev/null || echo FW2_PRM_OK'",
                ("FW2_PRM_OK",),
            ),
            # Stage N6 (ADR-0243) Boot 2: post-reboot telemetry, perf top, vmstat periodic, and security
            (
                "grep -q '^sampler enabled=0 ' /proc/perf/stat && awk '/^cpu3 /{c=1} /^ctxt [1-9]/{x=1} END{print \"PSTAT2=\" c x}' /proc/stat",
                ("PSTAT2=11",),
            ),
            (
                "awk '/^nr_total_pages [1-9]/{t=1} /^pgfault [1-9]/{p=1} /^vm_mmap [1-9]/{m=1} END{print \"VSTAT2=\" t p m}' /proc/vmstat",
                ("VSTAT2=111",),
            ),
            (
                "perf top -d 100 -n 5 | awk '/# Samples: [1-9]/{s=1} /Overhead/{h=1} END{print \"PTOP2=\" s h}'",
                ("PTOP2=11",),
            ),
            (
                "vmstat 1 2 | awk 'NR>=3{r++} END{print \"VM2=\" r}'",
                ("VM2=2",),
            ),
            (
                "perf stat -- /bin/echo PERF2_STAT | awk '/^PERF2_STAT$/{e=1} /syscalls/{s=1} /Top syscalls:/{t=1} END{print \"PST2=\" e s t}'",
                ("PST2=111",),
            ),
            (
                "perf record -c 1 -d 100 -o /tmp/p2.data >/dev/null && perf report -i /tmp/p2.data -n 5 | awk '/# Samples: [1-9]/{s=1} /Overhead/{h=1} END{print \"PRPT2=\" s h}' && rm /tmp/p2.data",
                ("PRPT2=11",),
            ),
            (
                "vmstat -s | grep -q 'K free memory' && vmstat -c | grep -q '^cpu0 ' && echo VMST2_OK",
                ("VMST2_OK",),
            ),
            (
                "su alice -c 'vmstat -c >/dev/null && perf stat -- /bin/true >/dev/null && { cat /proc/perf/samples 2>/dev/null || echo PERF2_NS_OK; } && { echo start 2>/dev/null >/proc/perf/ctl || echo PERF2_NC_OK; }'",
                ("PERF2_NS_OK", "PERF2_NC_OK"),
            ),
            # Stage N7 (ADR-0244) Boot 2: persisted PIE + DT_NEEDED, live ASLR PIE load-bias divergence, LD_LIBRARY_PATH, AT_SECURE, and maps isolation
            (
                "/usr/libexec/osfull/dynapp && ldd -v /usr/libexec/osfull/hello | awk '/type=PIE relro=yes/{p=1} /\\/lib\\/ld\\.so => \\/lib\\/ld\\.so/{l=1} END{print \"PIE2=\" p l}'",
                ("DYN_OK=29 1", "PIE2=11"),
            ),
            (
                'P1=$(/lib/ld.so --list /usr/libexec/osfull/dynapp | awk \'/\\[pie\\]/{print $NF}\'); P2=$(/lib/ld.so --list /usr/libexec/osfull/dynapp | awk \'/\\[pie\\]/{print $NF}\'); [ -n "$P1" ] && [ "$P1" != "$P2" ] && echo PIE2_ASLR_OK',
                ("PIE2_ASLR_OK",),
            ),
            (
                "cp /usr/libexec/osfull/dynapp_norp /tmp/norp && chmod 0755 /tmp/norp && { /tmp/norp 2>/dev/null || echo NORP2_MISS_OK; } && LD_LIBRARY_PATH=/usr/libexec/osfull /tmp/norp && /lib/ld.so --library-path /usr/libexec/osfull /tmp/norp",
                ("NORP2_MISS_OK", "DYN_OK=29 1", "DYN_OK=29 1"),
            ),
            (
                "chmod 4755 /tmp/norp && su alice -c 'LD_LIBRARY_PATH=/usr/libexec/osfull /tmp/norp 2>/dev/null || echo ATSEC2_OK' && rm /tmp/norp",
                ("ATSEC2_OK",),
            ),
            (
                "/lib/ld.so --verify /usr/libexec/osfull/dynapp && readelf -d /usr/libexec/osfull/libmid.so | grep -q 'RUNPATH.*\\[\\$ORIGIN\\]' && ls /proc/sys/kernel | grep -q randomize_va_space && echo LDSO2_VFY_OK",
                ("LDSO2_VFY_OK",),
            ),
            (
                "echo 1 > /proc/sys/kernel/randomize_va_space && cat /proc/sys/kernel/randomize_va_space && echo 2 > /proc/sys/kernel/randomize_va_space",
                ("1",),
            ),
            (
                "{ /bin/echo 9 2>/dev/null >/proc/sys/kernel/randomize_va_space || echo ASLR2_BAD_OK; } && cat /proc/sys/kernel/randomize_va_space",
                ("ASLR2_BAD_OK", "2"),
            ),
            (
                "su alice -c 'cat /proc/self/maps >/dev/null && { cat /proc/1/maps 2>/dev/null || echo MAPS2_ISO_OK; } && { echo 0 2>/dev/null >/proc/sys/kernel/randomize_va_space || echo ASLR2_PRM_OK; }'",
                ("MAPS2_ISO_OK", "ASLR2_PRM_OK"),
            ),
            # Stage N8 (ADR-0245) Boot 2: persisted /etc/sudoers, auth.log audit trail, NO_NEW_PRIVS, /persist/sbdemo, and /bin/sandbox
            (
                "visudo -c && grep -q 'COMMAND=/bin/id' /var/log/auth.log && su alice -c 'sudo -n /bin/id -u' && echo SUDO2_OK",
                ("/etc/sudoers: parsed OK", "0", "SUDO2_OK"),
            ),
            (
                'su alice -c \'visudo -c 2>/dev/null || echo VSP2_OK\' && { printf "bad syntax\\n" > /tmp/bs2 && chmod 0440 /tmp/bs2 && visudo -c -f /tmp/bs2 2>/dev/null || echo VSBAD2_OK; } && rm -f /tmp/bs2',
                ("VSP2_OK", "VSBAD2_OK"),
            ),
            (
                "{ cp /etc/sudoers /tmp/ws2 && chmod 0644 /tmp/ws2 && visudo -c -f /tmp/ws2 2>/dev/null || echo VSW2_OK; } && rm -f /tmp/ws2",
                ("VSW2_OK",),
            ),
            (
                'su alice -c \'sudo -n /bin/cat /etc/shadow 2>/dev/null || echo SUDO2_NPW_DENY\' && su alice -c \'printf "secret2\\n" | LD_LIBRARY_PATH=/tmp sudo /bin/sh -c "echo \\$SUDO_USER:\\${LD_LIBRARY_PATH:-CLEAN}:\\$(id -u)"\'',
                ("SUDO2_NPW_DENY", "alice:CLEAN:0"),
            ),
            (
                'su alice -c \'printf "w1\\nw2\\nw3\\n" | sudo /bin/echo NO 2>/dev/null || echo SUDO2_BPW_OK\' && su alice -c \'printf "secret2\\n" | sudo -l | grep -q NOPASSWD && echo SUDO2_LST_OK\'',
                ("SUDO2_BPW_OK", "SUDO2_LST_OK"),
            ),
            (
                "sudo -u alice /bin/id -un && su alice -c 'sandbox -N -- /bin/sudo -n /bin/id 2>/dev/null || echo NNP2_SUDO_OK'",
                ("alice", "NNP2_SUDO_OK"),
            ),
            (
                'sandbox -p "stdio" -- /bin/echo SB2_STDIO_OK && sh -c \'sandbox -p "stdio" -- /bin/cat /etc/passwd 2>/dev/null; echo "SB2_KILL=$?"\' 2>/dev/null',
                ("SB2_STDIO_OK", "SB2_KILL=159"),
            ),
            (
                'sandbox -e -p "stdio" -- /bin/cat /etc/passwd 2>/dev/null; echo "SB2_ERR=$?"',
                ("SB2_ERR=1",),
            ),
            (
                "ln -s /etc/sudoers /tmp/sbesc2 && sandbox -u /tmp:rwc -u /persist:r -- /bin/cat /persist/out.txt && { sandbox -u /tmp:rwc -- /bin/cat /etc/sudoers 2>/dev/null || echo UV2_DENY_OK; }",
                ("ALPHA PERSISTED", "UV2_DENY_OK"),
            ),
            (
                "{ sandbox -u /tmp:rwc -- /bin/cat /tmp/../etc/sudoers 2>/dev/null || echo UV2_DOT_OK; } && { sandbox -u /tmp:rwc -- /bin/cat /tmp/sbesc2 2>/dev/null || echo UV2_SYM_OK; } && rm -f /tmp/sbesc2 /tmp/syslog",
                ("UV2_DOT_OK", "UV2_SYM_OK"),
            ),
            (
                "sandbox -u /tmp:rwc -u /persist:r -- /bin/touch /tmp/sb2_w && rm -f /tmp/sb2_w && { sandbox -u /persist:r -- /bin/touch /persist/ro_fail 2>/dev/null || echo UV2_RO_OK; }",
                ("UV2_RO_OK",),
            ),
            (
                'echo TMP2_VAL > /tmp/sb2_tmp && sandbox -e -p "stdio tmppath" -- /bin/cat /tmp/sb2_tmp && rm -f /tmp/sb2_tmp && { sandbox -e -p "stdio tmppath" -- /bin/cat /persist/out.txt 2>/dev/null || echo TMP2_DENY_OK; }',
                ("TMP2_VAL", "TMP2_DENY_OK"),
            ),
            (
                'sandbox -N -p "stdio rpath" -u /proc:r -- /bin/cat /proc/self/status | awk \'/^NoNewPrivs:\\t1$/{n=1} /^Sandbox:.*pledge=.*unveil=/{s=1} END{print "SB_PROC2=" n s}\'',
                ("SB_PROC2=11",),
            ),
            (
                '/usr/libexec/osfull/sbdemo && sh -c \'/usr/libexec/osfull/sbdemo kill 2>/dev/null; echo "SBD2_KILL=$?"\' 2>/dev/null',
                ("SBDEMO_OK=1", "SBD2_KILL=159"),
            ),
            # Stage N9 (ADR-0246) Boot 2: persisted /etc/wireguard/wg0.conf, Noise_IKpsk2, IPv4/IPv6/UDP/TCP/HTTP, anti-replay/CKR, wg set/remove/flush
            (
                "grep -q '^wg0 DOWN ' /proc/net/wg && wg setconf wg0 /etc/wireguard/wg0.conf && ifconfig wg0 | grep -q POINTOPOINT && route -n | grep -q '10\\.200\\.0\\.0.*wg0' && echo WG_UP2_OK",
                ("WG_UP2_OK",),
            ),
            (
                'ping -q -c 1 10.200.0.1 | grep -q "1 received" && httpget http://10.200.0.1/hello && echo "wg-v6-tcp" | nc -6 -w 5 fd10:200::1 8081',
                ("hello from micros", "WG-V6-TCP"),
            ),
            (
                'echo "wg-v4-2" | nc -u -w 3 10.200.0.1 7777 && echo "wg-v6-u" | nc -6 -u -w 3 fd10:200::1 7778 && ping -q -6 -c 1 fd10:200::1 | grep -q "1 received" && echo WG2_V6_OK',
                ("udp4:wg-v4-2", "udp6:wg-v6-u", "WG2_V6_OK"),
            ),
            (
                'echo "sec2" | nc -u -w 3 10.200.0.1 7779 && awk \'/wg0 UP.*handshakes=[1-9].*replay_drops=[1-9].*ckr_drops=[1-9]/{o=1} /peer .*psk=yes session=up/{p=1} END{print "WG_SEC2=" o p}\' /proc/net/wg',
                ("wg-sec-ok", "WG_SEC2=11"),
            ),
            (
                "wg set wg0 peer 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08= persistent-keepalive 25 && wg show wg0 | grep -q 'every 25 seconds' && wg genpsk | awk 'length($0)==44{print \"WG_PSK2_OK\"}'",
                ("WG_PSK2_OK",),
            ),
            (
                "fwctl enable && fwctl add out drop ipv4 icmp iface wg0 && { ping -q -c 1 -W 300 10.200.0.1 >/dev/null 2>&1 || echo WG_FW2_OK; } && fwctl flush && fwctl disable && echo WG_FW2_CLN",
                ("WG_FW2_OK", "WG_FW2_CLN"),
            ),
            (
                "su alice -c 'cat /etc/wireguard/wg0.conf 2>/dev/null || echo WG_CONF_PRM2_OK' && su alice -c 'wg flush wg0 2>/dev/null || echo WG_FL_PRM2_OK'",
                ("WG_CONF_PRM2_OK", "WG_FL_PRM2_OK"),
            ),
            (
                "wg set wg0 peer 3p7bfXt9wbTTW2HC7OQ1Nz+DQ8hbeGdNrfx+FG+IK08= remove && grep -q 'peers=0 ' /proc/net/wg && wg flush wg0 && grep -q '^wg0 DOWN .*pub=none ' /proc/net/wg && ls /proc/net/wg >/dev/null && echo WG_FL2_OK",
                ("WG_FL2_OK",),
            ),
            (
                "wg show wg0 | grep -q 'state: DOWN' && echo WG_SH2_OK",
                ("WG_SH2_OK",),
            ),
            # Stage N10 (ADR-0247) Boot 2: Persisted /persist/swapfile, swapon without mkswap, >8 MiB overcommit, Clock+mlock+fork, swapoff -a, OOM SIGKILL
            (
                'swapon /persist/swapfile && swapon -s | grep -q "/persist/swapfile.*2048.*-2" && free | grep -q "Swap:.*2048" && echo SWP2_ON_OK',
                ("SWP2_ON_OK",),
            ),
            (
                "{ rm /persist/swapfile 2>/dev/null || echo SWP2_PIN_OK; } && su alice -c 'swapon /persist/swapfile 2>/dev/null || echo SWP2_PERM_OK' && su alice -c 'swapoff /persist/swapfile 2>/dev/null || echo SWP2_OFFP_OK'",
                ("SWP2_PIN_OK", "SWP2_PERM_OK", "SWP2_OFFP_OK"),
            ),
            (
                "echo 2048 > /proc/sys/vm/reclaim_limit && /usr/libexec/osfull/swapdemo over && echo 24 > /proc/sys/vm/reclaim_limit && /usr/libexec/osfull/swapdemo cmf && echo 0 > /proc/sys/vm/reclaim_limit",
                ("OVER_OK=2176", "CMF_OK=32"),
            ),
            (
                'awk \'/^pswpin [1-9]/{i=1} /^pswpout [1-9]/{o=1} /^pgscan_clock [1-9]/{c=1} /^pgrefault_minor [1-9]/{m=1} END{print "SWP2_STAT=" i o c m}\' /proc/vmstat && cat /proc/sys/vm/reclaim_limit',
                ("SWP2_STAT=1111", "0"),
            ),
            (
                'swapoff -a && free | grep -q "Swap:.*0.*0.*0" && sh -c \'/usr/libexec/osfull/swapdemo oom; echo "SWP2_OOM=$?"\' 2>/dev/null && grep -q "^oom_kill [1-9]" /proc/vmstat && echo SWP2_OOM_OK',
                ("SWP2_OOM=137", "SWP2_OOM_OK"),
            ),
            (
                "swapon /persist/swapfile && swapon -s | grep -q /persist/swapfile && swapoff /persist/swapfile && echo SWP2_CYC_OK",
                ("SWP2_CYC_OK",),
            ),
            # Stage N11 (ADR-0248) Boot 2: Persisted /persist/cgdemo + full container & cgroup lifecycle
            (
                "hostname && unshare -u --hostname box2u sh -c 'hostname; uname -n; cat /proc/sys/kernel/hostname' && hostname && cat /proc/sys/kernel/hostname",
                ("micros", "box2u", "box2u", "box2u", "micros", "micros"),
            ),
            (
                "su alice -c 'hostname bad 2>/dev/null || echo HN2_PERM' && su alice -c 'unshare -u true 2>/dev/null || echo UNSH2_PERM' && su alice -c 'cgctl create bad 2>/dev/null || echo CG2_PERM'",
                ("HN2_PERM", "UNSH2_PERM", "CG2_PERM"),
            ),
            (
                "unshare -pf sh -c 'echo CPID2=$$; readlink /proc/self; grep -q \"pid:\\[1\\]\" /proc/self/ns && ps > /tmp/cps2 && grep -c RUN /tmp/cps2 && rm /tmp/cps2'",
                ("CPID2=1", "2", "2"),
            ),
            (
                "unshare -pf sh -c 'sleep 30 & echo PID1_SP2' && echo PID1_CAS2_OK",
                ("PID1_SP2", "PID1_CAS2_OK"),
            ),
            (
                "mkdir -p /tmp/cpriv2 && unshare -m sh -c 'mount -t tmpfs priv /tmp/cpriv2 && echo secret2 > /tmp/cpriv2/f && grep -q /tmp/cpriv2 /proc/mounts && cat /tmp/cpriv2/f'",
                ("secret2",),
            ),
            (
                "! test -f /tmp/cpriv2/f && ! grep -q /tmp/cpriv2 /proc/mounts && rmdir /tmp/cpriv2 && echo MNT2_CLN_OK",
                ("MNT2_CLN_OK",),
            ),
            (
                "cgctl create c2 && cgctl set c2 pids.max 2 && cgctl set c2 cpu.weight 200 && cgctl list | grep -q 'c2.*0.*2.*200' && grep -q 'c2' /proc/cgroups && echo CG2_CR_OK",
                ("CG2_CR_OK",),
            ),
            (
                'cgctl run c2 /usr/libexec/osfull/cgdemo pids && cgctl set c2 memory.max 64k && sh -c \'cgctl run c2 /usr/libexec/osfull/cgdemo oom; echo "CG2_OOM=$?"\' 2>/dev/null && cgctl stat c2 | grep -q "c2.*64.*1.*200" && echo CG2_OOM_OK',
                ("CG_PIDS_OK", "CG2_OOM=137", "CG2_OOM_OK"),
            ),
            (
                "cgctl set c2 memory.max max && cgctl set c2 pids.max 1 && unshare -pf --cgroup c2 /bin/true && echo CG2_P1_OK",
                ("CG2_P1_OK",),
            ),
            (
                "cgctl set c2 pids.max max && unshare -mupf --hostname box2 --cgroup c2 sh -c 'hostname; cat /proc/self/cgroup; echo P=$$' && /usr/libexec/osfull/cgdemo setns && hostname && cgctl delete c2 && echo CONT2_DONE",
                ("box2", "0::/c2", "P=1", "SETNS_OK", "micros", "CONT2_DONE"),
            ),
            # Stage N12 (ADR-0249) Boot 2: SMP smpdemo, 4-hart parallel pinning + BKL-free fast paths, /bin/taskset hex/list/pid, and /proc/lockstat
            (
                "/usr/libexec/osfull/smpdemo pin && /usr/libexec/osfull/smpdemo mt && taskset -c 3 /usr/libexec/osfull/smpdemo cpu && taskset -c 0,2 /bin/sh -c '/usr/libexec/osfull/smpdemo mask'",
                ("PIN_OK", "MT_AFF_OK", "CPU=3", "MASK=0x5"),
            ),
            (
                "taskset -p 1 && taskset -pc 1 && su alice -c 'taskset -pc 0 1 >/dev/null 2>&1 || echo TS2_PERM_OK'",
                ("pid 1's current affinity mask: f", "pid 1's current affinity list: 0-3", "TS2_PERM_OK"),
            ),
            (
                'sh -c \'sleep 30 & P=$!; taskset -pc 1 $P >/dev/null && taskset -pc $P | grep -q "list: 1" && kill $P && wait && echo TS2_PID_OK\' 2>/dev/null',
                ("TS2_PID_OK",),
            ),
            (
                "taskset 0x6 /usr/libexec/osfull/smpdemo mask",
                ("MASK=0x6",),
            ),
            (
                "awk '/^kernel\\t0\\t0\\t/{k=1}/^objects\\t1\\t[1-9]/{o=1}/^mm\\t2\\t[1-9]/{m=1}/^grant\\t3\\t[1-9]/{g=1}/^irq\\t3\\t[1-9]/{q=1}/^futex\\t4\\t[1-9]/{f=1}/^ipc\\t4\\t[1-9]/{i=1}END{print \"LS2A=\"k o m g q f i}' /proc/lockstat",
                ("LS2A=1111111",),
            ),
            (
                "awk '/^perf\\t6\\t[1-9]/{p=1}/^(rq0|rq3)\\t5\\t[1-9]/{r++}/^bkl_bypass_(syscalls|timers|futex_wakes|grants|ipc) [1-9]/{b++}/^affinity_migrations [1-9]/{a=1}/^order_violations 0$/{v=1}END{print \"LS2B=\"p r b a v}' /proc/lockstat",
                ("LS2B=12511",),
            ),
            # Stage N13 (ADR-0250) Boot 2: Cold-reboot keyslot-1 unlock, killed slot-0 rejection, persisted encrypted MFS mount, and live 1-bit ciphertext tamper EIO detection
            (
                "echo alpha-pass > /tmp/k1 && echo beta-pass > /tmp/k2 && echo K2_OK",
                ("K2_OK",),
            ),
            (
                "/usr/libexec/osfull/blkdemo && losetup /dev/loop0 /persist/vault.img && test -b /dev/loop0 && su alice -c 'cryptsetup luksOpen -d /tmp/k2 /dev/loop0 vault 2>/dev/null || echo CR2_PRM_OK'",
                ("FREE_LOOP=0", "CR2_PRM_OK"),
            ),
            (
                "{ cryptsetup luksOpen -d /tmp/k1 /dev/loop0 vault 2>/dev/null || echo CR2_K0_OK; } && cryptsetup luksOpen -d /tmp/k2 /dev/loop0 vault && test -b /dev/mapper/vault && echo CR2_OPN_OK",
                ("CR2_K0_OK", "CR2_OPN_OK"),
            ),
            (
                "fsck.mfs -n -q /dev/mapper/vault && mount -t mfs -o ro /dev/mapper/vault /mnt && cat /mnt/secrets/flag.txt && { touch /mnt/nope 2>/dev/null || echo CR2_RO_OK; }",
                ("MCRYPT1_PERSIST_42", "CR2_RO_OK"),
            ),
            (
                "umount /mnt && cryptsetup luksClose vault && losetup -d /dev/loop0 && echo CR2_PST_OK",
                ("CR2_PST_OK",),
            ),
            (
                "cp /persist/vault.img /tmp/tamper.img && losetup /dev/loop0 /tmp/tamper.img && cryptsetup luksOpen -d /tmp/k2 /dev/loop0 tvault && echo CR2_T1",
                ("CR2_T1",),
            ),
            (
                "dd if=/dev/mapper/tvault bs=4096 count=1 >/dev/null 2>&1 && /usr/libexec/osfull/blkdemo tamper /tmp/tamper.img && { dd if=/dev/mapper/tvault bs=4096 count=1 >/dev/null 2>&1 || echo TAMPER_EIO_OK; }",
                ("TAMPER_EIO_OK",),
            ),
            (
                "cryptsetup status tvault | grep -q 'auth_failures: 1' && grep -q 'tvault.*active.*chacha20-poly1305' /proc/blk && echo CR2_AF_OK",
                ("CR2_AF_OK",),
            ),
            (
                "cryptsetup luksClose tvault && losetup -d /dev/loop0 && rm -f /tmp/tamper.img /tmp/k1 /tmp/k2 && test ! -e /dev/loop0 && test ! -e /dev/mapper/tvault && echo CR2_TMP_OK",
                ("CR2_TMP_OK",),
            ),
            (
                "losetup -f && cryptsetup luksDump /persist/vault.img | grep -q 'Key Slot 0:     DISABLED' && grep -q '^#kind' /proc/blk && echo N13_B2_OK",
                ("/dev/loop0", "N13_B2_OK"),
            ),
            # Stage N14 (ADR-0251) Boot 2: Cold-reboot verification of persisted /persist/ct_net.sh, isolated netns, veth IPv4/IPv6, SNAT, DNAT, and baseline cleanup
            (
                "test -x /persist/ct_net.sh && ip link show >/dev/null && echo N14_B2_START",
                ("N14_B2_START",),
            ),
            (
                "httpd -p 8080 -d /persist -q -P /tmp/h0.pid & while [ ! -f /tmp/h0.pid ]; do :; done && echo N14_H0_OK",
                ("N14_H0_OK",),
            ),
            (
                "unshare -n /persist/ct_net.sh & while [ ! -f /tmp/h1.pid ]; do :; done && echo N14_DUAL8080",
                ("N14_DUAL8080",),
            ),
            (
                "ip link add veth0 type veth peer name eth0 netns 1 && ip addr add 10.201.1.1/24 dev veth0 && ip addr add fd01:1::1/64 dev veth0 && ip link set veth0 up && echo GO > /tmp/c1.go",
                (),
            ),
            (
                "while [ ! -f /tmp/c1.rdy ]; do :; done && ip netns list | grep -q 'peer=eth0 peer_ns=1' && ip addr show | grep -q '10\\.201\\.1\\.1/24' && echo N14_VETH_OK",
                ("N14_VETH_OK",),
            ),
            (
                "ip netns exec 1 ip addr show | grep -q '10\\.201\\.1\\.2/24' && nsenter -n=1 fwctl status | grep -q 'in=allow' && nsenter -n=1 wg show wg0 | grep -q 'state: DOWN' && echo N14_NSE_OK",
                ("N14_NSE_OK",),
            ),
            (
                "getconf _POSIX_VERSION | grep -q 202405 && getconf _XOPEN_SHM | grep -q 1 && echo GC_CONS_OK",
                ("GC_CONS_OK",),
            ),
            (
                "ping -q -c 1 10.201.1.2 | grep -q '1 received' && ping -q -6 -c 1 fd01:1::2 | grep -q '1 received' && httpget http://10.201.1.2:8080/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                'ip nat forward on && ip nat masq on && ip nat dnat add tcp 18080 10.201.1.2:8080 && echo "PROBE_HTTP 18080" | nc -w 10 10.0.2.2 8082',
                ("EXT_HTTP_OK",),
            ),
            (
                "echo SNAT > /tmp/c1.snat && while [ ! -f /tmp/c1.done ]; do :; done && cat /tmp/c1.out",
                ("CT-SNAT", "hello from micros", "C1_PRM_OK"),
            ),
            (
                'ip nat show | awk \'/ip_forward=1 masquerade=1.*snat_pkts=[1-9].*dnat_pkts=[1-9]/{o=1} /dnat 1 .*ext_port=18080/{d=1} END{print "N14_NAT=" o d}\'',
                ("N14_NAT=11",),
            ),
            (
                "su alice -c 'unshare -n true 2>/dev/null || echo N14_UPRM' && su alice -c 'ip nat masq off 2>/dev/null || echo N14_NPRM'",
                ("N14_UPRM", "N14_NPRM"),
            ),
            (
                "echo STOP > /tmp/c1.stop && read H0 < /tmp/h0.pid && kill $H0 && wait && ip nat flush && ip nat masq off && ip nat forward off && echo N14_STOP_OK",
                ("N14_STOP_OK",),
            ),
            (
                "! grep -q 'ns id=1' /proc/net/netns && ! grep -q veth0 /proc/net/dev && rm -f /tmp/h0.pid /tmp/h1.pid /tmp/c1.* && echo N14_B2_OK",
                ("N14_B2_OK",),
            ),
            # Stage N15 (ADR-0254) Boot 2: Cold-reboot verification of live RS core-service reincarnation (NET & SCHED), DS rotation, and VFS reconnect
            (
                "awk '/^service net state=running .*instance=1 restarts=0\\/4$/{n=1} /^service sched state=running .*instance=1 restarts=0\\/4$/{s=1} END{print \"N15_REG=\" n s}' /proc/services",
                ("N15_REG=11",),
            ),
            (
                "{ /sbin/service down net 2>/dev/null || echo N15_NDN; } && { /sbin/service down sched 2>/dev/null || echo N15_SDN; }",
                ("N15_NDN", "N15_SDN"),
            ),
            (
                "su alice -c '{ echo crash 2>/dev/null >/proc/net/ctl || echo N15_AP1; } && { echo crash 2>/dev/null >/proc/perf/ctl || echo N15_AP2; }'",
                ("N15_AP1", "N15_AP2"),
            ),
            (
                "awk '/^service net /{print $4} /^service sched /{print $4}' /proc/services > /tmp/n15.ep && echo N15_EP0",
                ("N15_EP0",),
            ),
            (
                "httpd -p 18889 -d /persist -q -P /tmp/rs_h.pid & while [ ! -f /tmp/rs_h.pid ]; do :; done && httpget http://127.0.0.1:18889/out.txt",
                ("ALPHA PERSISTED",),
            ),
            (
                "echo crash > /proc/net/ctl && read HP < /tmp/rs_h.pid && kill $HP && wait && rm -f /tmp/rs_h.pid && echo N15_NCRASH_OK",
                ("N15_NCRASH_OK",),
            ),
            (
                "awk 'NR==FNR{a[NR]=$1;next} /^service net state=running /{o=($4!=a[1]&&$5==\"instance=2\"&&$6==\"restarts=1/4\")} END{print \"N15_N1=\" o+0}' /tmp/n15.ep /proc/services",
                ("N15_N1=1",),
            ),
            (
                'ping -q -c 1 10.0.2.2 >/dev/null && echo "after-crash" | nc 10.0.2.2 8080 && httpget http://10.0.2.2/hello',
                ("AFTER-CRASH", "hello from micros"),
            ),
            (
                "/sbin/service restart net | grep -q 'state=running .*instance=3 restarts=2/4' && ping -q -c 1 10.0.2.2 >/dev/null && ping -q -6 -c 1 fd00::2 >/dev/null && echo N15_NRST_OK",
                ("N15_NRST_OK",),
            ),
            (
                "echo crash > /proc/perf/ctl && perf stat -- /bin/true >/dev/null && grep -q '^order_violations 0$' /proc/lockstat && echo N15_SCRASH_OK",
                ("N15_SCRASH_OK",),
            ),
            (
                "awk 'NR==FNR{a[NR]=$1;next} /^sched online /{d=$3} /^service sched state=running /{o=($4!=a[2]&&$4==d&&$5==\"instance=2\"&&$6==\"restarts=1/4\")} END{print \"N15_S1=\" o+0}' /tmp/n15.ep /proc/services",
                ("N15_S1=1",),
            ),
            (
                "/sbin/service restart sched | grep -q 'state=running .*instance=3 restarts=2/4' && grep -q '^order_violations 0$' /proc/lockstat && rm -f /tmp/n15.ep && echo N15_SRST_OK",
                ("N15_SRST_OK",),
            ),
            # Stage N16 (ADR-0255) Boot 2: Cold-reboot verification of runtime sysconf, L2 bridge + FDB, per-netns FW, and IPv6 L3 forwarding
            (
                'getconf _POSIX_VERSION && getconf NPROCESSORS_ONLN && sandbox -p stdio -- /bin/getconf _POSIX_VERSION && su alice -c "getconf NPROCESSORS_ONLN" && { sandbox -e -p stdio -- /bin/free 2>/dev/null || echo N16_VM_DENY; }',
                ("202405", "4", "202405", "4", "N16_VM_DENY"),
            ),
            (
                'unshare -n sh -c "echo x >/tmp/n16_1.r; while [ ! -f /tmp/n16.stop ]; do :; done" & while [ ! -f /tmp/n16_1.r ]; do :; done && echo N16_NS1_OK',
                ("N16_NS1_OK",),
            ),
            (
                'unshare -n sh -c "echo x >/tmp/n16_2.r; while [ ! -f /tmp/n16.stop ]; do :; done" & while [ ! -f /tmp/n16_2.r ]; do :; done && echo N16_NS2_OK',
                ("N16_NS2_OK",),
            ),
            (
                "ip link add br0 type bridge && ip addr add 10.202.0.1/24 dev br0 && ip addr add fd02::1/64 dev br0 && ip link set br0 up && echo N16_BR0_OK",
                ("N16_BR0_OK",),
            ),
            (
                "ip link add veth1 type veth peer name eth0 netns 1 && ip link add veth2 type veth peer name eth0 netns 2 && ip link set veth1 master br0 up && ip link set veth2 master br0 up && echo N16_VETH_OK",
                ("N16_VETH_OK",),
            ),
            (
                'nsenter -n=1 sh -c "ip addr add 10.202.0.2/24 dev eth0 && ip addr add fd02::2/64 dev eth0 && ip link set eth0 up" && echo N16_IP1_OK',
                ("N16_IP1_OK",),
            ),
            (
                'nsenter -n=2 sh -c "ip addr add 10.202.0.3/24 dev eth0 && ip addr add fd02::3/64 dev eth0 && ip link set eth0 up" && echo N16_IP2_OK',
                ("N16_IP2_OK",),
            ),
            (
                'nsenter -n=2 httpd -p 8089 -d /etc -q -P /tmp/n16_h2.pid & while [ ! -f /tmp/n16_h2.pid ]; do :; done && nsenter -n=1 sh -c "ping -q -c 2 10.202.0.3 >/dev/null && ping -q -6 -c 2 fd02::3 >/dev/null && httpget http://10.202.0.3:8089/hostname"',
                ("micros",),
            ),
            (
                'ip bridge show | awk \'/bridge .*name=br0 .*ports=2 fdb=2 fdb_hits=[1-9]/{b=1} /fdb bridge=br0 .*port=veth[12]/{f++} END{ok=(f>=2); print "N16_FDB=" b ok}\'',
                ("N16_FDB=11",),
            ),
            (
                'nsenter -n=1 sh -c "fwctl enable && fwctl add in drop ipv4 icmp iface eth0" && { ping -q -c 1 -W 200 10.202.0.2 >/dev/null || echo N16_FW1_BLK; } && ping -q -c 1 10.202.0.3 >/dev/null && echo N16_FW_ISO',
                ("N16_FW1_BLK", "N16_FW_ISO"),
            ),
            (
                'fwctl status | grep -q "firewall: disabled" && nsenter -n=1 sh -c "{ arp -s 10.0.2.99 52:54:00:11:22:33 2>/dev/null || echo N16_ARP_PRM; } && { wg flush wg0 2>/dev/null || echo N16_WG_PRM; } && fwctl flush && fwctl disable"',
                ("N16_ARP_PRM", "N16_WG_PRM"),
            ),
            (
                "ip link set veth1 nomaster && ip link set veth2 nomaster && ip link del br0 && ip addr add fd01:1::1/64 dev veth1 && ip addr add fd01:2::1/64 dev veth2 && ip nat forward6 on && echo N16_V6R_OK",
                ("N16_V6R_OK",),
            ),
            (
                'nsenter -n=1 sh -c "ip addr add fd01:1::2/64 dev eth0 && ip -6 route add default via fd01:1::1 dev eth0" && nsenter -n=2 sh -c "ip addr add fd01:2::2/64 dev eth0 && ip -6 route add default via fd01:2::1 dev eth0" && echo N16_V6C_OK',
                ("N16_V6C_OK",),
            ),
            (
                'nsenter -n=1 sh -c "ping -q -6 -c 1 fd01:2::2 >/dev/null && ip -6 route show | grep -q \'default via fd01:1::1\'" && ip nat show | grep -q "ipv6_forward=1 v6_fwd_pkts=[1-9]" && echo N16_FWD6_OK',
                ("N16_FWD6_OK",),
            ),
            (
                'read H2 < /tmp/n16_h2.pid && kill $H2 && echo STOP > /tmp/n16.stop && wait && ip nat forward6 off && rm -f /tmp/n16* && ! grep -q "ns id=1" /proc/net/netns && ! grep -q "name=br0" /proc/net/bridge && echo N16_CLN_OK',
                ("N16_CLN_OK",),
            ),
            # Stage N18 (ADR-0257) Boot 2: Cold-reboot DWARF persistence + fresh ASLR PIE start/step/bt verification
            (
                'readelf -S /usr/libexec/osfull/m14_2 | grep -q "\\.debug_line" && readelf -wL /usr/libexec/osfull/m14_2 | grep -q "/usr/libexec/osfull/m14_2.c" && /usr/libexec/osfull/m14_2 && echo M142_B2_ELF',
                ("M14_2_RUN=80", "M142_B2_ELF"),
            ),
            (
                "mdb -b -ex start -ex step -ex step -ex step -ex bt -ex c /usr/libexec/osfull/m14_2 > /tmp/m142.out && echo M142_B2_RUN",
                ("M142_B2_RUN",),
            ),
            (
                'awk \'/<main> at \\/usr\\/libexec\\/osfull\\/m14_2\\.c:6/{a=1}/m14_2\\.c:7/{b=1}/<helper\\+.*m14_2\\.c:3/{c=1}/#1 .*<main\\+.*m14_2\\.c:7/{d=1}/M14_2_RUN=80/{e=1}/exited with status 0/{f=1}END{print "M142_B2=" a b c d e f}\' /tmp/m142.out',
                ("M142_B2=111111",),
            ),
            (
                "rm -f /tmp/m142.out && echo M142_B2_CLN",
                ("M142_B2_CLN",),
            ),
            ("/usr/libexec/osfull/m17mem", ("M17_MEM_OK=48M_64G_128G",)),
            ('fc -l | grep -q "m17mem" && echo HIST2_OK', ("HIST2_OK",)),
            ("echo H4_TWO", ("H4_TWO",)),
            ("fc -s TWO=OK echo 2>/dev/null", ("H4_OK",)),
            ("expr 6 '*' 7", ("42",)),
            ("ls /bin | wc -l | tr -d ' '", ("169",)),
            # Stage N21 (ADR-0265) Boot 2: Cold-reboot durability across live BLK & MFS crashes and clean 5-service RS registration
            (
                'awk \'/^N21_PRE_BLK$/{a=1}/^N21_POST_BLK$/{b=1}/^N21_POST_MFS$/{c=1}END{print "N21_B2=" a b c}\' /persist/n21.txt && rm -f /persist/n21.txt && echo N21_B2_OK',
                ("N21_B2=111", "N21_B2_OK"),
            ),
            (
                'awk \'/^service (blk|tty|mfs) state=running .*restarts=0\\/4$/{c++} /^service (net|sched) state=running /{n++} END{print "N21_B2_SVC=" c n}\' /proc/services',
                ("N21_B2_SVC=32",),
            ),
            PS_CHECK_STEP,
            ("exit", (PASS,)),
        )
    return commands


def build_boot_commands(boot_number, suite="all"):
    """Return the exact ordered (command, expected_lines) tuple for a boot and suite."""
    if suite not in SUITE_NAMES:
        raise ValueError(f"unknown full-OS suite: {suite!r}")
    all_steps = _all_boot_steps(boot_number)
    if suite == "all":
        return all_steps

    slices = BOOT1_DOMAIN_SLICES if boot_number == 1 else BOOT2_DOMAIN_SLICES
    selected = []
    for start, end, domain in slices:
        if domain == "common":
            if start == 0:
                selected.extend(all_steps[start:end])
                if boot_number == 1:
                    if suite == "net":
                        selected.extend(_PREAMBLE_ALICE)
                        selected.extend(_PREAMBLE_PERSIST_FILES)
                    elif suite == "toolchain":
                        selected.extend(_PREAMBLE_ALICE)
            else:
                if boot_number == 2 and suite == "net":
                    selected.append(_BOOT2_ETC_NET_STEP)
                if suite in ("net", "toolchain"):
                    selected.extend(_EPILOGUE_UMOUNT_RUN)
                selected.extend(all_steps[start:end])
        elif domain == suite:
            if boot_number == 2 and suite == "core" and start == BOOT2_ETC_STEP_INDEX and end == BOOT2_ETC_STEP_INDEX + 1:
                selected.append(_BOOT2_ETC_CORE_STEP)
            else:
                selected.extend(all_steps[start:end])
    return tuple(selected)


def run_boot(args, disk, extra_disk, share_dir, *, boot_number):
    is_boot1 = boot_number == 1
    suite = getattr(args, "suite", "all")
    probe_pass = BOOT1_PASS if is_boot1 else BOOT2_PASS
    forbid_pass = BOOT2_PASS if is_boot1 else BOOT1_PASS

    argv = build_smoke_argv(args, disk, PASS)
    argv.extend((
        "--memory", "256M",
        "--smp", "4",
        "--virtio-blk-extra", str(extra_disk),
        "--virtio-net", "peer",
        "--virtio-rng",
        "--virtio-9p", f"hostshare:{share_dir}",
        "--report-transcript",
    ))
    if suite in ("all", "core"):
        argv.extend((
            "--marker", probe_pass,
            "--forbid-marker", forbid_pass,
        ))
    commands = build_boot_commands(boot_number, suite)

    argv.extend((
        "--exact-transcript-line", "MICROS_INIT_TEST_READY pid=1",
        "--serial-input-step-trigger", "# ",
        "--serial-input-step-hex", b"PS1='micros''# '\r".hex(),
        "--exact-transcript-line", "# PS1='micros''# '",
    ))
    for command, lines in commands:
        argv.extend((
            "--serial-input-step-trigger", "micros# ",
            "--serial-input-step-hex", (command + "\r").encode("ascii").hex(),
            "--exact-transcript-line", "micros# " + command,
        ))
        for line in lines:
            argv.append(f"--exact-transcript-line={line}")
    return qemu_smoke_cli.main(argv)


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    parser.add_argument("--kernel", required=True, type=Path)
    parser.add_argument("--seed-image", required=True, type=Path)
    parser.add_argument("--suite", choices=SUITE_NAMES, default="all")
    parser.add_argument("--timeout", type=int, default=1800)
    parser.add_argument("--marker", action="append", default=[])
    args = parser.parse_args(argv)
    with tempfile.TemporaryDirectory(prefix="micros-os-full-") as directory:
        disk = Path(directory) / "os-full.img"
        extra_disk = Path(directory) / "os-full-secondary.img"
        share_dir = Path(directory) / "share9p"
        share_dir.mkdir(parents=True, exist_ok=True)
        (share_dir / "host_seed.txt").write_text("os-full-host-9p\n", encoding="utf-8")
        extra_raw = bytearray(512 * 1024)
        extra_raw[446 + 4] = 0x83
        extra_raw[446 + 8 : 446 + 12] = (64).to_bytes(4, "little")
        extra_raw[446 + 12 : 446 + 16] = (512).to_bytes(4, "little")
        extra_raw[510:512] = b"\x55\xaa"
        extra_disk.write_bytes(extra_raw)
        shutil.copyfile(args.seed_image, disk)
        for boot_number in (1, 2):
            status = run_boot(args, disk, extra_disk, share_dir, boot_number=boot_number)
            if status != 0:
                return status
            verify_host_ext2(disk, {})
            print(f"# host ext2 verification (os-full boot {boot_number}, suite={args.suite}): PASS (e2fsck -fn 0 errors)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
