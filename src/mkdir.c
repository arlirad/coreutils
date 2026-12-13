#include <astia/utils/mode.h>

#include "common.h"
#include <sys/stat.h>

#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* program = "mkdir";
static int         verbose;
static mode_t      requested_mode;
static int         mode_given;

/* Written in pieces: a path may be longer than PATH_MAX and must not
 * truncate the diagnostic. */
static void report(const char* path) {
    cu_puts_fd(CU_STDERR, program);
    cu_puts_fd(CU_STDERR, ": cannot create directory '");
    cu_puts_fd(CU_STDERR, path);
    cu_puts_fd(CU_STDERR, "': ");
    cu_puts_fd(CU_STDERR, strerror(errno));
    cu_puts_fd(CU_STDERR, "\n");
}

static void announce(const char* path) {
    if (!verbose)
        return;

    cu_puts_fd(CU_STDOUT, program);
    cu_puts_fd(CU_STDOUT, ": created directory '");
    cu_puts_fd(CU_STDOUT, path);
    cu_puts_fd(CU_STDOUT, "'\n");
}

/* Apply -m to the directory just created, if it was requested. */
static int finish(const char* path) {
    announce(path);

    if (!mode_given)
        return 0;

    if (chmod(path, requested_mode) < 0) {
        cu_puts_fd(CU_STDERR, program);
        cu_puts_fd(CU_STDERR, ": cannot set mode of '");
        cu_puts_fd(CU_STDERR, path);
        cu_puts_fd(CU_STDERR, "': ");
        cu_puts_fd(CU_STDERR, strerror(errno));
        cu_puts_fd(CU_STDERR, "\n");

        return 1;
    }

    return 0;
}

static int make_parents(const char* path) {
    size_t length = strlen(path);
    if (length == 0) {
        errno = ENOENT;

        report(path);

        return 1;
    }

    if (length >= PATH_MAX) {
        errno = ENAMETOOLONG;

        report(path);

        return 1;
    }

    char* parent = (char*) malloc(length + 1);
    if (parent == 0)
        return cu_error("mkdir", "out of memory");

    memcpy(parent, path, length + 1);

    int status = 0;

    for (size_t i = 1; i < length; ++i) {
        if (parent[i] != '/')
            continue;

        parent[i] = '\0';

        if (parent[0] != '\0') {
            if (mkdir(parent, 0777) < 0) {
                if (errno != EEXIST) {
                    report(parent);

                    status = 1;

                    parent[i] = '/';

                    goto done;
                }

                struct stat info;

                if (stat(parent, &info) < 0 || !S_ISDIR(info.st_mode)) {
                    errno = ENOTDIR;

                    report(parent);

                    status = 1;

                    parent[i] = '/';

                    goto done;
                }
            }
            else {
                announce(parent);
            }
        }

        parent[i] = '/';
    }

    if (mkdir(parent, 0777) < 0) {
        if (errno != EEXIST) {
            report(parent);

            status = 1;
        }
        else {
            struct stat info;

            if (stat(parent, &info) < 0 || !S_ISDIR(info.st_mode)) {
                errno = ENOTDIR;

                report(parent);

                status = 1;
            }
        }
    }
    else {
        status = finish(parent);
    }

done:
    free(parent);

    return status;
}

static int make_one(const char* path) {
    if (mkdir(path, 0777) < 0) {
        report(path);

        return 1;
    }

    return finish(path);
}

static int print_help(void) {
    static const cu_option options[] = {
        {'m', "mode", "MODE", "set file mode (as in chmod), not a=rwx - umask"},
        {'p', "parents", NULL, "no error if existing, make parent directories as needed"},
        {'v', "verbose", NULL, "print a message for each created directory"},
        {'Z', "context", "[=CTX]",
         "set the SELinux security context of each created\n"
         "                          directory to CTX"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("mkdir", "[OPTION]... DIRECTORY...",
                           "Create the DIRECTORY(ies), if they do not already exist.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("mkdir", "[OPTION]... DIRECTORY...");

    return 1;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"mode", required_argument, NULL, 'm'},
        {"parents", no_argument, NULL, 'p'},
        {"verbose", no_argument, NULL, 'v'},
        {"context", optional_argument, NULL, 'Z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int parents = 0;

    if (argc > 0 && argv[0] != NULL)
        program = argv[0];

    optind = 0;

    cu_permute_arguments(argc, argv, "m:pvZh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "m:pvZh", long_options, NULL)) != -1) {
        switch (option) {
        case 'm':
            if (cu_parse_mode(optarg, 0777, 1, &requested_mode) != 0) {
                char message[256];

                int length =
                    snprintf(message, sizeof message, "invalid mode '%s'", optarg);

                if (length > 0)
                    cu_puts_fd(CU_STDERR, message);

                return 1;
            }

            mode_given = 1;

            break;
        case 'p':
            parents = 1;

            break;
        case 'v':
            verbose = 1;

            break;
        case 'Z':
            /* SELinux contexts do not exist here; the standard tool is a
             * no-op too when the kernel has no SELinux. */
            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("mkdir");
        default:
            return usage();
        }
    }

    int status   = 0;
    int operands = 0;

    for (int index = optind; index < argc; ++index) {
        ++operands;

        status |= parents ? make_parents(argv[index]) : make_one(argv[index]);
    }

    return operands == 0 ? cu_missing_operand("mkdir") : status;
}
