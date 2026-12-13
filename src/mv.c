#include "common.h"
#include "read_retry.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <getopt.h>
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
    /* The caller has already resolved a directory destination to
       DIRECTORY/basename(SOURCE), so -T needs no special case here. */
    const char* target = destination;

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

    return status;
}

static int         interactive;
static int         no_clobber;
static int         update;
static int         verbose;
static int         backup;
static const char* backup_suffix = "~";
static const char* target_directory;
static int         no_target_directory;
static int         strip_trailing_slashes;

static int confirm(const char* path) {
    cu_puts_fd(CU_STDERR, "mv: overwrite '");
    cu_puts_fd(CU_STDERR, path);
    cu_puts_fd(CU_STDERR, "'? ");

    char   answer[8];
    size_t used = 0;

    for (;;) {
        char value;
        long got = read(CU_STDIN, &value, 1);

        if (got <= 0 || value == '\n')
            break;

        if (used + 1 < sizeof answer)
            answer[used++] = value;
    }

    answer[used] = '\0';

    return answer[0] == 'y' || answer[0] == 'Y';
}

static const char* without_trailing_slashes(const char* path, char* buffer,
                                            size_t capacity) {
    if (!strip_trailing_slashes)
        return path;

    size_t length = strlen(path);

    while (length > 1 && path[length - 1] == '/') {
        --length;
    }

    if (length >= capacity)
        return path;

    memcpy(buffer, path, length);

    buffer[length] = '\0';

    return buffer;
}

static int move_one(const char* source, const char* destination) {
    struct stat source_info;
    struct stat destination_info;

    if (lstat(source, &source_info) < 0)
        return cu_error("mv", source);

    const int destination_exists = lstat(destination, &destination_info) == 0;
    if (destination_exists) {
        struct stat source_follow;
        struct stat destination_follow;

        if (stat(source, &source_follow) == 0 &&
            stat(destination, &destination_follow) == 0 &&
            source_follow.st_dev == destination_follow.st_dev &&
            source_follow.st_ino == destination_follow.st_ino) {
            cu_puts_fd(CU_STDERR, "mv: '");
            cu_puts_fd(CU_STDERR, source);
            cu_puts_fd(CU_STDERR, "' and '");
            cu_puts_fd(CU_STDERR, destination);
            cu_puts_fd(CU_STDERR, "' are the same file\n");

            return 1;
        }

        if (no_clobber)
            return 0;

        if (update && source_info.st_mtime <= destination_info.st_mtime)
            return 0;

        if (interactive && !confirm(destination))
            return 1;

        if (backup) {
            char backup_name[PATH_MAX];

            if (snprintf(backup_name, sizeof backup_name, "%s%s", destination,
                         backup_suffix) >= (int) sizeof backup_name)
                return cu_error("mv", "path too long");

            if (rename(destination, backup_name) != 0 && errno != ENOENT)
                return cu_error("mv", destination);
        }
    }

    int status = move_file(source, destination);

    if (status == 0 && verbose) {
        cu_puts("renamed '");
        cu_puts(source);
        cu_puts("' -> '");
        cu_puts(destination);
        cu_puts("'\n");
    }

    return status;
}

/* DIRECTORY/basename(SOURCE) for a directory destination, else DESTINATION. */
static int resolve_destination(const char* source, const char* destination, char* buffer,
                               size_t capacity, int into_directory) {
    struct stat info;

    if (into_directory && stat(destination, &info) == 0 && S_ISDIR(info.st_mode)) {
        if (snprintf(buffer, capacity, "%s/%s", destination, base_name(source)) >=
            (int) capacity)
            return -1;
    }
    else if (snprintf(buffer, capacity, "%s", destination) >= (int) capacity) {
        return -1;
    }

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'b', "backup", "[=CONTROL]", "make a backup of each existing destination file"},
        {'f', "force", NULL, "do not prompt before overwriting"},
        {'i', "interactive", NULL, "prompt before overwrite"},
        {'n', "no-clobber", NULL, "do not overwrite an existing file"},
        {'S', "suffix", "SUFFIX", "override the usual backup suffix"},
        {'t', "target-directory", "DIRECTORY",
         "move all SOURCE arguments into DIRECTORY"},
        {'T', "no-target-directory", NULL, "treat DEST as a normal file"},
        {'u', "update", NULL, "move only when SOURCE is newer than the destination"},
        {'v', "verbose", NULL, "explain what is being done"},
        {'Z', "context", NULL, "(ignored; SELinux contexts do not exist here)"},
        {0, "strip-trailing-slashes", NULL,
         "remove any trailing slashes from each SOURCE"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("mv", "[OPTION]... SOURCE... DIRECTORY",
                           "Rename SOURCE to DEST, or move SOURCE(s) to DIRECTORY.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("mv", "[OPTION]... SOURCE... DIRECTORY");

    return 1;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"backup", optional_argument, NULL, 'b'},
        {"force", no_argument, NULL, 'f'},
        {"interactive", no_argument, NULL, 'i'},
        {"no-clobber", no_argument, NULL, 'n'},
        {"suffix", required_argument, NULL, 'S'},
        {"target-directory", required_argument, NULL, 't'},
        {"no-target-directory", no_argument, NULL, 'T'},
        {"update", no_argument, NULL, 'u'},
        {"verbose", no_argument, NULL, 'v'},
        {"context", optional_argument, NULL, 'Z'},
        {"strip-trailing-slashes", no_argument, NULL, 1000},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    /* Tests drive main() repeatedly in one process: start from defaults. */
    interactive            = 0;
    no_clobber             = 0;
    update                 = 0;
    verbose                = 0;
    backup                 = 0;
    backup_suffix          = "~";
    target_directory       = NULL;
    no_target_directory    = 0;
    strip_trailing_slashes = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "bfint:TuvS:Zh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "bfint:TuvS:Zh", long_options, NULL)) !=
           -1) {
        switch (option) {
        case 'b':
            backup = 1;

            break;
        case 'f':
            interactive = 0;
            no_clobber  = 0;

            break;
        case 'i':
            interactive = 1;
            no_clobber  = 0;

            break;
        case 'n':
            no_clobber  = 1;
            interactive = 0;

            break;
        case 'S':
            backup_suffix = optarg;

            break;
        case 't':
            target_directory = optarg;

            break;
        case 'T':
            no_target_directory = 1;

            break;
        case 'u':
            update = 1;

            break;
        case 'v':
            verbose = 1;

            break;
        case 'Z':
            break;
        case 1000:
            strip_trailing_slashes = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("mv");
        default:
            return usage();
        }
    }

    int operands = argc - optind;

    if (target_directory != NULL) {
        struct stat info;

        if (operands == 0 || stat(target_directory, &info) != 0 || !S_ISDIR(info.st_mode))
            return cu_error("mv", "target is not a directory");

        int status = 0;

        for (int index = optind; index < argc; ++index) {
            char buffer[PATH_MAX];

            const char* source =
                without_trailing_slashes(argv[index], buffer, sizeof buffer);

            char target[PATH_MAX];

            if (snprintf(target, sizeof target, "%s/%s", target_directory,
                         base_name(source)) >= (int) sizeof target)
                status = cu_error("mv", "path too long");
            else
                status |= move_one(source, target);
        }

        return status;
    }

    if (operands < 2) {
        if (operands == 1)
            return cu_missing_destination("mv", argv[optind]);

        return cu_missing_file_operand("mv");
    }

    if (no_target_directory) {
        if (operands != 2)
            return usage();

        char buffer[PATH_MAX];

        const char* source =
            without_trailing_slashes(argv[optind], buffer, sizeof buffer);

        return move_one(source, argv[optind + 1]);
    }

    if (operands == 2) {
        char buffer[PATH_MAX];

        const char* source =
            without_trailing_slashes(argv[optind], buffer, sizeof buffer);

        char target[PATH_MAX];

        if (resolve_destination(source, argv[optind + 1], target, sizeof target, 1) != 0)
            return cu_error("mv", "path too long");

        return move_one(source, target);
    }

    struct stat info;

    if (stat(argv[argc - 1], &info) != 0 || !S_ISDIR(info.st_mode))
        return cu_error("mv", "target is not a directory");

    int status = 0;

    for (int index = optind; index < argc - 1; ++index) {
        char buffer[PATH_MAX];

        const char* source = without_trailing_slashes(argv[index], buffer, sizeof buffer);

        char target[PATH_MAX];

        if (snprintf(target, sizeof target, "%s/%s", argv[argc - 1], base_name(source)) >=
            (int) sizeof target)
            status = cu_error("mv", "path too long");
        else
            status |= move_one(source, target);
    }

    return status;
}
