#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE 1

#include "user/posix_tool_utils/tu_core.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/swap.h>
#include <unistd.h>

#define TU_SWAP_PAGE_SIZE 4096U
#define TU_SWAP_MAX_PAGES 16384U
#define TU_SWAP_HEADER_VER 1U
#define TU_SWAP_MAGIC "MICROSSWP1"
#define TU_SWAP_MAGIC_OFF 4086U
#define TU_SWAP_MAGIC_LEN 10U

int (*tu_swapon_fn)(const char *path, int swapflags) = swapon;
int (*tu_swapoff_fn)(const char *path) = swapoff;
const char *tu_proc_swaps_path = "/proc/swaps";

static uint64_t tu_swap_fnv1a(const uint8_t *hdr)
{
    uint64_t h = UINT64_C(0xcbf29ce484222325);

    for (size_t i = 0U; i < 16U; ++i) {
        h ^= (uint64_t)hdr[i];
        h *= UINT64_C(0x100000001b3);
    }
    for (size_t i = TU_SWAP_MAGIC_OFF; i < TU_SWAP_MAGIC_OFF + TU_SWAP_MAGIC_LEN; ++i) {
        h ^= (uint64_t)hdr[i];
        h *= UINT64_C(0x100000001b3);
    }
    return h;
}

static bool write_all_at(int fd, off_t off, const uint8_t *buf, size_t len)
{
    if (lseek(fd, off, SEEK_SET) != off) {
        return false;
    }
    size_t done = 0U;

    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (n == 0) {
            errno = EIO;
            return false;
        }
        done += (size_t)n;
    }
    return true;
}

int tu_cmd_mkswap(int argc, char **argv)
{
    const char *label = NULL;
    const char *path = NULL;
    bool force = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc && path == NULL) {
                path = argv[i + 1];
            }
            break;
        }
        if (strcmp(argv[i], "-f") == 0) {
            force = true;
        } else if (strcmp(argv[i], "-L") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "mkswap: -L requires an argument\n");
                return 1;
            }
            label = argv[++i];
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "mkswap: unknown option '%s'\n", argv[i]);
            return 1;
        } else if (path == NULL) {
            path = argv[i];
        } else {
            (void)fprintf(stderr, "mkswap: extra operand '%s'\n", argv[i]);
            return 1;
        }
    }
    (void)force;
    if (path == NULL) {
        (void)fprintf(stderr, "usage: mkswap [-f] [-L label] <file>\n");
        return 1;
    }

    int fd = open(path, O_RDWR);

    if (fd < 0) {
        (void)fprintf(stderr, "mkswap: cannot open '%s': %s\n", path, strerror(errno));
        return 1;
    }
    struct stat st;

    if (fstat(fd, &st) != 0) {
        (void)fprintf(stderr, "mkswap: stat '%s' failed: %s\n", path, strerror(errno));
        (void)close(fd);
        return 1;
    }
    if (!S_ISREG(st.st_mode)) {
        (void)fprintf(stderr, "mkswap: '%s' is not a regular file\n", path);
        (void)close(fd);
        return 1;
    }
    if (st.st_size < (off_t)(2U * TU_SWAP_PAGE_SIZE)) {
        (void)fprintf(
            stderr,
            "mkswap: '%s' is too small (minimum %u bytes)\n",
            path,
            2U * TU_SWAP_PAGE_SIZE
        );
        (void)close(fd);
        return 1;
    }

    uint64_t total_pages = (uint64_t)st.st_size / TU_SWAP_PAGE_SIZE;
    uint64_t usable_pages = total_pages - 1U;
    uint32_t swap_pages = usable_pages > TU_SWAP_MAX_PAGES
        ? (uint32_t)TU_SWAP_MAX_PAGES
        : (uint32_t)usable_pages;

    uint8_t *page = (uint8_t *)calloc(1U, TU_SWAP_PAGE_SIZE);

    if (page == NULL) {
        (void)fprintf(stderr, "mkswap: out of memory\n");
        (void)close(fd);
        return 1;
    }

    /* Materialize every data block 1..swap_pages so MFS has zero sparse holes. */
    for (uint32_t p = 1U; p <= swap_pages; ++p) {
        if (!write_all_at(fd, (off_t)((uint64_t)p * TU_SWAP_PAGE_SIZE), page, TU_SWAP_PAGE_SIZE)) {
            (void)fprintf(stderr, "mkswap: write data page %u failed: %s\n", p, strerror(errno));
            free(page);
            (void)close(fd);
            return 1;
        }
    }

    tu_w32(page + 0U, TU_SWAP_HEADER_VER);
    tu_w32(page + 4U, TU_SWAP_PAGE_SIZE);
    tu_w32(page + 8U, swap_pages);
    tu_w32(page + 12U, 0U);
    memcpy(page + TU_SWAP_MAGIC_OFF, TU_SWAP_MAGIC, TU_SWAP_MAGIC_LEN);
    tu_w64(page + 16U, tu_swap_fnv1a(page));
    if (label != NULL) {
        size_t llen = strlen(label);

        if (llen > 15U) {
            llen = 15U;
        }
        memcpy(page + 24U, label, llen);
    }

    if (!write_all_at(fd, 0, page, TU_SWAP_PAGE_SIZE)) {
        (void)fprintf(stderr, "mkswap: write header failed: %s\n", strerror(errno));
        free(page);
        (void)close(fd);
        return 1;
    }
    free(page);
    if (fsync(fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        (void)fprintf(stderr, "mkswap: fsync failed: %s\n", strerror(errno));
        (void)close(fd);
        return 1;
    }
    if (close(fd) != 0) {
        (void)fprintf(stderr, "mkswap: close failed: %s\n", strerror(errno));
        return 1;
    }
    (void)printf(
        "Setting up swapspace version 1, size = %u KiB (%u pages)\n",
        swap_pages * 4U,
        swap_pages
    );
    return 0;
}

static int show_proc_swaps(void)
{
    size_t sz = 0U;
    uint8_t *data = tu_read_file(tu_proc_swaps_path, &sz);

    if (data == NULL) {
        (void)fprintf(
            stderr,
            "swapon: cannot open '%s': %s\n",
            tu_proc_swaps_path,
            strerror(errno)
        );
        return 1;
    }
    if (sz > 0U) {
        (void)fwrite(data, 1U, sz, stdout);
    }
    free(data);
    return 0;
}

int tu_cmd_swapon(int argc, char **argv)
{
    int flags = 0;
    bool show = false;
    int first_path = argc;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            first_path = i + 1;
            break;
        }
        if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--show") == 0) {
            show = true;
        } else if (strcmp(argv[i], "-p") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "swapon: -p requires a priority\n");
                return 1;
            }
            char *endp = NULL;
            long prio = strtol(argv[++i], &endp, 10);

            if (endp == NULL || endp == argv[i] || *endp != '\0' || prio < 0 || prio > SWAP_FLAG_PRIO_MASK) {
                (void)fprintf(stderr, "swapon: invalid priority '%s'\n", argv[i]);
                return 1;
            }
            flags = SWAP_FLAG_PREFER | ((int)prio & SWAP_FLAG_PRIO_MASK);
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "swapon: unknown option '%s'\n", argv[i]);
            return 1;
        } else {
            first_path = i;
            break;
        }
    }

    if (show || first_path >= argc) {
        return show_proc_swaps();
    }
    int status = 0;

    for (int i = first_path; i < argc; ++i) {
        if (tu_swapon_fn(argv[i], flags) != 0) {
            (void)fprintf(stderr, "swapon: %s: %s\n", argv[i], strerror(errno));
            status = 1;
        }
    }
    return status;
}

int tu_cmd_swapoff(int argc, char **argv)
{
    bool all = false;
    int first_path = argc;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            first_path = i + 1;
            break;
        }
        if (strcmp(argv[i], "-a") == 0) {
            all = true;
        } else if (argv[i][0] == '-') {
            (void)fprintf(stderr, "swapoff: unknown option '%s'\n", argv[i]);
            return 1;
        } else {
            first_path = i;
            break;
        }
    }

    if (all) {
        size_t sz = 0U;
        uint8_t *data = tu_read_file(tu_proc_swaps_path, &sz);

        if (data == NULL) {
            (void)fprintf(
                stderr,
                "swapoff: cannot open '%s': %s\n",
                tu_proc_swaps_path,
                strerror(errno)
            );
            return 1;
        }
        int status = 0;
        char *text = (char *)malloc(sz + 1U);

        if (text == NULL) {
            free(data);
            (void)fprintf(stderr, "swapoff: out of memory\n");
            return 1;
        }
        memcpy(text, data, sz);
        text[sz] = '\0';
        free(data);
        char *p = text;
        bool header = true;

        while (*p != '\0') {
            char *nl = strchr(p, '\n');

            if (nl != NULL) {
                *nl = '\0';
            }
            if (!header && *p != '\0') {
                char *sp = p;

                while (*sp != '\0' && *sp != ' ' && *sp != '\t') {
                    ++sp;
                }
                *sp = '\0';
                if (*p != '\0' && tu_swapoff_fn(p) != 0) {
                    (void)fprintf(stderr, "swapoff: %s: %s\n", p, strerror(errno));
                    status = 1;
                }
            }
            header = false;
            if (nl == NULL) {
                break;
            }
            p = nl + 1;
        }
        free(text);
        return status;
    }

    if (first_path >= argc) {
        (void)fprintf(stderr, "usage: swapoff [-a] <file>...\n");
        return 1;
    }
    int status = 0;

    for (int i = first_path; i < argc; ++i) {
        if (tu_swapoff_fn(argv[i]) != 0) {
            (void)fprintf(stderr, "swapoff: %s: %s\n", argv[i], strerror(errno));
            status = 1;
        }
    }
    return status;
}
