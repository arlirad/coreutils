#include <astia/utils/mode.h>

#include "common.h"
#include "read_retry.h"
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <getopt.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char* program = "install";

static int         verbose;
static int         directory_mode;
static int         create_leading;
static int         no_target_directory;
static int         preserve_timestamps;
static int         compare_mode;
static int         strip_mode;
static const char* strip_program = "strip";
static const char* target_directory;

static int    mode_given;
static mode_t requested_mode = 0755;

static const char* owner_text;
static const char* group_text;
static int         owner_given;
static int         group_given;
static uid_t       owner_id;
static gid_t       group_id;

static int fail(const char* what, const char* path) {
    const int saved = errno;

    cu_puts_fd(CU_STDERR, program);

    cu_puts_fd(CU_STDERR, ": ");

    cu_puts_fd(CU_STDERR, what);

    cu_puts_fd(CU_STDERR, " '");

    cu_puts_fd(CU_STDERR, path);

    cu_puts_fd(CU_STDERR, "': ");

    cu_puts_fd(CU_STDERR, strerror(saved));

    cu_puts_fd(CU_STDERR, "\n");

    errno = saved;

    return 1;
}

static int fail_plain(const char* what, const char* path) {
    cu_puts_fd(CU_STDERR, program);

    cu_puts_fd(CU_STDERR, ": ");

    cu_puts_fd(CU_STDERR, what);

    cu_puts_fd(CU_STDERR, " '");

    cu_puts_fd(CU_STDERR, path);

    cu_puts_fd(CU_STDERR, "'\n");

    return 1;
}

static void announce_directory(const char* path) {
    if (!verbose)
        return;

    cu_puts_fd(CU_STDERR, program);

    cu_puts_fd(CU_STDERR, ": creating directory '");

    cu_puts_fd(CU_STDERR, path);

    cu_puts_fd(CU_STDERR, "'\n");
}

static void announce_copy(const char* source, const char* destination) {
    if (!verbose)
        return;

    cu_puts_fd(CU_STDERR, "'");

    cu_puts_fd(CU_STDERR, source);

    cu_puts_fd(CU_STDERR, "' -> '");

    cu_puts_fd(CU_STDERR, destination);

    cu_puts_fd(CU_STDERR, "'\n");
}

/* mkdir PATH unless it already exists as a directory.  Returns 0 or 1. */
static int ensure_directory(const char* path) {
    if (mkdir(path, 0777) == 0) {
        announce_directory(path);

        return 0;
    }

    if (errno != EEXIST)
        return fail("cannot create directory", path);

    struct stat info;

    if (stat(path, &info) < 0)
        return fail("cannot access", path);

    if (!S_ISDIR(info.st_mode)) {
        errno = ENOTDIR;

        return fail("cannot create directory", path);
    }

    return 0;
}

/* Create the directories leading to PATH, like mkdir -p. */
static int make_parents(const char* path) {
    const size_t length = strlen(path);

    if (length == 0 || length >= PATH_MAX) {
        errno = length == 0 ? ENOENT : ENAMETOOLONG;

        return fail("cannot create leading directories of", path);
    }

    char buffer[PATH_MAX];

    memcpy(buffer, path, length + 1);

    for (size_t index = 1; index < length; ++index) {
        if (buffer[index] != '/')
            continue;

        buffer[index] = '\0';

        if (buffer[0] != '\0' && ensure_directory(buffer) != 0) {
            buffer[index] = '/';

            return 1;
        }

        buffer[index] = '/';
    }

    return 0;
}

/* Create PATH and every missing parent, then apply the requested attributes
 * to PATH itself. */
static int make_directory(const char* operand) {
    size_t length = strlen(operand);

    while (length > 1 && operand[length - 1] == '/') {
        --length;
    }

    if (length == 0) {
        errno = ENOENT;

        return fail("cannot create directory", operand);
    }

    char path[PATH_MAX];

    if (length >= sizeof path) {
        errno = ENAMETOOLONG;

        return fail("cannot create directory", operand);
    }

    memcpy(path, operand, length);

    path[length] = '\0';

    if (make_parents(path) != 0)
        return 1;

    if (ensure_directory(path) != 0)
        return 1;

    if (chmod(path, requested_mode) < 0)
        return fail("cannot change permissions of", path);

    if ((owner_given || group_given) && chown(path, owner_given ? owner_id : (uid_t) -1,
                                              group_given ? group_id : (gid_t) -1) < 0)
        return fail("cannot change ownership of", path);

    return 0;
}

static int copy_bytes(int input, int output, const char* source,
                      const char* destination) {
    char buffer[4096];

    for (;;) {
        long count = cu_read_retry(input, buffer, sizeof buffer);
        if (count == 0)
            return 0;

        if (count < 0)
            return fail("error reading", source);

        if (cu_write_all(output, buffer, (size_t) count) < 0)
            return fail("error writing", destination);
    }
}

static int run_strip(const char* path) {
    pid_t child = fork();
    if (child < 0)
        return fail("cannot fork", path);

    if (child == 0) {
        execlp(strip_program, strip_program, path, (char*) NULL);

        _exit(127);
    }

    int status = 0;

    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR)
            return fail("waiting for", strip_program);
    }

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        cu_puts_fd(CU_STDERR, program);

        cu_puts_fd(CU_STDERR, ": strip failed for '");

        cu_puts_fd(CU_STDERR, path);

        cu_puts_fd(CU_STDERR, "'\n");

        return 1;
    }

    return 0;
}

static const char* operand_basename(const char* operand, char* buffer, size_t capacity) {
    size_t length = strlen(operand);

    while (length > 1 && operand[length - 1] == '/') {
        --length;
    }

    size_t start = length;

    while (start > 0 && operand[start - 1] != '/') {
        --start;
    }

    const size_t name_length = length - start;

    if (name_length == 0 || name_length >= capacity) {
        errno = name_length == 0 ? ENOENT : ENAMETOOLONG;

        return NULL;
    }

    memcpy(buffer, operand + start, name_length);

    buffer[name_length] = '\0';

    return buffer;
}

static int install_file(const char* source, const char* destination_argument) {
    struct stat source_info;

    if (stat(source, &source_info) < 0)
        return fail("cannot stat", source);

    if (S_ISDIR(source_info.st_mode))
        return fail_plain("omitting directory", source);

    char destination[PATH_MAX];
    char name[PATH_MAX];

    char* joined = NULL;

    const char* base = operand_basename(source, name, sizeof name);

    if (base == NULL)
        return fail("cannot copy", source);

    const char* directory = NULL;

    if (target_directory != NULL) {
        directory = target_directory;
    }
    else if (!no_target_directory) {
        struct stat destination_info;

        if (stat(destination_argument, &destination_info) == 0 &&
            S_ISDIR(destination_info.st_mode))
            directory = destination_argument;
    }

    if (directory != NULL) {
        joined = cu_child_path(directory, base);
        if (joined == NULL)
            return fail("cannot copy", source);

        if (strlen(joined) >= sizeof destination) {
            free(joined);

            errno = ENAMETOOLONG;

            return fail("cannot copy", source);
        }

        snprintf(destination, sizeof destination, "%s", joined);

        free(joined);
    }
    else {
        if (strlen(destination_argument) >= sizeof destination) {
            errno = ENAMETOOLONG;

            return fail("cannot copy", source);
        }

        snprintf(destination, sizeof destination, "%s", destination_argument);

        if (no_target_directory) {
            struct stat destination_info;

            if (stat(destination, &destination_info) == 0 &&
                S_ISDIR(destination_info.st_mode)) {
                cu_puts_fd(CU_STDERR, program);

                cu_puts_fd(CU_STDERR, ": cannot overwrite directory '");

                cu_puts_fd(CU_STDERR, destination);

                cu_puts_fd(CU_STDERR, "' with non-directory '");

                cu_puts_fd(CU_STDERR, source);

                cu_puts_fd(CU_STDERR, "'\n");

                return 1;
            }
        }
    }

    if (create_leading && make_parents(destination) != 0)
        return 1;

    int input = open(source, O_RDONLY);
    if (input < 0)
        return fail("cannot open", source);

    if (compare_mode) {
        struct stat destination_info;

        if (stat(destination, &destination_info) == 0 &&
            destination_info.st_size == source_info.st_size &&
            destination_info.st_mtim.tv_sec == source_info.st_mtim.tv_sec &&
            destination_info.st_mtim.tv_nsec == source_info.st_mtim.tv_nsec) {
            close(input);

            return 0;
        }
    }

    if (unlink(destination) < 0 && errno != ENOENT) {
        const int saved = errno;

        close(input);

        errno = saved;

        return fail("cannot remove", destination);
    }

    int output = open(destination, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (output < 0) {
        const int saved = errno;

        close(input);

        errno = saved;

        return fail("cannot create regular file", destination);
    }

    int status = copy_bytes(input, output, source, destination);

    if (status == 0 && (owner_given || group_given) &&
        fchown(output, owner_given ? owner_id : (uid_t) -1,
               group_given ? group_id : (gid_t) -1) < 0)
        status = fail("cannot change ownership of", destination);

    if (status == 0 && fchmod(output, requested_mode) < 0)
        status = fail("cannot change permissions of", destination);

    if (status == 0 && preserve_timestamps) {
        struct timespec times[2];

        times[0] = source_info.st_atim;

        times[1] = source_info.st_mtim;

        if (futimens(output, times) < 0)
            status = fail("cannot preserve timestamps of", destination);
    }

    if (close(output) < 0 && status == 0)
        status = fail("cannot close", destination);

    if (close(input) < 0 && status == 0)
        status = fail("cannot close", source);

    if (status != 0) {
        unlink(destination);

        return 1;
    }

    if (strip_mode) {
        if (run_strip(destination) != 0) {
            unlink(destination);

            return 1;
        }
    }

    announce_copy(source, destination);

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "copy", NULL, "copy files (default)"},
        {'d', "directory", NULL, "treat all arguments as directory names"},
        {'D', NULL, NULL, "create all leading components of DEST except the last"},
        {'m', "mode", "MODE", "set permission mode (as in chmod), instead of rwxr-xr-x"},
        {'o', "owner", "OWNER", "set ownership (super-user only)"},
        {'g', "group", "GROUP", "set group ownership (super-user only)"},
        {'p', "preserve-timestamps", NULL, "apply access/modification times of SOURCE"},
        {'s', "strip", NULL, "strip symbol tables"},
        {0, "strip-program", "PROGRAM", "program used to strip binaries"},
        {'t', "target-directory", "DIRECTORY",
         "copy all SOURCE arguments into DIRECTORY"},
        {'T', "no-target-directory", NULL, "treat DEST as a normal file"},
        {'v', "verbose", NULL, "print the name of each directory as it is created"},
        {'C', "compare", NULL,
         "compare each pair of source and destination files,\n"
         "                          and in some cases, do not modify the destination at "
         "all"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("install", "[OPTION]... SOURCE... DIRECTORY",
                           "Copy SOURCE to DEST or multiple SOURCE(s) to DIRECTORY,\n"
                           "while setting permission modes and owner/group.",
                           options, sizeof options / sizeof options[0]);
}

static int resolve_owner(const char* text, uid_t* id) {
    if (text[0] >= '0' && text[0] <= '9') {
        char* end = NULL;

        unsigned long parsed = strtoul(text, &end, 10);

        if (end == NULL || *end != '\0')
            return -1;

        *id = (uid_t) parsed;

        return 0;
    }

    struct passwd* account = getpwnam(text);
    if (account == NULL)
        return -1;

    *id = account->pw_uid;

    return 0;
}

static int resolve_group(const char* text, gid_t* id) {
    if (text[0] >= '0' && text[0] <= '9') {
        char* end = NULL;

        unsigned long parsed = strtoul(text, &end, 10);

        if (end == NULL || *end != '\0')
            return -1;

        *id = (gid_t) parsed;

        return 0;
    }

    struct group* account = getgrnam(text);
    if (account == NULL)
        return -1;

    *id = account->gr_gid;

    return 0;
}

int main(int argc, char** argv) {
    enum { OPTION_STRIP_PROGRAM = 1 };

    static const struct option long_options[] = {
        {"copy", no_argument, NULL, 'c'},
        {"directory", no_argument, NULL, 'd'},
        {"mode", required_argument, NULL, 'm'},
        {"owner", required_argument, NULL, 'o'},
        {"group", required_argument, NULL, 'g'},
        {"preserve-timestamps", no_argument, NULL, 'p'},
        {"strip", no_argument, NULL, 's'},
        {"strip-program", required_argument, NULL, OPTION_STRIP_PROGRAM},
        {"target-directory", required_argument, NULL, 't'},
        {"no-target-directory", no_argument, NULL, 'T'},
        {"verbose", no_argument, NULL, 'v'},
        {"compare", no_argument, NULL, 'C'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    const char* mode_text = NULL;

    optind = 0;

    cu_permute_arguments(argc, argv, "cdDm:o:g:pst:TvCh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "cdDm:o:g:pst:TvCh", long_options, NULL)) !=
           -1) {
        switch (option) {
        case 'c':
            break;
        case 'd':
            directory_mode = 1;

            break;
        case 'D':
            create_leading = 1;

            break;
        case 'm':
            mode_given = 1;

            mode_text = optarg;

            break;
        case 'o':
            owner_given = 1;

            owner_text = optarg;

            break;
        case 'g':
            group_given = 1;

            group_text = optarg;

            break;
        case 'p':
            preserve_timestamps = 1;

            break;
        case 's':
            strip_mode = 1;

            break;
        case OPTION_STRIP_PROGRAM:
            strip_program = optarg;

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
        case 'C':
            compare_mode = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("install");
        default:
            return cu_usage("install", "[OPTION]... SOURCE... DIRECTORY");
        }
    }

    if (mode_given && cu_parse_mode(mode_text, 0, directory_mode, &requested_mode) != 0) {
        cu_puts_fd(CU_STDERR, program);

        cu_puts_fd(CU_STDERR, ": invalid mode '");

        cu_puts_fd(CU_STDERR, mode_text);

        cu_puts_fd(CU_STDERR, "'\n");

        return 1;
    }

    if (owner_given && resolve_owner(owner_text, &owner_id) != 0) {
        cu_puts_fd(CU_STDERR, program);

        cu_puts_fd(CU_STDERR, ": invalid user '");

        cu_puts_fd(CU_STDERR, owner_text);

        cu_puts_fd(CU_STDERR, "'\n");

        return 1;
    }

    if (group_given && resolve_group(group_text, &group_id) != 0) {
        cu_puts_fd(CU_STDERR, program);

        cu_puts_fd(CU_STDERR, ": invalid group '");

        cu_puts_fd(CU_STDERR, group_text);

        cu_puts_fd(CU_STDERR, "'\n");

        return 1;
    }

    if (directory_mode) {
        if (target_directory != NULL) {
            cu_puts_fd(CU_STDERR, program);

            cu_puts_fd(CU_STDERR,
                       ": target directory not allowed when installing a directory\n");

            return 1;
        }

        if (optind == argc)
            return cu_missing_file_operand(program);

        int status = 0;

        for (int index = optind; index < argc; ++index) {
            if (make_directory(argv[index]) != 0)
                status = 1;
        }

        return status;
    }

    int remaining = argc - optind;
    if (remaining == 0)
        return cu_missing_file_operand(program);

    if (target_directory == NULL && remaining == 1) {
        cu_puts_fd(CU_STDERR, program);

        cu_puts_fd(CU_STDERR, ": missing destination file operand after '");

        cu_puts_fd(CU_STDERR, argv[optind]);

        cu_puts_fd(CU_STDERR, "'\n");

        cu_try_help(program);

        return 1;
    }

    if (target_directory == NULL && no_target_directory && remaining > 2) {
        cu_puts_fd(CU_STDERR, program);

        cu_puts_fd(CU_STDERR, ": extra operand '");

        cu_puts_fd(CU_STDERR, argv[optind + 2]);

        cu_puts_fd(CU_STDERR, "'\n");

        cu_try_help(program);

        return 1;
    }

    const char* destination = NULL;

    if (target_directory == NULL) {
        destination = argv[argc - 1];

        --remaining;

        if (remaining > 1) {
            struct stat info;

            if (stat(destination, &info) < 0 || !S_ISDIR(info.st_mode)) {
                cu_puts_fd(CU_STDERR, program);

                cu_puts_fd(CU_STDERR, ": target '");

                cu_puts_fd(CU_STDERR, destination);

                cu_puts_fd(CU_STDERR, "': Not a directory\n");

                return 1;
            }
        }
    }
    else {
        struct stat info;

        if (stat(target_directory, &info) < 0)
            return fail("cannot access", target_directory);

        if (!S_ISDIR(info.st_mode)) {
            errno = ENOTDIR;

            return fail("cannot access", target_directory);
        }
    }

    int status = 0;

    for (int index = optind; index < optind + remaining; ++index) {
        if (install_file(argv[index],
                         destination != NULL ? destination : target_directory) != 0)
            status = 1;
    }

    return status;
}
