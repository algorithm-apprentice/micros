#include "user/commands/commands_internal.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "micros/application_client.h"
#include "micros/application_runtime.h"
#include "micros/bounded_sort.h"
#include "micros/mfs.h"
#include "micros/ramfs.h"
#include "user/common/text.h"

struct ls_name {
    uint32_t length;
    uint8_t bytes[MICROS_VFS_NAME_MAX];
};

enum { LS_NAME_CAPACITY = MICROS_BOUNDED_SORT_COUNT_MAX };

_Static_assert(LS_NAME_CAPACITY >= MICROS_RAMFS_NODE_CAPACITY - 1, "ls RAMFS directory capacity");

static struct micros_application_client ls_client;
static struct ls_name ls_names[LS_NAME_CAPACITY];
static uint8_t ls_order[LS_NAME_CAPACITY];
static uint8_t ls_line[MICROS_VFS_NAME_MAX + 1];

static bool ls_startup_valid(
    int argc,
    char *argv[],
    char *envp[]
)
{
    return micros_user_command_arguments_valid(argc, argv, "ls")
        && micros_user_environment_valid(envp, "PATH=/bin")
        && micros_user_runtime_metadata_valid(false);
}

static bool ls_write_error(void)
{
    enum micros_vfs_result result;

    return micros_application_write_all(
        &ls_client,
        2,
        (const uint8_t *)"ls: error\n",
        10,
        &result
    ) == MICROS_APPLICATION_CLIENT_OK
        && result == MICROS_VFS_RESULT_OK;
}

static bool ls_mode_is_canonical(uint32_t mode)
{
    uint32_t type = mode & MICROS_RAMFS_MODE_TYPE_MASK;

    return (
        type == MICROS_RAMFS_MODE_REGULAR
        || type == MICROS_RAMFS_MODE_DIRECTORY
        || type == MICROS_VFS_MODE_SYMLINK
    ) && (
        mode
        & ~(
            MICROS_RAMFS_MODE_TYPE_MASK
            | MICROS_RAMFS_MODE_PERMISSIONS
        )
    ) == 0;
}

static bool ls_record_valid(
    const struct micros_vfs_directory_record *record
)
{
    size_t index;

    if (
        record->size != MICROS_VFS_DIRECTORY_RECORD_SIZE
        || !ls_mode_is_canonical(record->mode)
        || record->name_length == 0
        || record->name_length > MICROS_VFS_NAME_MAX
        || record->reserved0 != 0
        || record->reserved1 != 0
    ) {
        return false;
    }
    for (index = 0; index < record->name_length; ++index) {
        if (
            record->name[index] == 0
            || record->name[index] == '/'
        ) {
            return false;
        }
    }
    for (
        index = record->name_length;
        index < MICROS_VFS_NAME_MAX;
        ++index
    ) {
        if (record->name[index] != 0) {
            return false;
        }
    }
    return true;
}

static bool ls_name_is(
    const struct micros_vfs_directory_record *record,
    const char *name
)
{
    size_t length;

    return micros_text_length(
            name,
            MICROS_VFS_NAME_MAX,
            &length
        )
        && length == record->name_length
        && micros_text_bytes_equal(
            record->name,
            (const uint8_t *)name,
            length
        );
}

static void ls_store_name(
    struct ls_name *name,
    const struct micros_vfs_directory_record *record
)
{
    size_t index;

    name->length = record->name_length;
    for (index = 0; index < record->name_length; ++index) {
        name->bytes[index] = record->name[index];
    }
    for (; index < MICROS_VFS_NAME_MAX; ++index) {
        name->bytes[index] = 0;
    }
}

static int ls_compare_order(
    const void *left,
    const void *right,
    void *context
)
{
    uint8_t a = *(const uint8_t *)left;
    uint8_t b = *(const uint8_t *)right;

    (void)context;
    return micros_text_compare(
        ls_names[a].bytes,
        ls_names[a].length,
        ls_names[b].bytes,
        ls_names[b].length
    );
}

static bool ls_sort_and_check_unique(size_t count)
{
    size_t index;

    if (
        micros_bounded_sort(
            ls_order,
            count,
            sizeof(ls_order[0]),
            ls_compare_order,
            NULL
        ) != MICROS_BOUNDED_SORT_OK
    ) {
        return false;
    }
    for (index = 1; index < count; ++index) {
        const struct ls_name *previous = &ls_names[ls_order[index - 1]];
        const struct ls_name *current = &ls_names[ls_order[index]];

        if (
            previous->length == current->length
            && micros_text_bytes_equal(
                previous->bytes,
                current->bytes,
                previous->length
            )
        ) {
            return false;
        }
    }
    return true;
}

/* Keep the smallest batch of names after the last printed name. */
static bool ls_consider_name(
    const struct micros_vfs_directory_record *record,
    const struct ls_name *after,
    size_t *name_count,
    bool *more
)
{
    if (ls_name_is(record, ".") || ls_name_is(record, "..")) {
        return true;
    }
    if (after != NULL && micros_text_compare(record->name, record->name_length,
                                             after->bytes, after->length) <= 0) {
        return true;
    }
    if (*name_count < LS_NAME_CAPACITY) {
        ls_store_name(&ls_names[*name_count], record);
        ls_order[*name_count] = (uint8_t)*name_count;
        ++*name_count;
        return true;
    }

    /* Sort when the batch fills, then insert into the compact index vector. */
    if (!*more && !ls_sort_and_check_unique(*name_count)) {
        return false;
    }
    *more = true;
    size_t lower = 0;
    size_t upper = *name_count;

    while (lower < upper) {
        size_t middle = lower + (upper - lower) / 2;
        const struct ls_name *candidate = &ls_names[ls_order[middle]];
        int comparison = micros_text_compare(record->name, record->name_length,
                                             candidate->bytes, candidate->length);

        if (comparison == 0) {
            return false;
        }
        if (comparison < 0) {
            upper = middle;
        } else {
            lower = middle + 1;
        }
    }
    if (lower < *name_count) {
        uint8_t slot = ls_order[*name_count - 1];

        for (size_t index = *name_count - 1; index > lower; --index) {
            ls_order[index] = ls_order[index - 1];
        }
        ls_store_name(&ls_names[slot], record);
        ls_order[lower] = slot;
    }
    return true;
}

static int ls_collect(
    uint32_t descriptor, const struct ls_name *after, size_t *name_count, bool *more
)
{
    struct micros_application_vfs_result result;
    size_t records = 0;
    const size_t request_bytes = sizeof(ls_client.page) / MICROS_VFS_DIRECTORY_RECORD_SIZE
        * MICROS_VFS_DIRECTORY_RECORD_SIZE;

    *name_count = 0;
    *more = false;
    for (;;) {
        size_t offset;

        if (
            micros_application_getdents(
                &ls_client,
                descriptor,
                request_bytes,
                &result
            ) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return -1;
        }
        if (result.result != MICROS_VFS_RESULT_OK) {
            return 1;
        }
        if (result.count == 0) {
            return (*more || ls_sort_and_check_unique(*name_count)) ? 0 : 1;
        }
        if (result.count > request_bytes || result.count % MICROS_VFS_DIRECTORY_RECORD_SIZE != 0
            || result.count / MICROS_VFS_DIRECTORY_RECORD_SIZE > MICROS_MFS_DIRECTORY_SLOTS_MAX - records) {
            return 1;
        }
        records += result.count / MICROS_VFS_DIRECTORY_RECORD_SIZE;
        for (
            offset = 0;
            offset < result.count;
            offset += MICROS_VFS_DIRECTORY_RECORD_SIZE
        ) {
            struct micros_vfs_directory_record record;
            uint8_t *destination = (uint8_t *)&record;
            size_t byte;

            for (byte = 0; byte < sizeof(record); ++byte) {
                destination[byte] = ls_client.page[offset + byte];
            }
            if (
                !ls_record_valid(&record)
                || !ls_consider_name(&record, after, name_count, more)
            ) {
                return 1;
            }
        }
    }
}

static int ls_write_names(size_t count)
{
    enum micros_vfs_result result;
    size_t index;

    for (index = 0; index < count; ++index) {
        const struct ls_name *entry = &ls_names[ls_order[index]];
        size_t byte;

        for (byte = 0; byte < entry->length; ++byte) {
            ls_line[byte] = entry->bytes[byte];
        }
        ls_line[entry->length] = '\n';
        if (
            micros_application_write_all(
                &ls_client,
                1,
                ls_line,
                entry->length + 1,
                &result
            ) != MICROS_APPLICATION_CLIENT_OK
        ) {
            return -1;
        }
        if (result != MICROS_VFS_RESULT_OK) {
            return 1;
        }
    }
    return 0;
}

static int ls_read_batch(
    const char *path, const struct ls_name *after, size_t *name_count, bool *more
)
{
    struct micros_application_vfs_result open_result;
    struct micros_application_vfs_result close_result;
    int result;

    if (
        micros_application_open(
            &ls_client,
            path,
            MICROS_VFS_OPEN_READ | MICROS_VFS_OPEN_DIRECTORY,
            0,
            &open_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    if (open_result.result != MICROS_VFS_RESULT_OK) {
        return 1;
    }
    result = ls_collect(open_result.descriptor, after, name_count, more);
    if (
        micros_application_close(
            open_result.descriptor,
            &close_result
        ) != MICROS_APPLICATION_CLIENT_OK
    ) {
        return -1;
    }
    if (
        close_result.result != MICROS_VFS_RESULT_OK
        && result >= 0
    ) {
        result = 1;
    }
    return result;
}

int micros_ls_run(int argc, char *argv[], char *envp[])
{
    struct ls_name after = {0};
    const char *path;
    int result;
    bool more;
    size_t emitted = 0;

    if (!ls_startup_valid(argc, argv, envp)) {
        return -1;
    }
    if (argc > 2) {
        return ls_write_error() ? 1 : -1;
    }
    path = argc == 1 ? "." : argv[1];
    do {
        size_t count;

        result = ls_read_batch(path, emitted == 0 ? NULL : &after, &count, &more);
        if (result != 0) {
            break;
        }
        if (count > MICROS_MFS_DIRECTORY_SLOTS_MAX - 2 - emitted) {
            result = 1;
            break;
        }
        result = ls_write_names(count);
        if (result != 0 || !more) {
            break;
        }
        /* A full batch was printed; reopen and collect only greater names. */
        emitted += count;
        after = ls_names[ls_order[count - 1]];
    } while (emitted < MICROS_MFS_DIRECTORY_SLOTS_MAX - 2);
    if (result == 0 && more) {
        result = 1;
    }
    if (result > 0 && !ls_write_error()) {
        return -1;
    }
    return result;
}

#ifndef MICROS_USERLAND_TEST
int micros_application_main(
    int argc,
    char *argv[],
    char *envp[]
)
{
    int result = micros_ls_run(argc, argv, envp);

    if (result < 0) {
        __builtin_trap();
    }
    return result;
}
#endif
