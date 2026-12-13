#include "common.h"
#include "read_retry.h"
#include <sys/stat.h>

#include <dirent.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int prompt_overwrite;
static int no_clobber;
static int verbose_mode;
static int update_mode;
static int preserve_mode;
static int link_instead;
static int symlink_instead;
static int force_mode;

typedef struct {
    DIR*            directory;
    char*           source;
    char*           destination;
    mode_t          mode;
    struct timespec times[2];
} cp_frame;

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

static int prepare_output(int input, int output) {
    struct stat input_info;
    struct stat output_info;

    int input_known  = fstat(input, &input_info) == 0;
    int output_known = fstat(output, &output_info) == 0;

    if (input_known && output_known && input_info.st_dev == output_info.st_dev &&
        input_info.st_ino == output_info.st_ino)
        return cu_error("cp", "source and destination are the same file");

    if (output_known && !S_ISREG(output_info.st_mode))
        return 0;

    if (ftruncate(output, 0) < 0)
        return cu_error("cp", "cannot truncate destination");

    return 0;
}

static int destination_inside_source(const char* source, const char* destination) {
    char resolved_source[PATH_MAX];
    char resolved_destination[PATH_MAX];

    if (realpath(source, resolved_source) == 0)
        return 0;

    if (realpath(destination, resolved_destination) == 0) {
        const char* name = base_name(destination);

        size_t prefix = (size_t) (name - destination);
        char   parent[PATH_MAX];

        if (prefix == 0) {
            if (realpath(".", resolved_destination) == 0)
                return 0;
        }
        else {
            if (prefix >= sizeof parent)
                return 0;

            memcpy(parent, destination, prefix);

            parent[prefix] = '\0';

            if (realpath(parent, resolved_destination) == 0)
                return 0;
        }

        size_t length      = strlen(resolved_destination);
        size_t name_length = strlen(name);

        if (length + name_length + 2 > sizeof resolved_destination)
            return 0;

        if (length == 0 || resolved_destination[length - 1] != '/')
            resolved_destination[length++] = '/';

        memcpy(resolved_destination + length, name, name_length + 1);
    }

    size_t source_length = strlen(resolved_source);

    while (source_length > 1 && resolved_source[source_length - 1] == '/') {
        --source_length;
    }

    if (__builtin_strncmp(resolved_source, resolved_destination, source_length) != 0)
        return 0;

    return source_length == 1 || resolved_destination[source_length] == '/';
}

static int copy_fd(int input, int output, const char* name) {
    char buffer[4096];

    for (;;) {
        long count = cu_read_retry(input, buffer, sizeof buffer);
        if (count == 0)
            return 0;

        if (count < 0 || cu_write_all(output, buffer, (size_t) count) < 0)
            return cu_error("cp", name);
    }
}

static int copy_node(const char* source, const char* destination, cu_stack* frames,
                     int dereference);

static int copy_symlink(const char* source, const char* destination) {
    size_t capacity = 256;

    char* target = 0;

    for (;;) {
        char* grown = realloc(target, capacity);
        if (grown == 0) {
            free(target);

            return cu_error("cp", "out of memory");
        }

        target = grown;

        long length = readlink(source, target, capacity);
        if (length < 0) {
            free(target);

            return cu_error("cp", source);
        }

        if ((size_t) length < capacity) {
            target[length] = '\0';

            break;
        }

        capacity *= 2;
    }

    int status = 0;

    if (symlink(target, destination) < 0) {
        struct stat existing;

        if (errno != EEXIST || lstat(destination, &existing) < 0 ||
            S_ISDIR(existing.st_mode) || unlink(destination) < 0 ||
            symlink(target, destination) < 0)
            status = cu_error("cp", destination);
    }

    free(target);

    return status;
}

static void close_cp_frame(cp_frame* frame) {
    closedir(frame->directory);

    if (preserve_mode) {
        (void) chmod(frame->destination, frame->mode & 07777);
        (void) utimensat(AT_FDCWD, frame->destination, frame->times, 0);
    }

    free(frame->source);
    free(frame->destination);
}

static int copy_directory_node(const char* source, const char* destination, mode_t mode,
                               cu_stack* frames) {
    if (destination_inside_source(source, destination))
        return cu_error("cp", "cannot copy a directory into itself");

    if (mkdir(destination, mode & 0777) < 0) {
        struct stat existing;

        if (errno != EEXIST || stat(destination, &existing) < 0 ||
            !S_ISDIR(existing.st_mode))
            return cu_error("cp", destination);
    }

    DIR* directory = opendir(source);
    if (directory == 0)
        return cu_error("cp", source);

    size_t source_length      = strlen(source);
    size_t destination_length = strlen(destination);

    char* owned_source      = malloc(source_length + 1);
    char* owned_destination = malloc(destination_length + 1);

    if (owned_source == 0 || owned_destination == 0) {
        closedir(directory);
        free(owned_source);
        free(owned_destination);

        return cu_error("cp", "out of memory");
    }

    memcpy(owned_source, source, source_length + 1);
    memcpy(owned_destination, destination, destination_length + 1);

    struct stat info;
    cp_frame    frame = {directory, owned_source, owned_destination, 0, {{0, 0}, {0, 0}}};

    if (stat(source, &info) == 0) {
        frame.mode     = info.st_mode;
        frame.times[0] = info.st_atim;
        frame.times[1] = info.st_mtim;
    }

    if (cu_stack_push(frames, &frame) < 0) {
        closedir(directory);
        free(owned_source);
        free(owned_destination);

        return cu_error("cp", "out of memory");
    }

    return 0;
}

static int confirm_overwrite(const char* path) {
    cu_puts_fd(CU_STDERR, "cp: overwrite '");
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

static void announce_copy(const char* source, const char* destination) {
    if (!verbose_mode)
        return;

    cu_puts("'");
    cu_puts(source);
    cu_puts("' -> '");
    cu_puts(destination);
    cu_puts("'\n");
}

static int preserve_destination(const char* destination, const struct stat* info) {
    if (chmod(destination, info->st_mode & 07777) < 0)
        return cu_error("cp", destination);

    struct timespec times[2] = {info->st_atim, info->st_mtim};

    if (utimensat(AT_FDCWD, destination, times, 0) < 0 && errno != EINVAL &&
        errno != ENOSYS)
        return cu_error("cp", destination);

    return 0;
}

static int copy_node(const char* source, const char* destination, cu_stack* frames,
                     int dereference) {
    struct stat info;

    int input;
    int output;
    int status;

    if ((dereference ? stat(source, &info) : lstat(source, &info)) < 0)
        return cu_error("cp", source);

    if (S_ISLNK(info.st_mode))
        return copy_symlink(source, destination);

    if (S_ISDIR(info.st_mode))
        return copy_directory_node(source, destination, info.st_mode, frames);

    struct stat existing;

    if (lstat(destination, &existing) == 0) {
        if (existing.st_dev == info.st_dev && existing.st_ino == info.st_ino) {
            cu_puts_fd(CU_STDERR, "cp: '");
            cu_puts_fd(CU_STDERR, source);
            cu_puts_fd(CU_STDERR, "' and '");
            cu_puts_fd(CU_STDERR, destination);
            cu_puts_fd(CU_STDERR, "' are the same file\n");

            return 1;
        }

        if (no_clobber)
            return 0;

        if (update_mode && info.st_mtime <= existing.st_mtime)
            return 0;

        if (prompt_overwrite && !confirm_overwrite(destination))
            return 1;
    }

    if (link_instead) {
        if (link(source, destination) < 0)
            return cu_error("cp", destination);

        announce_copy(source, destination);

        return 0;
    }

    if (symlink_instead) {
        if (symlink(source, destination) < 0)
            return cu_error("cp", destination);

        announce_copy(source, destination);

        return 0;
    }

    input = open(source, O_RDONLY);
    if (input < 0)
        return cu_error("cp", source);

    output = open(destination, O_WRONLY | O_CREAT, info.st_mode & 0777);

    if (output < 0 && force_mode) {
        (void) unlink(destination);

        output = open(destination, O_WRONLY | O_CREAT, info.st_mode & 0777);
    }

    if (output < 0) {
        /* The destination failure is the primary error; the doomed input
         * close is legitimately ignorable. */
        close(input);

        return cu_error("cp", destination);
    }

    status = prepare_output(input, output);
    if (status == 0)
        status = copy_fd(input, output, source);

    if (cu_close(input, "cp", source) != 0)
        status = 1;

    if (cu_close(output, "cp", destination) != 0)
        status = 1;

    if (status == 0 && preserve_mode)
        status = preserve_destination(destination, &info);

    if (status == 0)
        announce_copy(source, destination);

    return status;
}

static int copy_tree(const char* source, const char* destination, int dereference_root) {
    cu_stack frames;

    cu_stack_init(&frames, sizeof(cp_frame));

    int status = copy_node(source, destination, &frames, dereference_root);

    while (frames.count != 0) {
        cp_frame* frame = (cp_frame*) cu_stack_top(&frames);

        errno = 0;

        struct dirent* entry = readdir(frame->directory);

        if (entry == 0) {
            if (errno != 0)
                status = cu_error("cp", frame->source);

            close_cp_frame(frame);
            cu_stack_pop(&frames);

            continue;
        }

        if (__builtin_strcmp(entry->d_name, ".") == 0 ||
            __builtin_strcmp(entry->d_name, "..") == 0)
            continue;

        char* from = cu_child_path(frame->source, entry->d_name);
        char* to   = cu_child_path(frame->destination, entry->d_name);

        if (from == 0 || to == 0) {
            free(from);
            free(to);

            status = cu_error("cp", "out of memory");

            break;
        }

        status |= copy_node(from, to, &frames, 0);

        free(from);
        free(to);
    }

    while (frames.count != 0) {
        cp_frame* frame = (cp_frame*) cu_stack_top(&frames);

        close_cp_frame(frame);
        cu_stack_pop(&frames);
    }

    cu_stack_destroy(&frames);

    return status;
}

static const char* target_directory;
static int         no_target_directory;
static int         strip_trailing_slashes;

static int cp_print_help(void) {
    static const cu_option options[] = {
        {'a', "archive", NULL, "same as -dR --preserve=all"},
        {'d', NULL, NULL, "same as --no-dereference --preserve=links"},
        {'f', "force", NULL,
         "if an existing destination file cannot be opened,\n"
         "                          remove it and try again"},
        {'i', "interactive", NULL, "prompt before overwrite"},
        {'l', "link", NULL, "hard link files instead of copying"},
        {'s', "symbolic-link", NULL, "make symbolic links instead of copying"},
        {'L', "dereference", NULL, "always follow symbolic links in SOURCE"},
        {'H', NULL, NULL, "follow command-line symbolic links in SOURCE"},
        {'P', "no-dereference", NULL, "never follow symbolic links in SOURCE"},
        {'p', "preserve", "[=ATTR_LIST]", "preserve mode and timestamps"},
        {'n', "no-clobber", NULL, "do not overwrite an existing file"},
        {'R', "recursive", NULL, "copy directories recursively"},
        {'r', NULL, NULL, "same as -R"},
        {'t', "target-directory", "DIRECTORY",
         "copy all SOURCE arguments into DIRECTORY"},
        {'T', "no-target-directory", NULL, "treat DEST as a normal file"},
        {'u', "update", NULL, "copy only when SOURCE is newer than the destination"},
        {'v', "verbose", NULL, "explain what is being done"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("cp", "[OPTION]... SOURCE... DIRECTORY",
                           "Copy SOURCE to DEST, or multiple SOURCE(s) to DIRECTORY.",
                           options, sizeof options / sizeof options[0]);
}

static int cp_usage(void) {
    cu_usage("cp", "[OPTION]... SOURCE... DIRECTORY");

    return 1;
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

static int copy_one(const char* path, const char* destination, int recursive,
                    int dereference_root) {
    char buffer[PATH_MAX];

    const char* source = without_trailing_slashes(path, buffer, sizeof buffer);

    if (strcmp(source, "-") == 0 || strcmp(destination, "-") == 0) {
        int input  = CU_STDIN;
        int output = CU_STDOUT;

        if (strcmp(source, "-") != 0)
            input = open(source, O_RDONLY);

        if (strcmp(destination, "-") != 0)
            output = open(destination, O_WRONLY | O_CREAT, 0666);

        if (input < 0 || output < 0) {
            if (input > CU_STDERR)
                close(input);

            if (output > CU_STDERR)
                close(output);

            return cu_error("cp", input < 0 ? source : destination);
        }

        int status = 0;

        if (output > CU_STDERR)
            status = prepare_output(input, output);

        if (status == 0)
            status = copy_fd(input, output, source);

        if (input > CU_STDERR && cu_close(input, "cp", source) != 0)
            status = 1;

        if (output > CU_STDERR && cu_close(output, "cp", destination) != 0)
            status = 1;

        return status;
    }

    struct stat source_info;

    if (stat(source, &source_info) < 0 && lstat(source, &source_info) < 0)
        return cu_error("cp", source);

    if (S_ISDIR(source_info.st_mode) && !recursive)
        return cu_error("cp", "omitting directory (use -r)");

    int dereference = dereference_root >= 0 ? dereference_root : !recursive;

    return copy_tree(source, destination, dereference);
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

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"archive", no_argument, NULL, 'a'},
        {"force", no_argument, NULL, 'f'},
        {"interactive", no_argument, NULL, 'i'},
        {"link", no_argument, NULL, 'l'},
        {"symbolic-link", no_argument, NULL, 's'},
        {"dereference", no_argument, NULL, 'L'},
        {"no-dereference", no_argument, NULL, 'P'},
        {"preserve", optional_argument, NULL, 'p'},
        {"no-clobber", no_argument, NULL, 'n'},
        {"recursive", no_argument, NULL, 'R'},
        {"target-directory", required_argument, NULL, 't'},
        {"no-target-directory", no_argument, NULL, 'T'},
        {"update", no_argument, NULL, 'u'},
        {"verbose", no_argument, NULL, 'v'},
        {"strip-trailing-slashes", no_argument, NULL, 1000},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    /* Tests drive main() repeatedly in one process: start from defaults. */
    prompt_overwrite       = 0;
    no_clobber             = 0;
    verbose_mode           = 0;
    update_mode            = 0;
    preserve_mode          = 0;
    link_instead           = 0;
    symlink_instead        = 0;
    force_mode             = 0;
    target_directory       = NULL;
    no_target_directory    = 0;
    strip_trailing_slashes = 0;

    int recursive        = 0;
    int dereference_root = -1;

    optind = 0;

    cu_permute_arguments(argc, argv, "abdfHilLnPpRrst:Tuvxh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "abdfHilLnPpRrst:Tuvxh", long_options,
                                 NULL)) != -1) {
        switch (option) {
        case 'a':
            recursive        = 1;
            preserve_mode    = 1;
            dereference_root = 0;

            break;
        case 'd':
            dereference_root = 0;

            break;
        case 'f':
            force_mode       = 1;
            prompt_overwrite = 0;
            no_clobber       = 0;

            break;
        case 'i':
            prompt_overwrite = 1;
            no_clobber       = 0;
            force_mode       = 0;

            break;
        case 'n':
            no_clobber       = 1;
            prompt_overwrite = 0;
            force_mode       = 0;

            break;
        case 'l':
            link_instead = 1;

            break;
        case 's':
            symlink_instead = 1;

            break;
        case 'L':
        case 'H':
            dereference_root = 1;

            break;
        case 'P':
            dereference_root = 0;

            break;
        case 'p':
            preserve_mode = 1;

            break;
        case 'R':
        case 'r':
            recursive = 1;

            break;
        case 't':
            target_directory = optarg;

            break;
        case 'T':
            no_target_directory = 1;

            break;
        case 'u':
            update_mode = 1;

            break;
        case 'v':
            verbose_mode = 1;

            break;
        case 'x':
            break;
        case 1000:
            strip_trailing_slashes = 1;

            break;
        case 'h':
            return cp_print_help();
        case 'V':
            return cu_tool_version("cp");
        default:
            return cp_usage();
        }
    }

    int operands = argc - optind;

    if (target_directory != NULL) {
        struct stat info;

        if (operands == 0 || stat(target_directory, &info) != 0 || !S_ISDIR(info.st_mode))
            return cu_error("cp", "target is not a directory");

        int status = 0;

        for (int index = optind; index < argc; ++index) {
            const char* source = argv[index];

            char target[PATH_MAX];

            if (snprintf(target, sizeof target, "%s/%s", target_directory,
                         base_name(source)) >= (int) sizeof target)
                status = cu_error("cp", "path too long");
            else
                status |= copy_one(source, target, recursive, dereference_root);
        }

        return status;
    }

    if (operands < 2) {
        if (operands == 1)
            return cu_missing_destination("cp", argv[optind]);

        return cu_missing_file_operand("cp");
    }

    if (no_target_directory) {
        if (operands != 2)
            return cp_usage();

        return copy_one(argv[optind], argv[optind + 1], recursive, dereference_root);
    }

    if (operands == 2) {
        char target[PATH_MAX];

        if (resolve_destination(argv[optind], argv[optind + 1], target, sizeof target,
                                1) != 0)
            return cu_error("cp", "path too long");

        return copy_one(argv[optind], target, recursive, dereference_root);
    }

    struct stat info;

    if (stat(argv[argc - 1], &info) != 0 || !S_ISDIR(info.st_mode))
        return cu_error("cp", "target is not a directory");

    int status = 0;

    for (int index = optind; index < argc - 1; ++index) {
        char target[PATH_MAX];

        if (snprintf(target, sizeof target, "%s/%s", argv[argc - 1],
                     base_name(argv[index])) >= (int) sizeof target)
            status = cu_error("cp", "path too long");
        else
            status |= copy_one(argv[index], target, recursive, dereference_root);
    }

    return status;
}
