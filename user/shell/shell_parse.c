#include "user/shell/shell_internal.h"

#include "user/common/text.h"

enum micros_shell_parse_result micros_shell_parse_line(
    char *line,
    size_t byte_count,
    struct micros_shell_command *command
)
{
    struct micros_shell_command candidate = {0};
    size_t index;

    if (
        line == NULL
        || command == NULL
        || byte_count == 0
        || byte_count > 256
        || line[byte_count - 1] != '\n'
    ) {
        return MICROS_SHELL_PARSE_SYNTAX;
    }
    line[byte_count - 1] = '\0';
    for (index = 0; index + 1 < byte_count; ++index) {
        uint8_t byte = (uint8_t)line[index];

        if (
            byte != '\t'
            && (byte < UINT8_C(0x20) || byte > UINT8_C(0x7e))
        ) {
            return MICROS_SHELL_PARSE_SYNTAX;
        }
    }

    index = 0;
    while (index + 1 < byte_count) {
        while (
            index + 1 < byte_count
            && (line[index] == ' ' || line[index] == '\t')
        ) {
            line[index++] = '\0';
        }
        if (index + 1 == byte_count) {
            break;
        }
        if (
            candidate.argument_count
                == MICROS_SPAWN_ARGUMENT_CAPACITY
        ) {
            return MICROS_SHELL_PARSE_SYNTAX;
        }
        candidate.arguments[candidate.argument_count++] =
            &line[index];
        while (
            index + 1 < byte_count
            && line[index] != ' '
            && line[index] != '\t'
        ) {
            ++index;
        }
    }
    if (candidate.argument_count == 0) {
        *command = candidate;
        return MICROS_SHELL_PARSE_EMPTY;
    }
    *command = candidate;
    return MICROS_SHELL_PARSE_COMMAND;
}

enum micros_shell_resolve_result micros_shell_resolve_path(
    const char *command,
    char path[MICROS_SPAWN_PATH_SIZE_MAX]
)
{
    bool slash = false;
    size_t length;
    size_t index;

    if (
        command == NULL
        || path == NULL
        || !micros_text_length(
            command,
            MICROS_SPAWN_STRING_SIZE_MAX,
            &length
        )
        || length == 0
    ) {
        return MICROS_SHELL_RESOLVE_ARGUMENT;
    }
    for (index = 0; index < length; ++index) {
        slash = slash || command[index] == '/';
    }
    if (!slash && length > 250) {
        return MICROS_SHELL_RESOLVE_TOO_LONG;
    }
    if (slash) {
        for (index = 0; index <= length; ++index) {
            path[index] = command[index];
        }
        return MICROS_SHELL_RESOLVE_OK;
    }
    path[0] = '/';
    path[1] = 'b';
    path[2] = 'i';
    path[3] = 'n';
    path[4] = '/';
    for (index = 0; index <= length; ++index) {
        path[5 + index] = command[index];
    }
    return MICROS_SHELL_RESOLVE_OK;
}
