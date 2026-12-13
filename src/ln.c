#include "common.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int         symbolic;
static int         force;
static int         interactive;
static int         no_dereference;
static int         relative;
static int         verbose;
static int         no_target_directory;
static int         logical;
static int         backup;
static const char* backup_suffix = "~";
static const char* target_directory;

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

static void directory_part(const char* path, char* buffer, size_t capacity) {
    const char* base = base_name(path);

    size_t length = (size_t) (base - path);

    while (length > 1 && path[length - 1] == '/') {
        --length;
    }

    if (length == 0) {
        snprintf(buffer, capacity, ".");

        return;
    }

    if (length >= capacity)
        length = capacity - 1;

    memcpy(buffer, path, length);

    buffer[length] = '\0';
}

/* Lexically absolute and normalized: "." and ".." folded, no trailing slash. */
static int absolute_path(const char* path, char* buffer, size_t capacity) {
    char work[PATH_MAX * 2];

    if (path[0] == '/') {
        snprintf(work, sizeof work, "%s", path);
    }
    else {
        char cwd[PATH_MAX];

        if (getcwd(cwd, sizeof cwd) == NULL)
            return -1;

        snprintf(work, sizeof work, "%s/%s", cwd, path);
    }

    size_t used = 0;

    const char* cursor = work;

    while (*cursor != '\0') {
        while (*cursor == '/') {
            ++cursor;
        }

        const char* component = cursor;

        while (*cursor != '\0' && *cursor != '/') {
            ++cursor;
        }

        size_t length = (size_t) (cursor - component);
        if (length == 0)
            continue;

        if (length == 1 && component[0] == '.')
            continue;

        if (length == 2 && component[0] == '.' && component[1] == '.') {
            while (used > 0 && buffer[used - 1] != '/') {
                --used;
            }

            if (used > 0)
                --used;

            continue;
        }

        if (used + length + 2 > capacity)
            return -1;

        buffer[used++] = '/';

        memcpy(buffer + used, component, length);

        used += length;
    }

    if (used == 0) {
        if (capacity < 2)
            return -1;

        buffer[used++] = '/';
    }

    buffer[used] = '\0';

    return 0;
}

/* Split an absolute path into components (the leading slash is skipped). */
static size_t split_path(const char* path, const char** parts, size_t* lengths,
                         size_t capacity) {
    size_t count = 0;

    while (*path != '\0' && count < capacity) {
        while (*path == '/') {
            ++path;
        }

        if (*path == '\0')
            break;

        const char* start = path;

        while (*path != '\0' && *path != '/') {
            ++path;
        }

        parts[count]   = start;
        lengths[count] = (size_t) (path - start);

        ++count;
    }

    return count;
}

/* Path of TARGET relative to the directory FROM; both are absolute. */
static int relative_path(const char* from, const char* target, char* buffer,
                         size_t capacity) {
    enum { max_parts = 256 };

    const char* from_parts[max_parts];

    size_t from_lengths[max_parts];

    const char* target_parts[max_parts];

    size_t target_lengths[max_parts];

    const size_t from_count = split_path(from, from_parts, from_lengths, max_parts);
    const size_t target_count =
        split_path(target, target_parts, target_lengths, max_parts);

    size_t common = 0;

    while (common < from_count && common < target_count &&
           from_lengths[common] == target_lengths[common] &&
           memcmp(from_parts[common], target_parts[common], from_lengths[common]) == 0) {
        ++common;
    }

    size_t used = 0;

    for (size_t index = common; index < from_count; ++index) {
        if (used + 3 >= capacity)
            return -1;

        memcpy(buffer + used, "../", 3);

        used += 3;
    }

    for (size_t index = common; index < target_count; ++index) {
        size_t length = target_lengths[index] + (index + 1 < target_count ? 1 : 0);

        if (used + length >= capacity)
            return -1;

        memcpy(buffer + used, target_parts[index], target_lengths[index]);

        used += target_lengths[index];

        if (index + 1 < target_count)
            buffer[used++] = '/';
    }

    if (used == 0)
        buffer[used++] = '.';

    buffer[used] = '\0';

    return 0;
}

static int confirm_replace(const char* path) {
    cu_puts_fd(CU_STDERR, "ln: replace '");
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

static int destination_exists(const char* path, int* is_directory) {
    struct stat info;

    int status = no_dereference ? lstat(path, &info) : stat(path, &info);

    if (status != 0) {
        *is_directory = 0;

        return 0;
    }

    *is_directory = S_ISDIR(info.st_mode);

    return 1;
}

static int prepare_destination(const char* path) {
    if (backup) {
        char backup_name[PATH_MAX];

        if (snprintf(backup_name, sizeof backup_name, "%s%s", path, backup_suffix) >=
            (int) sizeof backup_name)
            return 1;

        if (rename(path, backup_name) == 0)
            return 0;

        if (errno == ENOENT)
            return 0;
    }

    if (unlink(path) == 0 || errno == ENOENT)
        return 0;

    return 1;
}

static int make_link(const char* target, const char* path) {
    if (symbolic)
        return symlink(target, path);

    return linkat(AT_FDCWD, target, AT_FDCWD, path, logical ? AT_SYMLINK_FOLLOW : 0);
}

static int make_one(const char* target, const char* link_name) {
    char text[PATH_MAX];

    const char* source = target;

    if (relative && symbolic) {
        char link_absolute[PATH_MAX];
        char target_absolute[PATH_MAX];
        char directory[PATH_MAX];

        directory_part(link_name, directory, sizeof directory);

        if (absolute_path(directory, link_absolute, sizeof link_absolute) != 0 ||
            absolute_path(target, target_absolute, sizeof target_absolute) != 0 ||
            relative_path(link_absolute, target_absolute, text, sizeof text) != 0)
            return cu_error("ln", "cannot compute the relative path");

        source = text;
    }

    int destination_is_directory = 0;

    int exists = destination_exists(link_name, &destination_is_directory);

    char path[PATH_MAX];

    if (exists && destination_is_directory && !no_target_directory) {
        const char* base = base_name(target);

        if (snprintf(path, sizeof path, "%s/%s", link_name, base) >= (int) sizeof path)
            return cu_error("ln", "path too long");
    }
    else {
        snprintf(path, sizeof path, "%s", link_name);
    }

    int status = make_link(source, path);

    if (status != 0 && errno == EEXIST) {
        int replace = force;

        if (interactive) {
            if (!confirm_replace(path))
                return 0;

            replace = 1;
        }

        if (replace && prepare_destination(path) == 0)
            status = make_link(source, path);
    }

    if (status != 0) {
        char message[PATH_MAX + 64];

        snprintf(message, sizeof message, "failed to create %s link '%s': %s",
                 symbolic ? "symbolic" : "hard", path, strerror(errno));

        return cu_error("ln", message);
    }

    if (verbose) {
        char message[PATH_MAX * 2 + 16];

        snprintf(message, sizeof message, "'%s' %s '%s'\n", path, symbolic ? "->" : "=>",
                 source);

        if (cu_write_all(CU_STDOUT, message, strlen(message)) < 0)
            return 1;
    }

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'b', "backup", "[=CONTROL]", "make a backup of each existing destination file"},
        {'d', "directory", NULL,
         "allow the superuser to attempt to hard link\n"
         "                          directories"},
        {'f', "force", NULL, "remove existing destination files"},
        {'i', "interactive", NULL, "prompt whether to remove destinations"},
        {'L', "logical", NULL, "dereference TARGETs that are symbolic links"},
        {'n', "no-dereference", NULL,
         "treat LINK_NAME as a normal file if it is a\n"
         "                          symbolic link to a directory"},
        {'P', "physical", NULL, "make hard links directly to symbolic links"},
        {'r', "relative", NULL, "create symbolic links relative to link location"},
        {'s', "symbolic", NULL, "make symbolic links instead of hard links"},
        {'S', "suffix", "SUFFIX", "override the usual backup suffix"},
        {'t', "target-directory", "DIRECTORY",
         "specify the DIRECTORY in which to create\n"
         "                          the links"},
        {'T', "no-target-directory", NULL, "treat LINK_NAME as a normal file always"},
        {'v', "verbose", NULL, "print name of each linked file"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("ln", "[OPTION]... TARGET... DIRECTORY",
                           "In the first form, create a link to TARGET with the name "
                           "LINK_NAME.\n"
                           "In the second form, create a link to each TARGET in "
                           "DIRECTORY.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("ln", "[OPTION]... TARGET... DIRECTORY");

    return 1;
}

int main(int argc, char** argv) {
    /* Tests drive main() repeatedly in one process: start from defaults. */
    symbolic            = 0;
    force               = 0;
    interactive         = 0;
    no_dereference      = 0;
    relative            = 0;
    verbose             = 0;
    no_target_directory = 0;
    logical             = 0;
    backup              = 0;
    backup_suffix       = "~";
    target_directory    = NULL;

    static const struct option long_options[] = {
        {"backup", optional_argument, NULL, 'b'},
        {"directory", no_argument, NULL, 'd'},
        {"force", no_argument, NULL, 'f'},
        {"interactive", no_argument, NULL, 'i'},
        {"logical", no_argument, NULL, 'L'},
        {"no-dereference", no_argument, NULL, 'n'},
        {"physical", no_argument, NULL, 'P'},
        {"relative", no_argument, NULL, 'r'},
        {"symbolic", no_argument, NULL, 's'},
        {"suffix", required_argument, NULL, 'S'},
        {"target-directory", required_argument, NULL, 't'},
        {"no-target-directory", no_argument, NULL, 'T'},
        {"verbose", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "bdfiLnPrsS:t:Tvh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "bdfiLnPrsS:t:Tvh", long_options, NULL)) !=
           -1) {
        switch (option) {
        case 'b':
            backup = 1;

            break;
        case 'd':
            break;
        case 'f':
            force = 1;

            break;
        case 'i':
            interactive = 1;

            break;
        case 'L':
            logical = 1;

            break;
        case 'n':
            no_dereference = 1;

            break;
        case 'P':
            logical = 0;

            break;
        case 'r':
            relative = 1;

            break;
        case 's':
            symbolic = 1;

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
        case 'v':
            verbose = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("ln");
        default:
            return usage();
        }
    }

    if (relative && !symbolic)
        return cu_error("ln", "--relative requires --symbolic");

    int operands = argc - optind;

    if (target_directory != NULL) {
        if (operands == 0)
            return usage();

        struct stat info;

        if (stat(target_directory, &info) != 0 || !S_ISDIR(info.st_mode))
            return cu_error("ln", "target is not a directory");

        int status = 0;

        for (int index = optind; index < argc; ++index) {
            char link_name[PATH_MAX];

            if (snprintf(link_name, sizeof link_name, "%s/%s", target_directory,
                         base_name(argv[index])) >= (int) sizeof link_name)
                status = cu_error("ln", "path too long");
            else
                status |= make_one(argv[index], link_name);
        }

        return status;
    }

    if (operands == 0)
        return cu_missing_file_operand("ln");

    if (operands == 1) {
        char link_name[PATH_MAX];

        if (snprintf(link_name, sizeof link_name, "%s", base_name(argv[optind])) >=
            (int) sizeof link_name)
            return cu_error("ln", "path too long");

        return make_one(argv[optind], link_name);
    }

    if (operands == 2 && no_target_directory)
        return make_one(argv[optind], argv[optind + 1]);

    if (operands == 2) {
        int destination_is_directory = 0;

        if (destination_exists(argv[optind + 1], &destination_is_directory) &&
            destination_is_directory)
            return make_one(argv[optind], argv[optind + 1]);

        struct stat target_info;

        if (!symbolic && stat(argv[optind], &target_info) != 0)
            return cu_error("ln", "cannot access target");

        return make_one(argv[optind], argv[optind + 1]);
    }

    /* More than two operands: the last one is the directory. */
    struct stat info;

    if (stat(argv[argc - 1], &info) != 0 || !S_ISDIR(info.st_mode))
        return cu_error("ln", "target is not a directory");

    int status = 0;

    for (int index = optind; index < argc - 1; ++index) {
        char link_name[PATH_MAX];

        if (snprintf(link_name, sizeof link_name, "%s/%s", argv[argc - 1],
                     base_name(argv[index])) >= (int) sizeof link_name)
            status = cu_error("ln", "path too long");
        else
            status |= make_one(argv[index], link_name);
    }

    return status;
}
