#include "common.h"
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef ASTIA_RM_TEST_HOOK
#define ASTIA_RM_TEST_HOOK(path) ((void) (path))
#endif

/* 0 never, 1 every entry (-i), 2 once (-I). */
static int interactive;
static int recursive;
static int remove_dirs;
static int verbose;
static int force;
static int preserve_root = 1;

/* Prompt on standard error and answer from one line of standard input. */
static int confirm(const char* format, ...) {
    char text[512];

    va_list arguments;

    va_start(arguments, format);
    vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);

    cu_puts_fd(CU_STDERR, "rm: ");
    cu_puts_fd(CU_STDERR, text);
    cu_puts_fd(CU_STDERR, "? ");

    char   answer[16];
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

static const char* entry_kind(const struct stat* info) {
    if (S_ISDIR(info->st_mode))
        return "directory";

    if (S_ISLNK(info->st_mode))
        return "symbolic link";

    if (S_ISFIFO(info->st_mode))
        return "fifo";

    if (S_ISSOCK(info->st_mode))
        return "socket";

    if (S_ISCHR(info->st_mode))
        return "character special file";

    if (S_ISBLK(info->st_mode))
        return "block special file";

    if (S_ISREG(info->st_mode))
        return info->st_size == 0 ? "regular empty file" : "regular file";

    return "file";
}

struct child_list {
    char** names;
    size_t count;
    size_t capacity;
};

static void free_children(struct child_list* children) {
    for (size_t index = 0; index < children->count; ++index) {
        free(children->names[index]);
    }

    free(children->names);

    children->names    = 0;
    children->count    = 0;
    children->capacity = 0;
}

static int append_child(struct child_list* children, const char* name) {
    if (children->count == children->capacity) {
        size_t next_capacity = children->capacity == 0 ? 8 : children->capacity * 2;

        char** grown = realloc(children->names, next_capacity * sizeof *grown);
        if (grown == 0)
            return -1;

        children->names    = grown;
        children->capacity = next_capacity;
    }

    size_t length = __builtin_strlen(name);

    char* copy = malloc(length + 1);
    if (copy == 0)
        return -1;

    __builtin_memcpy(copy, name, length + 1);

    children->names[children->count++] = copy;

    return 0;
}

static int collect_children(int fd, struct child_list* children) {
    int scan = dup(fd);
    if (scan < 0)
        return -1;

    DIR* directory = fdopendir(scan);
    if (directory == 0) {
        close(scan);

        return -1;
    }

    struct dirent* entry;

    int status = 0;

    for (;;) {
        errno = 0;
        entry = readdir(directory);
        if (entry == 0) {
            if (errno != 0)
                status = -1;

            break;
        }

        if (__builtin_strcmp(entry->d_name, ".") == 0 ||
            __builtin_strcmp(entry->d_name, "..") == 0)
            continue;

        if (append_child(children, entry->d_name) < 0)
            status = -1;

        if (status < 0)
            break;
    }

    closedir(directory);

    return status;
}

static int same_identity(const struct stat* left, const struct stat* right) {
    return left->st_dev == right->st_dev && left->st_ino == right->st_ino;
}

static int open_directory_at(int parent_fd, const char* name,
                             const struct stat* expected) {
    int fd = openat(parent_fd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -1;

    struct stat opened;

    if (fstat(fd, &opened) < 0) {
        int saved = errno;

        close(fd);

        errno = saved;

        return -1;
    }

    if (!same_identity(&opened, expected)) {
        close(fd);

        errno = ELOOP;

        return -1;
    }

    return fd;
}

static int entry_identity(int dirfd, const char* name, const struct stat* expected) {
    struct stat info;

    if (fstatat(dirfd, name, &info, AT_SYMLINK_NOFOLLOW) < 0)
        return -1;

    return same_identity(&info, expected);
}

static int remove_entry(int dirfd, const char* name, const struct stat* info,
                        const char* display);

static int remove_directory(int fd, const char* display) {
    struct child_list children = {0};

    if (collect_children(fd, &children) < 0) {
        free_children(&children);

        return -1;
    }

    int status = 0;

    for (size_t index = 0; index < children.count; ++index) {
        struct stat info;
        char*       child = cu_child_path(display, children.names[index]);

        if (child == NULL) {
            status = -1;

            break;
        }

        if (fstatat(fd, children.names[index], &info, AT_SYMLINK_NOFOLLOW) < 0 ||
            remove_entry(fd, children.names[index], &info, child) < 0) {
            free(child);

            status = -1;

            break;
        }

        free(child);
    }

    free_children(&children);

    return status;
}

static int remove_entry(int dirfd, const char* name, const struct stat* info,
                        const char* display) {
    if (!S_ISDIR(info->st_mode)) {
        if (interactive == 1 && !confirm("remove %s '%s'", entry_kind(info), display))
            return 0;

        int status = unlinkat(dirfd, name, 0);

        if (status == 0 && verbose)
            printf("removed '%s'\n", display);

        return status;
    }

    if (!recursive) {
        if (!remove_dirs) {
            errno = EISDIR;

            return -1;
        }

        if (interactive == 1 && !confirm("remove directory '%s'", display))
            return 0;

        int status = unlinkat(dirfd, name, AT_REMOVEDIR);

        if (status == 0 && verbose)
            printf("removed directory '%s'\n", display);

        return status;
    }

    if (interactive == 1 && !confirm("descend into directory '%s'", display))
        return 0;

    int child_fd = open_directory_at(dirfd, name, info);
    if (child_fd < 0)
        return -1;

    int status = remove_directory(child_fd, display);
    int saved  = errno;

    close(child_fd);

    errno = saved;

    if (status < 0)
        return -1;

    if (interactive == 1 && !confirm("remove directory '%s'", display))
        return 0;

    int matched = entry_identity(dirfd, name, info);
    if (matched < 0)
        return -1;

    if (matched == 0) {
        errno = ELOOP;

        return -1;
    }

    status = unlinkat(dirfd, name, AT_REMOVEDIR);

    if (status == 0 && verbose)
        printf("removed directory '%s'\n", display);

    return status;
}

static int remove_path(const char* path) {
    struct stat info;

    if (lstat(path, &info) < 0)
        return -1;

    if (S_ISDIR(info.st_mode))
        ASTIA_RM_TEST_HOOK(path);

    return remove_entry(AT_FDCWD, path, &info, path);
}

static size_t trim_trailing_slashes(const char* path) {
    size_t end = __builtin_strlen(path);

    while (end != 0 && path[end - 1] == '/') {
        --end;
    }

    return end;
}

static int dot_operand(const char* path) {
    size_t end = trim_trailing_slashes(path);
    if (end == 0)
        return 0;

    size_t start = end;

    while (start != 0 && path[start - 1] != '/') {
        --start;
    }

    return (end - start == 1 && path[start] == '.') ||
           (end - start == 2 && path[start] == '.' && path[start + 1] == '.');
}

static int root_operand(const char* path) {
    size_t end = trim_trailing_slashes(path);
    if (end == 0)
        return path[0] == '/';

    struct stat info;

    if (lstat(path, &info) < 0 || !S_ISDIR(info.st_mode))
        return 0;

    char* resolved = realpath(path, 0);
    if (resolved == 0)
        return 0;

    int is_root = __builtin_strcmp(resolved, "/") == 0;

    free(resolved);

    return is_root;
}

static int usage(void) {
    cu_usage("rm", "[OPTION]... FILE...");

    return 1;
}

static int help(void) {
    return cu_help(
        "rm", "[OPTION]... FILE...",
        "Remove (unlink) the FILE(s).\n"
        "\n"
        "  -f, --force           ignore nonexistent files and arguments, never prompt\n"
        "  -i                    prompt before every removal\n"
        "  -I                    prompt once before removing more than three files, or\n"
        "                          when removing recursively\n"
        "      --interactive[=WHEN]  prompt according to WHEN: never, once (-I), or\n"
        "                          always (-i); without WHEN, prompt always\n"
        "  -r, -R, --recursive   remove directories and their contents recursively\n"
        "  -d, --dir             remove empty directories\n"
        "  -v, --verbose         explain what is being done\n"
        "      --preserve-root   do not remove '/' (default)\n"
        "      --no-preserve-root  do not treat '/' specially\n"
        "  -h, --help            display this help and exit\n"
        "      --version         output version information and exit");
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"force", no_argument, NULL, 'f'},
        {"interactive", optional_argument, NULL, 1000},
        {"recursive", no_argument, NULL, 'r'},
        {"dir", no_argument, NULL, 'd'},
        {"verbose", no_argument, NULL, 'v'},
        {"preserve-root", no_argument, NULL, 1001},
        {"no-preserve-root", no_argument, NULL, 1002},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int status = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "fIiRrdvh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "fIiRrdvh", long_options, NULL)) != -1) {
        switch (option) {
        case 'f':
            force       = 1;
            interactive = 0;

            break;
        case 'i':
            interactive = 1;
            force       = 0;

            break;
        case 'I':
            interactive = 2;
            force       = 0;

            break;
        case 'r':
        case 'R':
            recursive = 1;

            break;
        case 'd':
            remove_dirs = 1;

            break;
        case 'v':
            verbose = 1;

            break;
        case 'h':
            return help();
        case 'V':
            return cu_tool_version("rm");
        case 1000:
            if (optarg == NULL || strcmp(optarg, "always") == 0)
                interactive = 1;
            else if (strcmp(optarg, "never") == 0)
                interactive = 0;
            else if (strcmp(optarg, "once") == 0)
                interactive = 2;
            else
                return usage();

            break;
        case 1001:
            preserve_root = 1;

            break;
        case 1002:
            preserve_root = 0;

            break;
        default:
            return usage();
        }
    }

    int operands = argc - optind;

    if (operands == 0)
        return force ? 0 : cu_missing_operand("rm");

    if (interactive == 2 && (operands > 3 || recursive)) {
        if (!confirm("remove %d argument%s", operands, operands == 1 ? "" : "s"))
            return 0;
    }

    for (int index = optind; index < argc; ++index) {
        const char* path = argv[index];

        if (preserve_root && root_operand(path)) {
            status |= cu_error("rm", "refusing to remove the filesystem root");

            continue;
        }

        if (dot_operand(path)) {
            status |= cu_error("rm", "refusing to remove . or ..");

            continue;
        }

        if (remove_path(path) < 0 && !(force && errno == ENOENT))
            status |= cu_error("rm", path);
    }

    return status;
}
