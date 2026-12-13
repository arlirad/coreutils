#include <astia/utils/mode.h>

#include "common.h"
#include "ls_mode.h"
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <string.h>

#ifndef ASTIA_CHMOD_TEST_HOOK
#define ASTIA_CHMOD_TEST_HOOK(dirfd, name, fd) \
    ((void) (dirfd), (void) (name), (void) (fd))
#endif

static int    changes_only;
static int    force_quiet;
static int    verbose_changes;
static int    exact_mode_valid;
static mode_t exact_mode;
static int    preserve_root = 1;

/* Read permission is the price of a descriptor that fchmod() accepts: the
 * libc has no O_PATH, and Linux rejects fchmod() on an O_PATH descriptor.
 * O_NONBLOCK keeps opening a FIFO from blocking the walk. */
#define CU_OPEN_FLAGS (O_RDONLY | O_CLOEXEC | O_NONBLOCK)

typedef struct {
    DIR*  directory;
    int   fd;
    char* path;
} chmod_frame;

/* -f silences the diagnostic but not the failure. */
static int report_error(const char* detail) {
    if (!force_quiet)
        cu_error("chmod", detail);

    return 1;
}

static int close_with_error(int fd, int saved_errno) {
    close(fd);

    errno = saved_errno;

    return report_error(strerror(errno));
}

static void report_mode(const char* path, mode_t before, mode_t after) {
    if (!verbose_changes && !changes_only)
        return;

    const int changed = (before & CU_PERMS) != after;

    if (!changed && !verbose_changes)
        return;

    char old_string[11];
    char new_string[11];

    cu_ls_mode_string(before, old_string);
    cu_ls_mode_string(after, new_string);

    char buffer[16];

    cu_puts_fd(CU_STDOUT, "mode of '");
    cu_puts_fd(CU_STDOUT, path);
    cu_puts_fd(CU_STDOUT, changed ? "' changed from " : "' retained as ");

    snprintf(buffer, sizeof buffer, "%04o", (unsigned) (before & CU_PERMS));
    cu_puts_fd(CU_STDOUT, buffer);
    cu_puts_fd(CU_STDOUT, " (");
    cu_puts_fd(CU_STDOUT, old_string + 1);

    if (changed) {
        cu_puts_fd(CU_STDOUT, ") to ");

        snprintf(buffer, sizeof buffer, "%04o", (unsigned) after);
        cu_puts_fd(CU_STDOUT, buffer);
        cu_puts_fd(CU_STDOUT, " (");
        cu_puts_fd(CU_STDOUT, new_string + 1);
    }

    cu_puts_fd(CU_STDOUT, ")\n");
}

/* Change the node the descriptor is bound to, never a pathname that may have
 * been replaced since the walk classified it.  The descriptor is always
 * consumed: a directory adopts it through fdopendir(), everything else is
 * closed before returning. */
static int change_descriptor(int fd, const char* display, const char* mode_text,
                             int recursive, cu_stack* frames) {
    struct stat info;

    if (fstat(fd, &info) < 0)
        return close_with_error(fd, errno);

    if (S_ISLNK(info.st_mode)) {
        close(fd);

        return 0;
    }

    mode_t mode;

    if (exact_mode_valid) {
        mode = exact_mode;
    }
    else if (cu_parse_mode(mode_text, info.st_mode & CU_PERMS, S_ISDIR(info.st_mode),
                           &mode) != 0) {
        close(fd);

        return cu_error("chmod", "invalid mode");
    }

    int status = 0;

    if (fchmod(fd, mode) < 0)
        status = report_error(strerror(errno));
    else
        report_mode(display, info.st_mode & CU_PERMS, mode);

    if (!recursive || !S_ISDIR(info.st_mode)) {
        close(fd);

        return status;
    }

    DIR* directory = fdopendir(fd);
    if (directory == 0)
        return status | close_with_error(fd, errno);

    chmod_frame frame = {directory, fd, strdup(display)};

    if (frame.path == NULL || cu_stack_push(frames, &frame) < 0) {
        free(frame.path);
        closedir(directory);

        return status | cu_error("chmod", "out of memory");
    }

    return status;
}

static int open_operand(const char* path) {
    int fd = open(path, CU_OPEN_FLAGS);

    /* The Astia VFS requires O_DIRECTORY for a directory, but the operand
     * type is not known before opening. */
    if (fd < 0 && errno == EISDIR)
        fd = open(path, CU_OPEN_FLAGS | O_DIRECTORY);

    return fd;
}

static int is_root_operand(const char* path) {
    struct stat info;

    if (lstat(path, &info) < 0 || !S_ISDIR(info.st_mode))
        return 0;

    char* resolved = realpath(path, 0);
    if (resolved == 0)
        return 0;

    int result = strcmp(resolved, "/") == 0;

    free(resolved);

    return result;
}

static int change_tree(const char* path, const char* mode_text, int recursive) {
    if (recursive && preserve_root && is_root_operand(path))
        return cu_error("chmod", "it is dangerous to operate recursively on '/'");

    cu_stack frames;

    cu_stack_init(&frames, sizeof(chmod_frame));

    int status = 0;

    int root = open_operand(path);

    if (root < 0)
        status = report_error(strerror(errno));
    else
        status = change_descriptor(root, path, mode_text, recursive, &frames);

    while (frames.count != 0) {
        chmod_frame* frame = (chmod_frame*) cu_stack_top(&frames);

        errno = 0;

        struct dirent* entry = readdir(frame->directory);

        if (entry == 0) {
            if (errno != 0)
                status |= report_error(strerror(errno));

            closedir(frame->directory);
            free(frame->path);
            cu_stack_pop(&frames);

            continue;
        }

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        struct stat pending;

        if (fstatat(frame->fd, entry->d_name, &pending, AT_SYMLINK_NOFOLLOW) < 0) {
            status |= report_error(strerror(errno));

            continue;
        }

        /* The documented policy is to leave symbolic links alone.  The
         * classification only picks the open flags; the descriptor that
         * follows decides what is actually changed. */
        if (S_ISLNK(pending.st_mode))
            continue;

        int flags = CU_OPEN_FLAGS | O_NOFOLLOW;

        if (S_ISDIR(pending.st_mode))
            flags |= O_DIRECTORY;

        int child = openat(frame->fd, entry->d_name, flags);
        if (child < 0) {
            if (errno != ELOOP)
                status |= report_error(strerror(errno));

            continue;
        }

        ASTIA_CHMOD_TEST_HOOK(frame->fd, entry->d_name, child);

        char* child_path = cu_child_path(frame->path, entry->d_name);
        if (child_path == NULL)
            status |= cu_error("chmod", "out of memory");
        else
            status |= change_descriptor(child, child_path, mode_text, recursive, &frames);

        free(child_path);
    }

    cu_stack_destroy(&frames);

    return status;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "changes", NULL, "like verbose but report only when a change is made"},
        {'f', "silent", NULL, "suppress most error messages"},
        {'v', "verbose", NULL, "output a diagnostic for every file processed"},
        {'R', "recursive", NULL, "change files and directories recursively"},
        {0, "reference", "RFILE", "use RFILE's mode instead of MODE values"},
        {0, "preserve-root", NULL, "do not traverse '/' (default)"},
        {0, "no-preserve-root", NULL, "do not treat '/' specially"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("chmod", "[OPTION]... MODE[,MODE]... FILE...",
                           "Change the mode of each FILE to MODE.", options,
                           sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("chmod", "[OPTION]... MODE[,MODE]... FILE...");

    return 1;
}

int main(int argc, char** argv) {
    int recursive = 0;

    const char* reference = NULL;
    const char* mode      = NULL;

    const char** files = malloc(sizeof(char*) * (size_t) (argc > 0 ? argc : 1));

    int file_count = 0;

    if (files == NULL)
        return cu_error("chmod", "out of memory");

    for (int index = 1; index < argc; ++index) {
        const char* value = argv[index];

        if (value[0] == '-' && value[1] != '\0' && mode == NULL) {
            if (cu_is_help(value)) {
                free(files);

                return print_help();
            }

            if (cu_is_version(value)) {
                free(files);

                return cu_tool_version("chmod");
            }

            if (strcmp(value, "--") == 0)
                continue;

            if (value[1] != '-') {
                int cluster = 1;

                for (const char* option = value + 1; *option != '\0'; ++option) {
                    if (strchr("Rcfvh", *option) == 0)
                        cluster = 0;
                }

                if (cluster) {
                    for (const char* option = value + 1; *option != '\0'; ++option) {
                        if (*option == 'R') {
                            recursive = 1;
                        }
                        else if (*option == 'c') {
                            changes_only = 1;
                        }
                        else if (*option == 'f') {
                            force_quiet = 1;
                        }
                        else if (*option == 'v') {
                            verbose_changes = 1;
                        }
                        else {
                            free(files);

                            return print_help();
                        }
                    }

                    continue;
                }
            }

            if (cu_arg_is(value, "-R", "--recursive")) {
                recursive = 1;

                continue;
            }

            if (cu_arg_is(value, "-c", "--changes")) {
                changes_only = 1;

                continue;
            }

            if (cu_arg_is(value, "-f", "--silent") || cu_arg_is(value, "-f", "--quiet")) {
                force_quiet = 1;

                continue;
            }

            if (cu_arg_is(value, "-v", "--verbose")) {
                verbose_changes = 1;

                continue;
            }

            if (cu_arg_is(value, 0, "--preserve-root")) {
                preserve_root = 1;

                continue;
            }

            if (cu_arg_is(value, 0, "--no-preserve-root")) {
                preserve_root = 0;

                continue;
            }

            if (strncmp(value, "--reference=", 12) == 0) {
                reference = value + 12;

                continue;
            }

            if (strcmp(value, "--reference") == 0 && index + 1 < argc) {
                reference = argv[++index];

                continue;
            }

            /* Anything else that starts with '-' is a MODE such as -w. */
            mode = value;

            continue;
        }

        files[file_count++] = value;
    }

    int status = 0;

    if (reference != NULL) {
        struct stat info;

        if (stat(reference, &info) < 0) {
            free(files);

            return cu_error("chmod", strerror(errno));
        }

        exact_mode       = info.st_mode & CU_PERMS;
        exact_mode_valid = 1;
    }

    if (mode == NULL && reference == NULL && file_count > 0) {
        mode = files[0];

        for (int index = 1; index < file_count; ++index) {
            files[index - 1] = files[index];
        }

        --file_count;
    }

    if (mode == NULL && reference == NULL) {
        free(files);

        return cu_missing_operand("chmod");
    }

    if (file_count == 0) {
        free(files);

        return cu_missing_operand("chmod");
    }

    for (int index = 0; index < file_count; ++index) {
        if (change_tree(files[index], mode, recursive) != 0)
            status = 1;
    }

    free(files);

    return status;
}
