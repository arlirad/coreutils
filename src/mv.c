#include "common.h"
#include "read_retry.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TEMPORARY_ATTEMPTS 100

static char* child_path(const char* parent, const char* name) {
    size_t parent_len = strlen(parent);
    size_t name_len   = strlen(name);
    int    slash      = parent_len != 0 && parent[parent_len - 1] != '/';

    char* result = malloc(parent_len + (size_t) slash + name_len + 1);
    if (result == 0)
        return 0;

    memcpy(result, parent, parent_len);

    if (slash)
        result[parent_len++] = '/';

    memcpy(result + parent_len, name, name_len + 1);

    return result;
}

static const char* base_name(const char* path) {
    const char* end = path + strlen(path);

    while (end != path && end[-1] == '/') {
        --end;
    }

    while (end != path && end[-1] != '/') {
        --end;
    }

    return end;
}

/* Stage the new entry next to the destination so rename() can replace the
   old one atomically.  The suffix is unique per process and attempt, and a
   leading dot keeps a stale file out of ordinary directory listings. */
static char* temporary_path(const char* destination, unsigned int attempt) {
    const char* name = base_name(destination);

    size_t prefix = (size_t) (name - destination);
    char   suffix[48];

    int length = snprintf(suffix, sizeof suffix, ".mv-%ld-%u", (long) getpid(), attempt);

    if (length < 0 || (size_t) length >= sizeof suffix)
        return 0;

    char* result = malloc(prefix + (size_t) length + 1);
    if (result == 0)
        return 0;

    memcpy(result, destination, prefix);
    memcpy(result + prefix, suffix, (size_t) length + 1);

    return result;
}

/* Replace the destination entry itself, as rename() does, instead of writing
   through whatever lives at that name.  A failed rename must not leave the
   staged entry behind. */
static int commit_temporary(const char* temporary, const char* destination) {
    if (rename(temporary, destination) == 0)
        return 0;

    int status = cu_error("mv", destination);

    (void) unlink(temporary);

    return status;
}

static int copy_file(const char* source, const char* destination, mode_t mode) {
    int input = open(source, O_RDONLY);
    if (input < 0)
        return cu_error("mv", source);

    char* temporary = 0;

    int output = -1;

    for (unsigned int attempt = 0; attempt < TEMPORARY_ATTEMPTS; ++attempt) {
        temporary = temporary_path(destination, attempt);
        if (temporary == 0) {
            close(input);

            return cu_error("mv", "out of memory");
        }

        output = open(temporary, O_WRONLY | O_CREAT | O_EXCL, mode);
        if (output >= 0)
            break;

        int error = errno;

        free(temporary);

        temporary = 0;

        if (error != EEXIST) {
            close(input);

            return cu_error("mv", destination);
        }
    }

    if (output < 0) {
        close(input);

        return cu_error("mv", destination);
    }

    char buffer[4096];
    int  status = 0;

    for (;;) {
        long count = cu_read_retry(input, buffer, sizeof buffer);
        if (count == 0)
            break;

        if (count < 0 || cu_write_all(output, buffer, (size_t) count) < 0) {
            status = cu_error("mv", source);

            break;
        }
    }

    /* The create above is filtered by the process umask, so the exact source
       bits (including set-id) are applied to the open descriptor afterwards. */
    if (status == 0 && fchmod(output, mode) < 0)
        status = cu_error("mv", destination);

    if (status == 0 && fsync(output) < 0)
        status = cu_error("mv", destination);

    if (cu_close(input, "mv", source) != 0)
        status = 1;

    if (cu_close(output, "mv", destination) != 0)
        status = 1;

    if (status == 0)
        status = commit_temporary(temporary, destination);
    else
        (void) unlink(temporary);

    free(temporary);

    return status;
}

static int copy_symlink(const char* source, const char* destination) {
    size_t capacity = 256;

    char* target = malloc(capacity);

    if (target == 0)
        return cu_error("mv", "out of memory");

    for (;;) {
        long count = readlink(source, target, capacity);
        if (count < 0) {
            free(target);

            return cu_error("mv", source);
        }

        if ((size_t) count < capacity) {
            target[count] = '\0';

            char* temporary = 0;

            for (unsigned int attempt = 0; attempt < TEMPORARY_ATTEMPTS; ++attempt) {
                temporary = temporary_path(destination, attempt);
                if (temporary == 0) {
                    free(target);

                    return cu_error("mv", "out of memory");
                }

                if (symlink(target, temporary) == 0)
                    break;

                int error = errno;

                free(temporary);

                temporary = 0;

                if (error != EEXIST) {
                    free(target);

                    return cu_error("mv", destination);
                }
            }

            if (temporary == 0) {
                free(target);

                return cu_error("mv", destination);
            }

            int status = commit_temporary(temporary, destination);

            free(temporary);
            free(target);

            return status;
        }

        if (capacity >= PATH_MAX) {
            free(target);

            return cu_error("mv", strerror(ENAMETOOLONG));
        }

        size_t next = capacity * 2 < PATH_MAX ? capacity * 2 : PATH_MAX;

        char* grown = realloc(target, next);

        if (grown == 0) {
            free(target);

            return cu_error("mv", "out of memory");
        }

        target   = grown;
        capacity = next;
    }
}

static int move_file(const char* source, const char* destination) {
    struct stat destination_info;

    const char* target = destination;
    char*       joined = 0;

    /* An existing directory destination means "move inside it", mirroring
       cp, rather than handing the directory itself to rename. */
    if (stat(destination, &destination_info) == 0 && S_ISDIR(destination_info.st_mode)) {
        joined = child_path(destination, base_name(source));
        if (joined == 0)
            return cu_error("mv", "out of memory");

        target = joined;
    }

    int status = 0;

    if (rename(source, target) != 0) {
        struct stat source_info;

        if (errno != EXDEV) {
            status = cu_error("mv", source);
        }
        else if (lstat(source, &source_info) < 0) {
            status = cu_error("mv", source);
        }
        else if (S_ISLNK(source_info.st_mode)) {
            status = copy_symlink(source, target);

            if (status == 0 && unlink(source) < 0)
                status = cu_error("mv", source);
        }
        else if (S_ISDIR(source_info.st_mode)) {
            /* Cross-filesystem moves cannot be atomic, and copy+unlink of a
               tree does not belong in mv; refuse instead of half-moving it. */
            status = cu_error("mv", "cannot move a directory across filesystems");
        }
        else {
            status = copy_file(source, target, source_info.st_mode & 07777);

            if (status == 0 && unlink(source) < 0)
                status = cu_error("mv", source);
        }
    }

    free(joined);

    return status;
}

int main(int argc, char** argv) {
    cu_args args;

    cu_args_init(&args, argc, argv);

    const char* source      = 0;
    const char* destination = 0;
    const char* value;

    while ((value = cu_args_next(&args)) != 0) {
        if (cu_is_help(value))
            return cu_help("mv", "SOURCE DEST",
                           "Move SOURCE to DEST, or into DEST if it is a directory.");

        if (cu_is_version(value))
            return cu_version("mv");

        if (args.options && value[0] == '-')
            return cu_error("mv", "unknown option");

        if (source == 0)
            source = value;
        else if (destination == 0)
            destination = value;
        else
            return cu_usage("mv", "SOURCE DEST");
    }

    if (source == 0 || destination == 0)
        return cu_usage("mv", "SOURCE DEST");

    return move_file(source, destination);
}
