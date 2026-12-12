# ADR-0233: Pure-POSIX SFTP v3 (`subsystem sftp`), `/bin/sftp`, and `/bin/scp`

- Status: Accepted
- Date: 2026-12-12

## Context

[ADR-0231](0231-chacha20-csprng-and-modern-ssh2-suite.md) delivered pure-POSIX SSH-2 remote shell and command execution (`/bin/ssh`, `/bin/sshd`, `/bin/ssh-keygen`) interoperable with OpenSSH 9.6p1, and [ADR-0232](0232-pure-posix-tls13-x509-and-https.md) delivered pure-POSIX TLS 1.3 and HTTPS (`/bin/certgen`, `httpget https://`, `httpd --tls`) interoperable with OpenSSL 3.0.13. However, `micros` still lacked authenticated, encrypted file and recursive directory transfer (`sftp` and `scp`).

Modern OpenSSH (`>= 9.0`) defaults `/usr/bin/scp` to the binary **SFTP v3** (`draft-ietf-secsh-filexfer-02`) protocol over an SSH-2 `"subsystem" "sftp"` channel (RFC 4254 Section 6.5). Implementing SFTP v3 inside `/bin/sshutils` therefore provides both interactive/batch SFTP and standards-compliant SCP while interoperating directly with unmodified host OpenSSH 9.6p1 `/usr/bin/scp` and `/usr/bin/sftp`.

## Decision

1. **In-process privilege-dropped SFTP v3 subsystem in `sshd` (`user/posix_ssh/ssh_sftp_server.c`, `ssh_sshd.c`)**:
   - Extend `sshd` `"session"` channel request dispatch to accept `"subsystem"` `"sftp"` (rejecting PTY-attached subsystem requests and unknown subsystem names).
   - Spawn the SFTP worker through the existing privilege-drop path (`setgroups` + `setgid` + `setuid` + UID/GID verification + `chdir(home)` fallback) after wiping the SSH transport keys (`tx_key`/`rx_key`) from the child address space, and execute `ssh_sftp_server_run(STDIN_FILENO, STDOUT_FILENO)` directly without relying on external subsystem binaries.
   - Implement SFTP v3 (`draft-ietf-secsh-filexfer-02`) with a 32-slot generation-tagged opaque handle table (`uint32 slot || uint32 gen`), bounded packet framing (`<= 65536` bytes), and full file/directory operations: `INIT`/`VERSION`, `OPEN`, `CLOSE`, `READ` (`pread`), `WRITE` (`pwrite`/`O_APPEND`), `LSTAT`, `STAT`, `FSTAT`, `SETSTAT`, `FSETSTAT`, `OPENDIR`, `READDIR`, `REMOVE`, `MKDIR`, `RMDIR`, `REALPATH`, `RENAME` (enforcing destination non-existence per draft-02 Section 6.5), `READLINK`, and `SYMLINK`.
   - Keep `sshd` full-duplex pipe forwarding deadlock-free on small pipe buffers by draining `child_out_fd` whenever `child_in_fd` returns `EAGAIN`.

2. **Pure-POSIX `/bin/sftp` and `/bin/scp` clients (`user/posix_ssh/ssh_sftp_client.c`, `ssh_client.c`, `ssh_main.c`)**:
   - Extract shared SSH-2 client option parsing, TCP connect, `curve25519-sha256` + `ssh-ed25519` + `kex-strict` handshake, `known_hosts` MITM verification, and `publickey`/`password` authentication in `ssh_client.c` so `ssh`, `sftp`, and `scp` enforce identical transport security.
   - `/bin/sftp`: supports `-P port`, `-i keyfile`, `-b batchfile`, `-q`, `-o Opt=Val`, and commands `pwd`, `lpwd`, `cd`, `lcd`, `ls`, `stat`, `mkdir`, `rmdir`, `rm`, `rename`, `chmod`, `get`, `put`, `help`, `exit`/`quit`/`bye`.
   - `/bin/scp`: supports `-P port`, `-i keyfile`, `-r` (recursive directory upload/download), `-p` (preserve permissions), `-q`, `-o Opt=Val`, multi-source transfers into target directories, and strict filename validation rejecting `.`, `..`, empty, or `/`-containing names from remote `READDIR` responses (CVE-2019-6111 mitigation).
   - Add `/bin/sftp` and `/bin/scp` hardlinks to `/bin/sshutils` on the unified persistent MFS v2 image (expanding `/bin` from 144 to 146 entries).

## Consequences

- **Positive**:
  - Completes the pure-POSIX encrypted networking triad on `micros`: SSH-2 remote shell/exec, TLS 1.3/HTTPS + X.509v3 PKI, and SFTP v3/SCP secure file and directory transfer.
  - Interoperates bidirectionally with real OpenSSH 9.6p1 `/usr/bin/scp` (default SFTP mode) and `/usr/bin/sftp` on host and works across cold reboots in 4-hart RISC-V64 QEMU.
- **Negative**:
  - Modestly increases `/bin/sshutils` binary size on the 8 MiB MFS v2 image.
- **Verification**:
  - `posix-ssh-utils` host ASan/UBSan suite extended with SFTP v3 unit/negative tests (stale/forged handle rejection, `RENAME` existing-target rejection, privilege/permission denial, CVE-2019-6111 unsafe remote filename rejection), live `micros scp`/`sftp` -> `micros sshd` (single files, >48 KiB multi-chunk streaming, `-r` recursive directory upload/download, `-p` mode preservation, `sftp -b` batch operations), and live real OpenSSH 9.6p1 `/usr/bin/scp` and `/usr/bin/sftp` -> `micros sshd` interoperability.
  - Two-boot 4-hart QEMU `test-qemu-os-full` verifying live `scp` upload/download (including `-r` recursive directory copy), `sftp -b` batch operations over persisted SSH-2 keys, and `ls /bin | wc -l == 146`.
