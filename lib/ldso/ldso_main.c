#include <dlfcn.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const struct micros_dl_host_export micros_ldso_exports[];
extern const size_t micros_ldso_export_count;

static int ldso_run_cli(int argc, char **argv)
{
    struct micros_dl_exec_opts opts = {
        .target_path = NULL,
        .target_fd = -1,
        .library_path = NULL,
        .secure_mode = false,
        .list_only = false,
        .verify_only = false,
    };

    /* Fast path: VFS PT_INTERP execve/spawn invocation:
     *   ld.so --exec[-secure] <path> -- <orig_argv...>
     *   ld.so --exec-fd[-secure] <fd> -- <orig_argv...> */
    if (argc >= 4 && strcmp(argv[3], "--") == 0) {
        bool is_exec = strcmp(argv[1], "--exec") == 0;
        bool is_exec_sec = strcmp(argv[1], "--exec-secure") == 0;
        bool is_fd = strcmp(argv[1], "--exec-fd") == 0;
        bool is_fd_sec = strcmp(argv[1], "--exec-fd-secure") == 0;

        if (is_exec || is_exec_sec) {
            opts.target_path = argv[2];
            opts.secure_mode = is_exec_sec;
            setprogname(argc > 4 && argv[4] != NULL ? argv[4] : opts.target_path);
            return micros_dl_exec_pie(&opts, argc - 4, argv + 4);
        }
        if (is_fd || is_fd_sec) {
            char *endp = NULL;
            long fd;

            if (argv[2][0] < '0' || argv[2][0] > '9') {
                (void)fprintf(stderr, "ld.so: invalid --exec-fd descriptor\n");
                return 126;
            }
            fd = strtol(argv[2], &endp, 10);
            if (endp == NULL || endp == argv[2] || *endp != '\0' || fd < 0 || fd > 1024) {
                (void)fprintf(stderr, "ld.so: invalid --exec-fd descriptor\n");
                return 126;
            }
            opts.target_fd = (int)fd;
            opts.target_path = "<fd>";
            opts.secure_mode = is_fd_sec;
            setprogname(argc > 4 && argv[4] != NULL ? argv[4] : opts.target_path);
            return micros_dl_exec_pie(&opts, argc - 4, argv + 4);
        }
    }

    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "--") == 0) {
            ++i;
            break;
        }
        if (strcmp(argv[i], "--list") == 0) {
            opts.list_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--verify") == 0) {
            opts.verify_only = true;
            ++i;
            continue;
        }
        if (strcmp(argv[i], "--library-path") == 0) {
            if (i + 1 >= argc) {
                (void)fprintf(stderr, "ld.so: --library-path requires an argument\n");
                return 2;
            }
            opts.library_path = argv[i + 1];
            i += 2;
            continue;
        }
        (void)fprintf(stderr, "usage: /lib/ld.so [--library-path DIRS] [--list] [--verify] [--] <pie> [args...]\n");
        return 2;
    }
    if (i >= argc) {
        (void)fprintf(stderr, "usage: /lib/ld.so [--library-path DIRS] [--list] [--verify] [--] <pie> [args...]\n");
        return 2;
    }
    opts.target_path = argv[i];
    if (i < argc && argv[i] != NULL) {
        setprogname(argv[i]);
    }
    return micros_dl_exec_pie(&opts, argc - i, argv + i);
}

int main(int argc, char **argv)
{
    micros_dl_register_host_exports(
        micros_ldso_exports, micros_ldso_export_count
    );
    return ldso_run_cli(argc, argv);
}
