# ADR-0226: Pure-POSIX RFC 1951/1952 gzip/gunzip/zcat and Interactive /bin/sh Line Editing

- Status: Accepted
- Date: 2026-12-12
- Deciders: micros maintainers
- Related ADRs: [ADR-0165](0165-posix-shell-language-and-job-control.md), [ADR-0219](0219-scaled-mfs-v2-block-cache-and-sdk.md), [ADR-0221](0221-binary-toolchain-archives-and-shared-libraries.md), [ADR-0224](0224-network-daemons-httpd-and-rlogind.md)

## Context

With Stages A1 through H3 complete, `micros` boots a unified 11-service 4-hart
RISC-V64 microkernel OS with multi-user auth, HTTP/1.1 (`httpd`) and remote PTY
login (`rlogind`), and a self-hosting native C17 compiler (`/bin/c17`) with
IEEE-754 floating-point, `<math.h>`, `.a` archives, and `-shared -fPIC` `.so`
shared libraries.

Two day-to-day self-hosting and interactive usability capabilities remain:

1. **Standard compression utilities (`/bin/gzip`, `/bin/gunzip`, `/bin/zcat`)**:
   Archiving and transferring source tarballs (`pax | gzip`), compressed logs,
   and binary payloads requires real RFC 1951 DEFLATE compression/decompression
   and RFC 1952 `gzip` container handling with IEEE 802.3 CRC-32 verification.
2. **Interactive `/bin/sh` line editing, tab completion, and command history**:
   Both the local UART console and remote `rlogind` PTY sessions currently read
   canonical lines without cursor editing, history recall, tab completion, or
   `history`/`fc` builtins.

## Decision

1. **RFC 1951 DEFLATE + RFC 1952 `gzip` Engine and Utilities in `/bin/tutils`**:
   - Add `user/posix_tool_utils/tu_deflate.c` implementing:
     - IEEE 802.3 CRC-32;
     - Full RFC 1951 DEFLATE decompression (`BTYPE=00` stored, `BTYPE=01` fixed
       Huffman, `BTYPE=10` dynamic Huffman with canonical code-tree validation,
       overlapping LZ77 copy support, and explicit bounds/size-cap safety);
     - Real RFC 1951 DEFLATE compression using an $O(n)$ bounded hash-chain
       LZ77 match finder (32 KiB sliding window, lengths 3..258, levels `-1`
       through `-9`) and per-block automatic selection between stored, fixed
       Huffman, and canonical length-limited dynamic Huffman encodings.
   - Add `user/posix_tool_utils/tu_gzip.c` implementing RFC 1952 framing
     (`FTEXT`, `FHCRC`, `FEXTRA`, `FNAME`, `FCOMMENT`, multi-member streams,
     strict CRC-32 and ISIZE verification) and multi-call CLI applets
     `/bin/gzip`, `/bin/gunzip`, and `/bin/zcat` hardlinked to `/bin/tutils`
     (supporting `-d`, `-c`, `-k`, `-f`, `-t`, `-l`, `-q`, `-1`..`-9`, stdin/
     stdout pipes, and atomic file replacement).
   - Keep all files strictly pure-POSIX C17 with zero `micros/*.h` includes or
     target-specific `#ifdef` branches, respecting `-Wframe-larger-than=768`.

2. **Interactive `/bin/sh` Line Editing, Tab Completion, and History**:
   - Add `user/posix_sh/psh_edit.c` with an I/O-callback-driven VT100/Emacs
     line editor and command history ring (`PSH_HIST_CAP = 64`):
     - Cursor movement (Left/Right/`Ctrl-B`/`Ctrl-F`, Home/End/`Ctrl-A`/
       `Ctrl-E`), editing (`Backspace`/`DEL`, `Delete`/`ESC[3~`, `Ctrl-D`
       EOF/delete, `Ctrl-K`, `Ctrl-U`, `Ctrl-W`, `Ctrl-Y` yank, `Ctrl-L` clear,
       `Ctrl-C` line cancel);
     - Command history navigation (`Up`/`Down`/`Ctrl-P`/`Ctrl-N`) with unsaved
       draft preservation, consecutive duplicate deduplication, and optional
       `$HISTFILE` persistence;
     - `Tab` completion for commands (shell builtins + `$PATH` executables) and
       filesystem paths (longest common prefix or full match with `/` or ` `);
     - Fast-path simple append echo (single character write at end-of-line with
       no ANSI escape clutter on left-to-right typing) so existing serial and
       PTY transcripts remain clean and byte-compatible;
     - Re-query `tcgetattr(STDIN_FILENO, &orig)` on every prompt and restore
       `orig` via `TCSANOW` immediately before executing every command, falling
       back to canonical line reads when stdin is not a canonical echoing TTY
       or `TERM=dumb`. Use a bounded 128-byte chunked `read_chunk` buffer
       (`sh->tty_rx_buf`) with printable-run coalesced echo for UART/PTY IPC
       efficiency, flushing unread buffer state on `Ctrl-C`/`EINTR`/EOF/error
       and draining it in both canonical fallback and interactive `read`
       builtins (interactive line-at-a-time input leaves zero buffered bytes
       when external child processes start).
   - Add `history` (`history [N]`, `history -c`) and POSIX `fc` (`fc -l [-n]
     [-r] [first [last]]`, `fc -s [old=new] [cmd]`) builtins to
     `user/posix_sh/psh_builtins.c`.

3. **Verification**:
   - Host ASan/UBSan `posix-tool-utils` CTest: test stored/fixed/dynamic
     DEFLATE round-trips (empty, repetitive RLE, source text, binary/random,
     multi-block >64 KiB, overlapping LZ77 copies, multi-member `.gz`, optional
     RFC 1952 headers including `FHCRC`/`FEXTRA`/`FNAME`/`FCOMMENT`, real
     external gzip-formatted streams, corrupt CRC/ISIZE/truncated/invalid-tree
     rejection, and CLI flags `-d`/`-c`/`-k`/`-f`/`-t`/`-l`/`-1`..`-9` plus
     `gunzip`/`zcat`).
   - Host ASan/UBSan `posix-shell` CTest: test VT100 line editing sequences
     (insert mid-line, arrow keys, Home/End, Ctrl-A/E/K/U/W/Y/C/D, Backspace,
     Delete, history Up/Down with draft restore, Tab command/path completion,
     `history`, `fc -l`, `fc -s`, and `$HISTFILE`).
   - 4-hart two-boot QEMU `test-qemu-os-full`: verify `/bin/gzip`, `/bin/gunzip`,
     `/bin/zcat` (`pax | gzip | zcat`, file compress/test/list/decompress across
     reboots), `/bin` command count (`129`), interactive PTY line editing +
     history recall (`Up` arrow + `Ctrl-A` + `Tab`) over `rlogind`, and
     `history`/`fc` builtins.

## Consequences

- `/bin` expands from 126 to 129 commands with zero new ELF binaries (reusing
  `/bin/tutils`).
- `micros` gains interoperable RFC 1951/1952 compression and modern interactive
  shell ergonomics over both UART console and remote PTY login sessions while
  preserving 100% backward compatibility with canonical scripts and existing
  QEMU transcript tests.
