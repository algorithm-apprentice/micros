#ifndef MICROS_USER_SHELL_INTERNAL_H
#define MICROS_USER_SHELL_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>

#include "micros/application_client.h"

enum micros_shell_parse_result {
    MICROS_SHELL_PARSE_EMPTY = 0,
    MICROS_SHELL_PARSE_COMMAND,
    MICROS_SHELL_PARSE_SYNTAX,
};

enum micros_shell_resolve_result {
    MICROS_SHELL_RESOLVE_OK = 0,
    MICROS_SHELL_RESOLVE_TOO_LONG,
    MICROS_SHELL_RESOLVE_ARGUMENT,
};

struct micros_shell_command {
    size_t argument_count;
    char *arguments[MICROS_SPAWN_ARGUMENT_CAPACITY];
};

bool micros_shell_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
);
enum micros_shell_parse_result micros_shell_parse_line(
    char *line,
    size_t byte_count,
    struct micros_shell_command *command
);
enum micros_shell_resolve_result micros_shell_resolve_path(
    const char *command,
    char path[MICROS_SPAWN_PATH_SIZE_MAX]
);
int micros_shell_run(
    struct micros_application_client *client
);

#endif
