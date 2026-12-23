#!/usr/bin/env -S python3.15 -E -S -B
"""4-hart QEMU E2E gate for Unified VM Page Cache, Shared ELF .text, and PTRACE_POKETEXT COW (M28, ADR-0279)."""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

if __package__ in (None, ""):
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from tools.run_qemu_ext2_root import PASS, verify_host_ext2
from tools.run_qemu_userfs import SerialSession


LIBSHAREDTEXT_C = r"""
#include <stdint.h>

/* 16 KiB read-only table in .rodata (4 full 4 KiB pages) for cross-process sharing. */
const uint32_t g_shared_rodata[4096] = {
    [0] = 0x11223344U,
    [1024] = 0x55667788U,
    [2048] = 0x99aabbccU,
    [3072] = 0xddeeff00U,
    [4095] = 0x28282828U,
};

/* Place shared_text_fn inside a full page-aligned .text block (> 16 KiB total .text)
 * with guaranteed uncompressed 32-bit RV64I instructions so PTRACE_POKETEXT can
 * deterministically patch `addi a0, a0, 1` -> `addi a0, a0, 7`. */
__asm__(
    ".section .text.shared_m28,\"ax\",@progbits\n"
    ".p2align 12\n"
    ".option push\n"
    ".option norvc\n"
    ".globl shared_text_fn\n"
    ".type shared_text_fn, @function\n"
    "shared_text_fn:\n"
    "  addi a0, a0, 1\n"
    "  jalr x0, 0(ra)\n"
    ".size shared_text_fn, .-shared_text_fn\n"
    ".space 16384 - 8, 0x13\n"
    ".option pop\n"
);

extern int shared_text_fn(int x);

uint32_t shared_rodata_checksum(void)
{
    return g_shared_rodata[0]
        ^ g_shared_rodata[1024]
        ^ g_shared_rodata[2048]
        ^ g_shared_rodata[3072]
        ^ g_shared_rodata[4095];
}
"""

PROBE_C = r"""
#include <dlfcn.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static uint64_t read_proc_u64(const char *path, const char *key)
{
    char buf[4096];
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        err(1, "open %s", path);
    }
    ssize_t n = read(fd, buf, sizeof(buf) - 1U);
    (void)close(fd);
    if (n <= 0) {
        errx(1, "read %s failed", path);
    }
    buf[n] = '\0';
    const char *p = strstr(buf, key);
    if (p == NULL) {
        errx(1, "missing key '%s' in %s", key, path);
    }
    p += strlen(key);
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return strtoull(p, NULL, 10);
}

static void write_proc_str(const char *path, const char *val)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) {
        err(1, "open %s", path);
    }
    size_t len = strlen(val);
    if (write(fd, val, len) != (ssize_t)len) {
        err(1, "write %s", path);
    }
    (void)close(fd);
}

static void write_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n <= 0) {
            err(2, "write_all failed at %zu/%zu", off, len);
        }
        off += (size_t)n;
    }
}

static void read_all(int fd, void *buf, size_t len)
{
    uint8_t *p = buf;
    size_t off = 0U;

    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n <= 0) {
            errx(2, "read_all short/err at %zu/%zu (n=%ld errno=%d)", off, len, (long)n, errno);
        }
        off += (size_t)n;
    }
}

static void test_coherence_and_invalidation(void)
{
    const char *path = "/persist/pc_coh.bin";
    const size_t total = 6U * 4096U;
    uint8_t *wbuf = malloc(total);
    uint8_t *rbuf = malloc(total);
    if (wbuf == NULL || rbuf == NULL) {
        errx(2, "malloc failed");
    }
    for (size_t i = 0; i < total; ++i) {
        wbuf[i] = (uint8_t)((i * 37U + 13U) & 0xffU);
    }

    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        err(2, "open %s", path);
    }
    write_all(fd, wbuf, total);
    if (fsync(fd) != 0) {
        err(2, "fsync %s", path);
    }

    /* Drop unmapped clean cache pages -> only actively mapped ELF .text/.rodata
     * pages (sh + pcache_probe) remain resident in nr_pcache_pages! */
    write_proc_str("/proc/sys/vm/drop_caches", "3\n");
    uint64_t base_pages = read_proc_u64("/proc/vmstat", "nr_pcache_pages ");
    uint64_t base_kb = read_proc_u64("/proc/meminfo", "Cached:");
    if (base_pages == 0U || base_kb != base_pages * 4U) {
        errx(2, "expected mapped ELF .text in page cache: pages=%llu kb=%llu",
             (unsigned long long)base_pages, (unsigned long long)base_kb);
    }

    /* Cold read populates 6 pages of pc_coh.bin in VM unified page cache. */
    if (lseek(fd, 0, SEEK_SET) != 0) {
        err(2, "lseek");
    }
    read_all(fd, rbuf, total);
    if (memcmp(wbuf, rbuf, total) != 0) {
        errx(2, "cold read data mismatch");
    }
    uint64_t cached_pages = read_proc_u64("/proc/vmstat", "nr_pcache_pages ");
    uint64_t cached_kb = read_proc_u64("/proc/meminfo", "Cached:");
    if (cached_pages < base_pages + 6U || cached_kb < base_kb + 24U) {
        errx(2, "expected >=%llu cached pages (>=%llu kB), got pages=%llu kb=%llu",
             (unsigned long long)(base_pages + 6U), (unsigned long long)(base_kb + 24U),
             (unsigned long long)cached_pages, (unsigned long long)cached_kb);
    }

    /* Verify drop_caches drops the 6 unmapped clean pages back to base_pages, then re-populate! */
    write_proc_str("/proc/sys/vm/drop_caches", "3\n");
    uint64_t dropped_pages = read_proc_u64("/proc/vmstat", "nr_pcache_pages ");
    if (dropped_pages > base_pages) {
        errx(2, "drop_caches did not evict unmapped clean file pages: %llu > %llu",
             (unsigned long long)dropped_pages, (unsigned long long)base_pages);
    }
    if (lseek(fd, 0, SEEK_SET) != 0) {
        err(2, "lseek");
    }
    read_all(fd, rbuf, total);
    if (memcmp(wbuf, rbuf, total) != 0) {
        errx(2, "re-populate read data mismatch");
    }

    /* Hot read must hit unified page cache with ZERO pcache_misses! */
    uint64_t hits_before = read_proc_u64("/proc/vmstat", "pcache_hits ");
    uint64_t misses_before = read_proc_u64("/proc/vmstat", "pcache_misses ");
    memset(rbuf, 0, total);
    if (lseek(fd, 0, SEEK_SET) != 0) {
        err(2, "lseek");
    }
    read_all(fd, rbuf, total);
    if (memcmp(wbuf, rbuf, total) != 0) {
        errx(2, "hot read data mismatch");
    }
    uint64_t hits_after = read_proc_u64("/proc/vmstat", "pcache_hits ");
    uint64_t misses_after = read_proc_u64("/proc/vmstat", "pcache_misses ");
    if (hits_after < hits_before + 6U || misses_after != misses_before) {
        errx(2, "hot read did not hit cache cleanly: hits %llu->%llu misses %llu->%llu",
             (unsigned long long)hits_before, (unsigned long long)hits_after,
             (unsigned long long)misses_before, (unsigned long long)misses_after);
    }

    /* Simultaneous MAP_SHARED + MAP_PRIVATE + write()/pread() coherence + COW isolation! */
    uint64_t hits_pre_map = read_proc_u64("/proc/vmstat", "pcache_hits ");
    uint8_t *m_sh = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    uint8_t *m_pr = mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    if (m_sh == MAP_FAILED || m_pr == MAP_FAILED) {
        err(2, "mmap failed");
    }
    uint64_t hits_post_map = read_proc_u64("/proc/vmstat", "pcache_hits ");
    if (hits_post_map < hits_pre_map + 12U) {
        errx(2, "mmap(MAP_SHARED+MAP_PRIVATE) did not attach via cache: %llu->%llu",
             (unsigned long long)hits_pre_map, (unsigned long long)hits_post_map);
    }
    if (memcmp(m_sh, wbuf, total) != 0 || memcmp(m_pr, wbuf, total) != 0) {
        errx(2, "mmap initial bytes mismatch");
    }

    /* write() at offset 4096+128 -> immediately visible in MAP_SHARED & pread()! */
    const char patch1[] = "COHERENT-WRITE-M28";
    if (pwrite(fd, patch1, sizeof(patch1), 4096 + 128) != (ssize_t)sizeof(patch1)) {
        err(2, "pwrite patch1");
    }
    if (memcmp(m_sh + 4096 + 128, patch1, sizeof(patch1)) != 0) {
        errx(2, "pwrite not immediately visible in MAP_SHARED");
    }
    char check1[32] = {0};
    if (pread(fd, check1, sizeof(patch1), 4096 + 128) != (ssize_t)sizeof(patch1)
        || memcmp(check1, patch1, sizeof(patch1)) != 0) {
        errx(2, "pread after pwrite mismatch");
    }

    /* Store to MAP_SHARED at offset 8192+64 -> immediately visible via pread() (single-page & cross-page)! */
    const char patch2[] = "MMAP-SHARED-STORE!";
    memcpy(m_sh + 8192 + 64, patch2, sizeof(patch2));
    char check2[32] = {0};
    if (pread(fd, check2, sizeof(patch2), 8192 + 64) != (ssize_t)sizeof(patch2)
        || memcmp(check2, patch2, sizeof(patch2)) != 0) {
        errx(2, "MAP_SHARED store not visible in pread()");
    }
    /* Cross-page pread spanning pages 1 and 2 must also see live MAP_SHARED bytes with zero short read! */
    uint8_t xbuf[256];
    if (pread(fd, xbuf, sizeof(xbuf), 8192 - 128) != (ssize_t)sizeof(xbuf)
        || memcmp(xbuf + 128 + 64, patch2, sizeof(patch2)) != 0) {
        errx(2, "cross-page pread did not see live MAP_SHARED bytes");
    }

    /* Store to MAP_PRIVATE at offset 32 -> transparent COW split, isolated from MAP_SHARED & pread()! */
    uint8_t orig32 = m_sh[32];
    m_pr[32] = (uint8_t)(orig32 ^ 0xa5U);
    if (m_sh[32] != orig32) {
        errx(2, "MAP_PRIVATE store leaked into MAP_SHARED!");
    }
    uint8_t disk32 = 0;
    if (pread(fd, &disk32, 1, 32) != 1 || disk32 != orig32) {
        errx(2, "MAP_PRIVATE store leaked into pread()!");
    }

    /* ftruncate WHILE MAP_SHARED and MAP_PRIVATE are STILL LIVE (exercises kernel
     * VM_DYNAMIC_RELEASE_SHARED_FRAME generation>1 + do_unmap_page generation==1)! */
    uint64_t inv_before = read_proc_u64("/proc/vmstat", "pcache_invalidations ");
    if (ftruncate(fd, 5000) != 0) {
        err(2, "ftruncate while mapped");
    }
    uint64_t inv_after = read_proc_u64("/proc/vmstat", "pcache_invalidations ");
    if (inv_after <= inv_before) {
        errx(2, "ftruncate did not invalidate cached pages: %llu->%llu",
             (unsigned long long)inv_before, (unsigned long long)inv_after);
    }
    if (munmap(m_pr, total) != 0 || munmap(m_sh, total) != 0) {
        err(2, "munmap after live ftruncate");
    }
    if (close(fd) != 0) {
        err(2, "close");
    }

    /* unlink invalidates remaining cached pages cleanly. */
    inv_before = read_proc_u64("/proc/vmstat", "pcache_invalidations ");
    if (unlink(path) != 0) {
        err(2, "unlink");
    }
    inv_after = read_proc_u64("/proc/vmstat", "pcache_invalidations ");
    if (inv_after <= inv_before) {
        errx(2, "unlink did not invalidate cached pages: %llu->%llu",
             (unsigned long long)inv_before, (unsigned long long)inv_after);
    }

    free(wbuf);
    free(rbuf);
    printf("PCACHE_COHERENCE_OK hits_delta=%llu miss_delta=%llu\n",
           (unsigned long long)(hits_after - hits_before),
           (unsigned long long)(misses_after - misses_before));
}

static int run_worker(const char *mode, const char *ready_fd_s, const char *go_fd_s)
{
    int ready_fd = atoi(ready_fd_s);
    int go_fd = atoi(go_fd_s);

    void *h = dlopen("/persist/libsharedtext.so", RTLD_NOW);
    if (h == NULL) {
        errx(3, "worker dlopen failed: %s", dlerror());
    }
    typedef int (*text_fn)(int);
    typedef uint32_t (*ck_fn)(void);
    text_fn fn = (text_fn)dlsym(h, "shared_text_fn");
    ck_fn ck = (ck_fn)dlsym(h, "shared_rodata_checksum");
    if (fn == NULL || ck == NULL) {
        errx(3, "worker dlsym failed");
    }
    uint32_t expected_ck = 0x11223344U ^ 0x55667788U ^ 0x99aabbccU ^ 0xddeeff00U ^ 0x28282828U;
    if (ck() != expected_ck) {
        errx(3, "worker rodata checksum mismatch");
    }
    if (strcmp(mode, "ptrace-target") == 0) {
        uint64_t fn_addr = (uint64_t)(uintptr_t)fn;
        if (write(ready_fd, &fn_addr, sizeof(fn_addr)) != (ssize_t)sizeof(fn_addr)) {
            err(3, "write fn_addr");
        }
        if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0) {
            err(3, "PTRACE_TRACEME");
        }
        raise(SIGSTOP);
        /* Resumed after parent executed PTRACE_POKETEXT on shared_text_fn! */
        int res = fn(41);
        if (write(ready_fd, &res, sizeof(res)) != (ssize_t)sizeof(res)) {
            err(3, "write patched res");
        }
        (void)dlclose(h);
        return res == 48 ? 0 : 11;
    }

    int pre = fn(41);
    if (pre != 42) {
        errx(3, "worker pre-check expected 42 got %d", pre);
    }
    char ack = 'R';
    if (write(ready_fd, &ack, 1) != 1) {
        err(3, "worker ready write");
    }
    char go = 0;
    if (read(go_fd, &go, 1) != 1) {
        err(3, "worker go read");
    }
    int post = fn(41);
    if (ck() != expected_ck || post != 42) {
        errx(3, "worker post-check corrupted! post=%d", post);
    }
    (void)dlclose(h);
    return 0;
}

static void test_shared_elf_text_and_ptrace_cow(const char *self_path)
{
    write_proc_str("/proc/sys/vm/drop_caches", "3\n");

    int r1[2], g1[2], r2[2], g2[2];
    if (pipe(r1) != 0 || pipe(g1) != 0 || pipe(r2) != 0 || pipe(g2) != 0) {
        err(4, "pipe");
    }
    char fd_r1[16], fd_g1[16], fd_r2[16], fd_g2[16];
    snprintf(fd_r1, sizeof(fd_r1), "%d", r1[1]);
    snprintf(fd_g1, sizeof(fd_g1), "%d", g1[0]);
    snprintf(fd_r2, sizeof(fd_r2), "%d", r2[1]);
    snprintf(fd_g2, sizeof(fd_g2), "%d", g2[0]);

    /* Launch Worker A via genuine fork()+execve() so ld.so loads it independently. */
    pid_t pid_a = fork();
    if (pid_a < 0) {
        err(4, "fork A");
    }
    if (pid_a == 0) {
        (void)close(r1[0]);
        (void)close(g1[1]);
        (void)close(r2[0]);
        (void)close(r2[1]);
        (void)close(g2[0]);
        (void)close(g2[1]);
        char *av[] = {(char *)self_path, "--worker", "hold", fd_r1, fd_g1, NULL};
        execv(self_path, av);
        _exit(127);
    }
    (void)close(r1[1]);
    (void)close(g1[0]);
    char ack_a = 0;
    if (read(r1[0], &ack_a, 1) != 1 || ack_a != 'R') {
        errx(4, "worker A failed to reach ready");
    }

    uint64_t hits_after_a = read_proc_u64("/proc/vmstat", "pcache_hits ");
    uint64_t cached_after_a = read_proc_u64("/proc/vmstat", "nr_pcache_pages ");

    /* Launch Worker B via independent execve() -> loads the SAME libsharedtext.so + pcache_probe
     * from VM unified page cache (cross-process ELF .text/.rodata physical sharing!). */
    pid_t pid_b = fork();
    if (pid_b < 0) {
        err(4, "fork B");
    }
    if (pid_b == 0) {
        (void)close(r1[0]);
        (void)close(g1[1]);
        (void)close(r2[0]);
        (void)close(g2[1]);
        char *av[] = {(char *)self_path, "--worker", "ptrace-target", fd_r2, fd_g2, NULL};
        execv(self_path, av);
        _exit(127);
    }
    (void)close(r2[1]);
    (void)close(g2[0]);

    uint64_t b_fn_addr = 0U;
    if (read(r2[0], &b_fn_addr, sizeof(b_fn_addr)) != (ssize_t)sizeof(b_fn_addr) || b_fn_addr == 0U) {
        errx(4, "failed to read worker B fn_addr");
    }
    int st_b = 0;
    if (waitpid(pid_b, &st_b, 0) != pid_b || !WIFSTOPPED(st_b)) {
        errx(4, "worker B did not stop for ptrace (st=0x%x)", st_b);
    }

    uint64_t hits_after_b = read_proc_u64("/proc/vmstat", "pcache_hits ");
    if (hits_after_b < hits_after_a + 8U) {
        errx(4, "worker B did not share cached ELF .text/.rodata pages: hits %llu->%llu (cached=%llu)",
             (unsigned long long)hits_after_a, (unsigned long long)hits_after_b,
             (unsigned long long)cached_after_a);
    }

    /* Read original 64-bit word at shared_text_fn via PTRACE_PEEKTEXT:
     * low 32 bits = addi a0, a0, 1 (0x00150513), high 32 bits = ret (0x00008067). */
    errno = 0;
    long orig_word = ptrace(PTRACE_PEEKTEXT, pid_b, (void *)(uintptr_t)b_fn_addr, NULL);
    if (errno != 0) {
        err(4, "PTRACE_PEEKTEXT");
    }
    uint32_t orig_lo = (uint32_t)(uint64_t)orig_word;
    if (orig_lo != UINT32_C(0x00150513)) {
        errx(4, "unexpected shared_text_fn instruction: 0x%08x (expected 0x00150513)", orig_lo);
    }

    /* Patch instruction to `addi a0, a0, 7` (0x00750513) via PTRACE_POKETEXT ->
     * must trigger PM -> VM VM_CONTROL_COW_BREAK and isolate Worker B privately! */
    uint64_t patched_word = ((uint64_t)orig_word & UINT64_C(0xffffffff00000000)) | UINT64_C(0x00750513);
    if (ptrace(PTRACE_POKETEXT, pid_b, (void *)(uintptr_t)b_fn_addr, (void *)(uintptr_t)patched_word) != 0) {
        err(4, "PTRACE_POKETEXT failed");
    }
    errno = 0;
    long readback = ptrace(PTRACE_PEEKTEXT, pid_b, (void *)(uintptr_t)b_fn_addr, NULL);
    if (errno != 0 || (uint32_t)(uint64_t)readback != UINT32_C(0x00750513)) {
        errx(4, "PTRACE_PEEKTEXT readback mismatch: 0x%016llx", (unsigned long long)(uint64_t)readback);
    }

    if (ptrace(PTRACE_CONT, pid_b, NULL, NULL) != 0) {
        err(4, "PTRACE_CONT");
    }
    int b_res = 0;
    if (read(r2[0], &b_res, sizeof(b_res)) != (ssize_t)sizeof(b_res) || b_res != 48) {
        errx(4, "worker B patched shared_text_fn returned %d (expected 48)", b_res);
    }
    if (waitpid(pid_b, &st_b, 0) != pid_b || !WIFEXITED(st_b) || WEXITSTATUS(st_b) != 0) {
        errx(4, "worker B bad exit status: 0x%x", st_b);
    }

    /* Release Worker A -> must STILL execute unpatched `addi a0, a0, 1` -> 42! */
    char go_a = 'G';
    if (write(g1[1], &go_a, 1) != 1) {
        err(4, "write go_a");
    }
    int st_a = 0;
    if (waitpid(pid_a, &st_a, 0) != pid_a || !WIFEXITED(st_a) || WEXITSTATUS(st_a) != 0) {
        errx(4, "worker A corrupted or failed after worker B PTRACE_POKETEXT (st=0x%x)", st_a);
    }
    (void)close(r1[0]);
    (void)close(g1[1]);
    (void)close(r2[0]);
    (void)close(g2[1]);

    printf("PCACHE_SHARED_ELF_PTRACE_OK hits_b_delta=%llu cached_a=%llu b_res=%d\n",
           (unsigned long long)(hits_after_b - hits_after_a),
           (unsigned long long)cached_after_a,
           b_res);
}

static void test_swapless_clock_reclaim(void)
{
    const char *path = "/persist/pc_reclaim.bin";
    const size_t pages = 32U;
    uint8_t page[4096];

    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        err(5, "open %s", path);
    }
    for (size_t p = 0; p < pages; ++p) {
        memset(page, (int)(0x40U + p), sizeof(page));
        if (write(fd, page, sizeof(page)) != (ssize_t)sizeof(page)) {
            err(5, "write reclaim page %zu", p);
        }
    }
    (void)fsync(fd);

    /* First populate 24 unmapped clean pages in the unified page cache (reclaim_limit = 0). */
    write_proc_str("/proc/sys/vm/drop_caches", "3\n");
    uint64_t base_cached = read_proc_u64("/proc/vmstat", "nr_pcache_pages ");
    if (lseek(fd, 0, SEEK_SET) != 0) {
        err(5, "lseek");
    }
    for (size_t p = 0; p < 24U; ++p) {
        memset(page, 0, sizeof(page));
        read_all(fd, page, sizeof(page));
        uint8_t expect = (uint8_t)(0x40U + p);
        if (page[0] != expect || page[4095] != expect) {
            errx(5, "preload page %zu data mismatch", p);
        }
    }
    uint64_t pre_reclaim_cached = read_proc_u64("/proc/vmstat", "nr_pcache_pages ");
    if (pre_reclaim_cached < base_cached + 24U) {
        errx(5, "expected >=%llu cached pages before reclaim, got %llu",
             (unsigned long long)(base_cached + 24U), (unsigned long long)pre_reclaim_cached);
    }

    uint64_t reclaims_before = read_proc_u64("/proc/vmstat", "pcache_reclaims ");
    uint64_t oom_before = read_proc_u64("/proc/vmstat", "oom_kill ");

    /* Force tight dynamic block budget with NO swap active, then allocate foreground anonymous
     * memory + read remaining 8 pages -> Clock must evict clean unmapped cache pages with 0 OOM! */
    write_proc_str("/proc/sys/vm/reclaim_limit", "16\n");
    uint8_t *anon = mmap(NULL, 4U * 4096U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (anon == MAP_FAILED) {
        err(5, "mmap anon under reclaim pressure");
    }
    for (size_t i = 0; i < 4U; ++i) {
        anon[i * 4096U] = (uint8_t)(0xa0U + i);
    }
    for (size_t p = 24U; p < pages; ++p) {
        memset(page, 0, sizeof(page));
        read_all(fd, page, sizeof(page));
        uint8_t expect = (uint8_t)(0x40U + p);
        if (page[0] != expect || page[4095] != expect) {
            errx(5, "reclaim page %zu data mismatch", p);
        }
    }
    uint64_t reclaims_after = read_proc_u64("/proc/vmstat", "pcache_reclaims ");
    uint64_t oom_after = read_proc_u64("/proc/vmstat", "oom_kill ");
    write_proc_str("/proc/sys/vm/reclaim_limit", "0\n");
    (void)munmap(anon, 4U * 4096U);

    (void)close(fd);
    (void)unlink(path);

    if (reclaims_after < reclaims_before + 4U || oom_after != oom_before) {
        errx(5, "swapless Clock reclaim failed: reclaims %llu->%llu oom %llu->%llu",
             (unsigned long long)reclaims_before, (unsigned long long)reclaims_after,
             (unsigned long long)oom_before, (unsigned long long)oom_after);
    }
    printf("PCACHE_RECLAIM_OK reclaims_delta=%llu oom_delta=%llu\n",
           (unsigned long long)(reclaims_after - reclaims_before),
           (unsigned long long)(oom_after - oom_before));
}

int main(int argc, char **argv)
{
    if (argc == 5 && strcmp(argv[1], "--worker") == 0) {
        return run_worker(argv[2], argv[3], argv[4]);
    }
    test_coherence_and_invalidation();
    test_shared_elf_text_and_ptrace_cow(argv[0]);
    test_swapless_clock_reclaim();
    printf("PCACHE_GATE_ALL_OK\n");
    return 0;
}
"""


def _inject_files_ext2(disk: Path, uploads: list[tuple[Path, str, str]]) -> None:
    """Inject compiled test binaries into /persist on a temporary ext2 copy via debugfs -w."""
    cmds = []
    for host_path, guest_path, mode in uploads:
        cmds.append(f"write {host_path} {guest_path}")
        cmds.append(f"set_inode_field {guest_path} mode {mode}")
    script = "\n".join(cmds) + "\n"
    res = subprocess.run(
        ["debugfs", "-w", str(disk)],
        input=script,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        raise RuntimeError(f"debugfs inject failed ({res.returncode}): {res.stderr}")


def _run_session(
    *,
    qemu: str,
    kernel: Path,
    disk: Path,
    timeout: int,
    markers: list[str],
    commands: list[tuple[str, tuple[str, ...]]],
) -> str:
    cmd = [
        qemu,
        "-machine", "virt,aia=none",
        "-cpu", "rv64",
        "-smp", "4",
        "-m", "256M",
        "-display", "none",
        "-monitor", "none",
        "-serial", "stdio",
        "-nic", "none",
        "-bios", "default",
        "-kernel", str(kernel),
        "-no-reboot",
        "-global", "virtio-mmio.force-legacy=false",
        "-drive", f"file={disk},if=none,format=raw,id=hd0",
        "-device", "virtio-blk-device,drive=hd0",
    ]
    deadline = time.monotonic() + timeout
    proc = subprocess.Popen(
        cmd,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
    )
    sess = SerialSession(proc, deadline)
    try:
        boot_needles = (
            tuple(markers)
            + (
                "MICROS_MMU_READY mode=sv48 ",
                "MICROS_SMP_READY harts=0x0000000000000004 online=0x0000000000000004",
                "MICROS_INIT_TEST_READY pid=1",
                "# ",
            )
        )
        sess.wait_substrings(boot_needles, 0)
        sess.send_cmd("PS1='micros''# '", ())
        for line, expected in commands:
            sess.send_cmd(line, expected)
        sess.send_cmd("umount /run && echo RUN_UM_OK", ("RUN_UM_OK",))
        assert proc.stdin is not None
        proc.stdin.write(b"exit\r")
        proc.stdin.flush()
        sess.wait_substrings((PASS,), len(sess.transcript))
        proc.wait(timeout=max(5.0, deadline - time.monotonic()))
        if proc.returncode != 0:
            raise RuntimeError(f"QEMU exited with code {proc.returncode}")
        return sess.transcript.decode("utf-8", "replace")
    except Exception as exc:
        tail = sess.transcript.decode("utf-8", "replace")[-6000:]
        raise RuntimeError(f"{exc}\n--- transcript tail ---\n{tail}") from exc
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=10)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--qemu", default=os.environ.get("MICROS_QEMU", "qemu-system-riscv64"))
    ap.add_argument("--kernel", required=True, type=Path)
    ap.add_argument("--os-image", required=True, type=Path)
    ap.add_argument("--sysroot", required=True, type=Path)
    ap.add_argument("--marker", action="append", default=[])
    ap.add_argument("--timeout", type=int, default=180)
    args = ap.parse_args()

    cc = args.sysroot / "bin" / "micros-rv64-cc"
    if not cc.is_file():
        raise RuntimeError(f"missing cross-compiler wrapper: {cc}")

    with tempfile.TemporaryDirectory(prefix="micros-pagecache-") as td:
        tmp = Path(td)
        lib_c = tmp / "libsharedtext.c"
        lib_o = tmp / "libsharedtext.o"
        lib_so = tmp / "libsharedtext.so"
        probe_c = tmp / "pcache_probe.c"
        probe_o = tmp / "pcache_probe.o"
        probe_bin = tmp / "pcache_probe"

        lib_c.write_text(LIBSHAREDTEXT_C, encoding="ascii")
        probe_c.write_text(PROBE_C, encoding="ascii")

        subprocess.run(
            [str(cc), "-O2", "-Wall", "-Wextra", "-Werror", "-fPIC", "-c", str(lib_c), "-o", str(lib_o)],
            check=True,
        )
        subprocess.run(
            [str(cc), "-shared", "-Wl,-soname,libsharedtext.so", "-z", "noexecstack", str(lib_o), "-o", str(lib_so)],
            check=True,
        )
        subprocess.run(
            [str(cc), "-O2", "-Wall", "-Wextra", "-Werror", "-c", str(probe_c), "-o", str(probe_o)],
            check=True,
        )
        subprocess.run(
            [str(cc), "-z", "noexecstack", str(probe_o), "-ldl", "-o", str(probe_bin)],
            check=True,
        )

        disk = tmp / "root.ext2.img"
        shutil.copyfile(args.os_image, disk)
        _inject_files_ext2(
            disk,
            [
                (lib_so, "/persist/libsharedtext.so", "0100755"),
                (probe_bin, "/persist/pcache_probe", "0100755"),
            ],
        )

        cmds = [
            (
                "ls /proc/sys/vm | grep -q drop_caches && grep -q '^Cached:' /proc/meminfo && grep -q '^nr_pcache_pages ' /proc/vmstat && echo PROC_PCACHE_OK",
                ("PROC_PCACHE_OK",),
            ),
            (
                "/persist/pcache_probe",
                ("PCACHE_GATE_ALL_OK",),
            ),
            (
                "rm -f /persist/pcache_probe /persist/libsharedtext.so && echo CLEANUP_OK",
                ("CLEANUP_OK",),
            ),
        ]
        transcript = _run_session(
            qemu=args.qemu,
            kernel=args.kernel,
            disk=disk,
            timeout=args.timeout,
            markers=args.marker,
            commands=cmds,
        )
        m_coh = re.search(r"PCACHE_COHERENCE_OK hits_delta=(\d+) miss_delta=(\d+)", transcript)
        m_elf = re.search(r"PCACHE_SHARED_ELF_PTRACE_OK hits_b_delta=(\d+) cached_a=(\d+) b_res=(\d+)", transcript)
        m_rec = re.search(r"PCACHE_RECLAIM_OK reclaims_delta=(\d+) oom_delta=(\d+)", transcript)
        if not (m_coh and m_elf and m_rec):
            raise RuntimeError("missing structured M28 verification markers in transcript")
        if int(m_coh.group(2)) != 0 or int(m_elf.group(3)) != 48 or int(m_rec.group(2)) != 0:
            raise RuntimeError("unexpected M28 verification metric values")

        verify_host_ext2(disk, {})
        print(
            f"TAP version 13\n"
            f"1..1\n"
            f"ok 1 - 4-hart Unified VM Page Cache, Shared ELF .text, PTRACE_POKETEXT COW, and Swapless Clock Reclaim "
            f"(hits={m_coh.group(1)}, misses={m_coh.group(2)}, elf_hits={m_elf.group(1)}, "
            f"reclaims={m_rec.group(1)}, e2fsck=0)\n"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
