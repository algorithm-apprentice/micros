#include "user/posix_ssh/ssh_proto.h"

#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void print_keygen_usage(void)
{
    (void)fprintf(
        stderr,
        "usage: ssh-keygen [-q] [-t ed25519] [-f keyfile] [-C comment] [-N \"\"]\n"
        "       ssh-keygen -y -f keyfile\n"
        "       ssh-keygen -l -f keyfile\n"
    );
}

static __attribute__((noinline)) int keygen_show_pub(const char *keyfile)
{
    uint8_t pk[32], sk[64];
    char cm[128];

    cm[0] = '\0';
    if (!ssh_load_openssh_privkey(keyfile, pk, sk, cm, sizeof(cm), false)) {
        (void)fprintf(stderr, "ssh-keygen: failed to load private key '%s'\n", keyfile);
        return 1;
    }
    ssh_zero_mem(sk, sizeof(sk));
    uint8_t blob[SSH_ED25519_PUBBLOB_LEN];
    char b64[128];

    ssh_ed25519_encode_pubblob(pk, blob);
    (void)ssh_b64_encode(blob, sizeof(blob), b64, sizeof(b64), true);
    if (cm[0] != '\0') {
        (void)printf("ssh-ed25519 %s %s\n", b64, cm);
    } else {
        (void)printf("ssh-ed25519 %s\n", b64);
    }
    return 0;
}

static __attribute__((noinline)) int keygen_show_fp(const char *keyfile)
{
    uint8_t pk[32], sk[64];
    char cm[128];
    bool loaded = false;

    cm[0] = '\0';
    if (ssh_load_openssh_privkey(keyfile, pk, sk, cm, sizeof(cm), false)) {
        ssh_zero_mem(sk, sizeof(sk));
        loaded = true;
    } else {
        FILE *fp = fopen(keyfile, "r");

        if (fp != NULL) {
            char line[320];

            if (fgets(line, (int)sizeof(line), fp) != NULL
                && ssh_parse_openssh_pubkey_line(line, pk, cm, sizeof(cm))) {
                loaded = true;
            }
            (void)fclose(fp);
        }
    }
    if (!loaded) {
        (void)fprintf(stderr, "ssh-keygen: '%s' is not a valid Ed25519 key file\n", keyfile);
        return 1;
    }
    char fprint[64];

    ssh_ed25519_fingerprint(pk, fprint);
    (void)printf("256 %s %s (ED25519)\n", fprint, cm[0] != '\0' ? cm : "no comment");
    return 0;
}

static __attribute__((noinline)) int keygen_create(
    const char *keyfile,
    const char *comment,
    bool quiet
)
{
    char default_comment[128];

    if (comment == NULL) {
        const char *u = getenv("USER");
        char host[64];

        if (u == NULL || u[0] == '\0') u = "user";
        if (gethostname(host, sizeof(host)) != 0) {
            (void)snprintf(host, sizeof(host), "micros");
        } else {
            host[sizeof(host) - 1U] = '\0';
        }
        (void)snprintf(default_comment, sizeof(default_comment), "%s@%s", u, host);
        comment = default_comment;
    }

    const char *slash = strrchr(keyfile, '/');

    if (slash != NULL && slash > keyfile && (size_t)(slash - keyfile) < 200U) {
        char pdir[216];
        size_t dlen = (size_t)(slash - keyfile);

        memcpy(pdir, keyfile, dlen);
        pdir[dlen] = '\0';
        struct stat st;

        if (stat(pdir, &st) != 0) {
            (void)mkdir(pdir, 0700);
        }
    }

    uint8_t seed[32], pk[32], sk[64];

    if (!ssh_random_bytes(seed, sizeof(seed)) || !ssh_ed25519_keypair(pk, sk, seed)) {
        ssh_zero_mem(seed, sizeof(seed));
        (void)fprintf(stderr, "ssh-keygen: key generation failed\n");
        return 1;
    }
    ssh_zero_mem(seed, sizeof(seed));

    bool ok = ssh_write_openssh_keypair(keyfile, pk, sk, comment);

    ssh_zero_mem(sk, sizeof(sk));
    if (!ok) {
        (void)fprintf(stderr, "ssh-keygen: failed to write key '%s': %s\n", keyfile, strerror(errno));
        return 1;
    }
    if (!quiet) {
        char fprint[64];

        ssh_ed25519_fingerprint(pk, fprint);
        (void)printf("Generating public/private ed25519 key pair.\n");
        (void)printf("Your identification has been saved in %s\n", keyfile);
        (void)printf("Your public key has been saved in %s.pub\n", keyfile);
        (void)printf("The key fingerprint is:\n256 %s %s\n", fprint, comment);
    }
    return 0;
}

int ssh_cmd_keygen(int argc, char **argv)
{
    const char *ktype = "ed25519";
    const char *keyfile = NULL;
    const char *comment = NULL;
    const char *passphrase = "";
    bool quiet = false;
    bool show_pub = false;
    bool show_fp = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--") == 0) {
            if (i + 1 < argc) {
                print_keygen_usage();
                return 2;
            }
            break;
        }
        if (strcmp(argv[i], "-q") == 0) {
            quiet = true;
        } else if (strcmp(argv[i], "-y") == 0) {
            show_pub = true;
        } else if (strcmp(argv[i], "-l") == 0) {
            show_fp = true;
        } else if (strcmp(argv[i], "-t") == 0 && i + 1 < argc) {
            ktype = argv[++i];
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            keyfile = argv[++i];
        } else if (strcmp(argv[i], "-C") == 0 && i + 1 < argc) {
            comment = argv[++i];
        } else if (strcmp(argv[i], "-N") == 0 && i + 1 < argc) {
            passphrase = argv[++i];
        } else {
            print_keygen_usage();
            return 2;
        }
    }
    if (show_pub && show_fp) {
        (void)fprintf(stderr, "ssh-keygen: -y and -l are mutually exclusive\n");
        return 2;
    }

    char default_path[256];

    if (keyfile == NULL) {
        const char *home = getenv("HOME");

        if (home == NULL || home[0] == '\0') {
            struct passwd *pw = getpwuid(getuid());

            home = (pw != NULL && pw->pw_dir != NULL && pw->pw_dir[0] != '\0') ? pw->pw_dir : "/";
        }
        (void)snprintf(
            default_path, sizeof(default_path), "%s/.ssh/id_ed25519",
            strcmp(home, "/") == 0 ? "" : home
        );
        keyfile = default_path;
    }
    if (show_pub) {
        return keygen_show_pub(keyfile);
    }
    if (show_fp) {
        return keygen_show_fp(keyfile);
    }
    if (strcmp(ktype, "ed25519") != 0) {
        (void)fprintf(stderr, "ssh-keygen: unsupported key type '%s' (only ed25519)\n", ktype);
        return 1;
    }
    if (passphrase != NULL && passphrase[0] != '\0') {
        (void)fprintf(stderr, "ssh-keygen: encrypted key passphrases not supported (use -N \"\")\n");
        return 1;
    }
    return keygen_create(keyfile, comment, quiet);
}
