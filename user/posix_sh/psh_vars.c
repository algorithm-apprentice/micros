#include "user/posix_sh/psh_runtime.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern char **environ;

static char *var_dup_str(const char *s)
{
    size_t len = strlen(s);
    char *copy = (char *)malloc(len + 1U);

    if (copy != NULL) {
        memcpy(copy, s, len + 1U);
    }
    return copy;
}

static struct psh_var *var_find(const struct psh_shell *sh, const char *name)
{
    for (size_t i = 0; i < sh->var_count; ++i) {
        if (strcmp(sh->vars[i].name, name) == 0) {
            return &sh->vars[i];
        }
    }
    return NULL;
}

static struct psh_var *var_insert_slot(struct psh_shell *sh, const char *name)
{
    if (sh->var_count == sh->var_cap) {
        size_t next_cap = sh->var_cap == 0 ? 16U : sh->var_cap * 2U;
        struct psh_var *grown = (struct psh_var *)realloc(sh->vars, next_cap * sizeof(*grown));

        if (grown == NULL) {
            return NULL;
        }
        sh->vars = grown;
        sh->var_cap = next_cap;
    }
    {
        char *ndup = var_dup_str(name);

        if (ndup == NULL) {
            return NULL;
        }
        sh->vars[sh->var_count].name = ndup;
        sh->vars[sh->var_count].value = NULL;
        sh->vars[sh->var_count].exported = false;
        sh->vars[sh->var_count].readonly = false;
        return &sh->vars[sh->var_count++];
    }
}

void psh_vars_init(struct psh_shell *sh)
{
    char cwd[PATH_MAX];

    sh->vars = NULL;
    sh->var_count = 0;
    sh->var_cap = 0;
    if (environ != NULL) {
        for (size_t i = 0; environ[i] != NULL; ++i) {
            const char *eq = strchr(environ[i], '=');

            if (eq != NULL && eq > environ[i]) {
                size_t nlen = (size_t)(eq - environ[i]);
                char *name = (char *)malloc(nlen + 1U);

                if (name != NULL) {
                    memcpy(name, environ[i], nlen);
                    name[nlen] = '\0';
                    (void)psh_var_set(sh, name, eq + 1, true);
                    free(name);
                }
            }
        }
    }
    if (psh_var_get(sh, "PATH") == NULL) {
        (void)psh_var_set(sh, "PATH", "/bin:/sbin", true);
    }
    if (psh_var_get(sh, "PS1") == NULL) {
        (void)psh_var_set(sh, "PS1", "micros$ ", false);
    }
    if (psh_var_get(sh, "HOME") == NULL) {
        (void)psh_var_set(sh, "HOME", "/", false);
    }
    if (getcwd(cwd, sizeof(cwd)) != NULL) {
        (void)psh_var_set(sh, "PWD", cwd, false);
    }
    if (psh_var_get(sh, "OPTIND") == NULL) {
        (void)psh_var_set(sh, "OPTIND", "1", false);
    }
}

void psh_vars_free(struct psh_shell *sh)
{
    for (size_t i = 0; i < sh->var_count; ++i) {
        free(sh->vars[i].name);
        free(sh->vars[i].value);
    }
    free(sh->vars);
    sh->vars = NULL;
    sh->var_count = 0;
    sh->var_cap = 0;
    for (size_t i = 0; i < sh->func_count; ++i) {
        free(sh->funcs[i].name);
        psh_node_free(sh->funcs[i].body);
    }
    free(sh->funcs);
    sh->funcs = NULL;
    sh->func_count = 0;
    sh->func_cap = 0;
    psh_alias_clear(sh);
    psh_hist_free(sh);
    psh_free_strv(sh->pos_argv, (size_t)sh->pos_argc);
    sh->pos_argv = NULL;
    sh->pos_argc = 0;
    free(sh->arg0);
    sh->arg0 = NULL;
}

const char *psh_var_get(const struct psh_shell *sh, const char *name)
{
    const struct psh_var *v = var_find(sh, name);

    return v != NULL ? v->value : NULL;
}

bool psh_var_set(struct psh_shell *sh, const char *name, const char *value, bool mark_export)
{
    struct psh_var *v;
    char *vdup;

    if (name == NULL || value == NULL || !psh_is_valid_name(name, strlen(name))) {
        return false;
    }
    v = var_find(sh, name);
    if (v != NULL && v->readonly) {
        (void)fprintf(stderr, "sh: %s: readonly variable\n", name);
        return false;
    }
    vdup = var_dup_str(value);
    if (vdup == NULL) {
        return false;
    }
    if (v == NULL) {
        v = var_insert_slot(sh, name);
        if (v == NULL) {
            free(vdup);
            return false;
        }
    } else {
        free(v->value);
    }
    v->value = vdup;
    if (mark_export) {
        v->exported = true;
    }
    if (!sh->in_getopts && strcmp(name, "OPTIND") == 0) {
        sh->getopts_char_off = 0;
        sh->getopts_last_ind = 0;
    }
    return true;
}

bool psh_var_unset(struct psh_shell *sh, const char *name)
{
    if (name == NULL || !psh_is_valid_name(name, strlen(name))) {
        (void)fprintf(stderr, "sh: unset: %s: bad variable name\n", name != NULL ? name : "");
        return false;
    }
    for (size_t i = 0; i < sh->var_count; ++i) {
        if (strcmp(sh->vars[i].name, name) == 0) {
            if (sh->vars[i].readonly) {
                (void)fprintf(stderr, "sh: unset: %s: readonly variable\n", name);
                return false;
            }
            free(sh->vars[i].name);
            free(sh->vars[i].value);
            for (size_t j = i + 1U; j < sh->var_count; ++j) {
                sh->vars[j - 1U] = sh->vars[j];
            }
            --sh->var_count;
            return true;
        }
    }
    return true;
}

bool psh_var_export(struct psh_shell *sh, const char *name)
{
    struct psh_var *v;

    if (name == NULL || !psh_is_valid_name(name, strlen(name))) {
        return false;
    }
    v = var_find(sh, name);
    if (v == NULL) {
        v = var_insert_slot(sh, name);
        if (v == NULL) {
            return false;
        }
    }
    v->exported = true;
    return true;
}

bool psh_var_is_exported(const struct psh_shell *sh, const char *name)
{
    const struct psh_var *v = var_find(sh, name);

    return v != NULL && v->exported;
}

void psh_var_restore(
    struct psh_shell *sh,
    const char *name,
    bool had_value,
    const char *old_value,
    bool was_exported
)
{
    struct psh_var *v;

    if (had_value && old_value != NULL) {
        (void)psh_var_set(sh, name, old_value, false);
        v = var_find(sh, name);
        if (v != NULL) {
            v->exported = was_exported;
        }
        return;
    }
    v = var_find(sh, name);
    if (v == NULL || v->readonly) {
        return;
    }
    if (was_exported) {
        free(v->value);
        v->value = NULL;
        v->exported = true;
    } else {
        (void)psh_var_unset(sh, name);
    }
}

bool psh_var_readonly(struct psh_shell *sh, const char *name)
{
    struct psh_var *v;

    if (name == NULL || !psh_is_valid_name(name, strlen(name))) {
        return false;
    }
    v = var_find(sh, name);
    if (v == NULL) {
        v = var_insert_slot(sh, name);
        if (v == NULL) {
            return false;
        }
    }
    v->readonly = true;
    return true;
}

bool psh_var_is_readonly(const struct psh_shell *sh, const char *name)
{
    const struct psh_var *v = var_find(sh, name);

    return v != NULL && v->readonly;
}

bool psh_func_set(struct psh_shell *sh, const char *name, const struct psh_node *body)
{
    struct psh_node *cloned;

    if (name == NULL || body == NULL || !psh_is_valid_name(name, strlen(name))) {
        return false;
    }
    cloned = psh_node_clone(body);
    if (cloned == NULL) {
        return false;
    }
    for (size_t i = 0; i < sh->func_count; ++i) {
        if (strcmp(sh->funcs[i].name, name) == 0) {
            psh_node_free(sh->funcs[i].body);
            sh->funcs[i].body = cloned;
            return true;
        }
    }
    if (sh->func_count == sh->func_cap) {
        size_t ncap = sh->func_cap == 0 ? 8U : sh->func_cap * 2U;
        struct psh_func *grown = (struct psh_func *)realloc(sh->funcs, ncap * sizeof(*grown));

        if (grown == NULL) {
            psh_node_free(cloned);
            return false;
        }
        sh->funcs = grown;
        sh->func_cap = ncap;
    }
    {
        char *ndup = var_dup_str(name);

        if (ndup == NULL) {
            psh_node_free(cloned);
            return false;
        }
        sh->funcs[sh->func_count].name = ndup;
        sh->funcs[sh->func_count].body = cloned;
        ++sh->func_count;
        return true;
    }
}

const struct psh_node *psh_func_get(const struct psh_shell *sh, const char *name)
{
    if (sh == NULL || name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sh->func_count; ++i) {
        if (strcmp(sh->funcs[i].name, name) == 0) {
            return sh->funcs[i].body;
        }
    }
    return NULL;
}

bool psh_func_unset(struct psh_shell *sh, const char *name)
{
    if (sh == NULL || name == NULL || !psh_is_valid_name(name, strlen(name))) {
        (void)fprintf(stderr, "sh: unset: %s: bad function name\n", name != NULL ? name : "");
        return false;
    }
    for (size_t i = 0; i < sh->func_count; ++i) {
        if (strcmp(sh->funcs[i].name, name) == 0) {
            free(sh->funcs[i].name);
            psh_node_free(sh->funcs[i].body);
            for (size_t j = i + 1U; j < sh->func_count; ++j) {
                sh->funcs[j - 1U] = sh->funcs[j];
            }
            --sh->func_count;
            return true;
        }
    }
    return true;
}

bool psh_alias_set(struct psh_shell *sh, const char *name, const char *value)
{
    if (sh == NULL || name == NULL || value == NULL || name[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < sh->alias_count; ++i) {
        if (strcmp(sh->aliases[i].name, name) == 0) {
            char *vdup = var_dup_str(value);

            if (vdup == NULL) {
                return false;
            }
            free(sh->aliases[i].value);
            sh->aliases[i].value = vdup;
            return true;
        }
    }
    if (sh->alias_count == sh->alias_cap) {
        size_t ncap = sh->alias_cap == 0 ? 8U : sh->alias_cap * 2U;
        struct psh_alias *grown = (struct psh_alias *)realloc(sh->aliases, ncap * sizeof(*grown));

        if (grown == NULL) {
            return false;
        }
        sh->aliases = grown;
        sh->alias_cap = ncap;
    }
    {
        char *ndup = var_dup_str(name);
        char *vdup = var_dup_str(value);

        if (ndup == NULL || vdup == NULL) {
            free(ndup);
            free(vdup);
            return false;
        }
        sh->aliases[sh->alias_count].name = ndup;
        sh->aliases[sh->alias_count].value = vdup;
        ++sh->alias_count;
        return true;
    }
}

const char *psh_alias_get(const struct psh_shell *sh, const char *name)
{
    if (sh == NULL || name == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < sh->alias_count; ++i) {
        if (strcmp(sh->aliases[i].name, name) == 0) {
            return sh->aliases[i].value;
        }
    }
    return NULL;
}

bool psh_alias_unset(struct psh_shell *sh, const char *name)
{
    if (sh == NULL || name == NULL) {
        return false;
    }
    for (size_t i = 0; i < sh->alias_count; ++i) {
        if (strcmp(sh->aliases[i].name, name) == 0) {
            free(sh->aliases[i].name);
            free(sh->aliases[i].value);
            for (size_t j = i + 1U; j < sh->alias_count; ++j) {
                sh->aliases[j - 1U] = sh->aliases[j];
            }
            --sh->alias_count;
            return true;
        }
    }
    return false;
}

void psh_alias_clear(struct psh_shell *sh)
{
    if (sh == NULL) {
        return;
    }
    for (size_t i = 0; i < sh->alias_count; ++i) {
        free(sh->aliases[i].name);
        free(sh->aliases[i].value);
    }
    free(sh->aliases);
    sh->aliases = NULL;
    sh->alias_count = 0;
    sh->alias_cap = 0;
}

static char *var_make_kv(const char *name, const char *value)
{
    size_t nlen = strlen(name);
    size_t vlen = strlen(value);
    char *kv = (char *)malloc(nlen + vlen + 2U);

    if (kv == NULL) {
        return NULL;
    }
    memcpy(kv, name, nlen);
    kv[nlen] = '=';
    memcpy(kv + nlen + 1U, value, vlen + 1U);
    return kv;
}

static bool var_env_has_name(char *const *envp, size_t count, const char *name)
{
    size_t nlen = strlen(name);

    for (size_t i = 0; i < count; ++i) {
        if (strncmp(envp[i], name, nlen) == 0 && envp[i][nlen] == '=') {
            return true;
        }
    }
    return false;
}

char **psh_vars_build_envp(
    const struct psh_shell *sh,
    char *const *extra_names,
    char *const *extra_vals,
    size_t extra_count,
    size_t max_entries
)
{
    char **envp = (char **)calloc(max_entries + 1U, sizeof(char *));
    size_t count = 0;
    const char *path_val;

    if (envp == NULL) {
        return NULL;
    }
    for (size_t i = extra_count; i > 0 && count < max_entries; --i) {
        size_t idx = i - 1U;

        if (!var_env_has_name(envp, count, extra_names[idx])) {
            char *kv = var_make_kv(extra_names[idx], extra_vals[idx]);

            if (kv == NULL) {
                psh_vars_free_envp(envp);
                return NULL;
            }
            envp[count++] = kv;
        }
    }
    path_val = psh_var_get(sh, "PATH");
    if (path_val != NULL && count < max_entries && !var_env_has_name(envp, count, "PATH")) {
        const struct psh_var *pv = var_find(sh, "PATH");

        if (pv != NULL && pv->exported) {
            char *kv = var_make_kv("PATH", path_val);

            if (kv == NULL) {
                psh_vars_free_envp(envp);
                return NULL;
            }
            envp[count++] = kv;
        }
    }
    for (size_t i = 0; i < sh->var_count && count < max_entries; ++i) {
        if (
            !sh->vars[i].exported
            || sh->vars[i].value == NULL
            || var_env_has_name(envp, count, sh->vars[i].name)
        ) {
            continue;
        }
        {
            char *kv = var_make_kv(sh->vars[i].name, sh->vars[i].value);

            if (kv == NULL) {
                psh_vars_free_envp(envp);
                return NULL;
            }
            envp[count++] = kv;
        }
    }
    envp[count] = NULL;
    return envp;
}

void psh_vars_free_envp(char **envp)
{
    if (envp == NULL) {
        return;
    }
    for (size_t i = 0; envp[i] != NULL; ++i) {
        free(envp[i]);
    }
    free(envp);
}

void psh_set_positional(struct psh_shell *sh, char *const *argv, int argc)
{
    char **next = NULL;

    if (argc > 0) {
        next = (char **)calloc((size_t)argc + 1U, sizeof(char *));
        if (next == NULL) {
            return;
        }
        for (int i = 0; i < argc; ++i) {
            next[i] = var_dup_str(argv[i]);
            if (next[i] == NULL) {
                psh_free_strv(next, (size_t)i);
                return;
            }
        }
    }
    psh_free_strv(sh->pos_argv, (size_t)sh->pos_argc);
    sh->pos_argv = next;
    sh->pos_argc = argc;
}
