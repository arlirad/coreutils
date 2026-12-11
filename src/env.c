#include "common.h"

#include <stdlib.h>
#include <string.h>

extern char** environ;

enum { ENV_EXIT_CANCELED = 125, ENV_EXIT_CANNOT_EXECUTE = 126, ENV_EXIT_NOT_FOUND = 127 };

static int env_usage(void) {
    (void) cu_usage("env", "[--sorted] [NAME=VALUE]... [COMMAND [ARG]...]");

    return ENV_EXIT_CANCELED;
}

static int env_failure(const char* detail) {
    (void) cu_error("env", detail);

    return ENV_EXIT_CANCELED;
}

static int compare_entries(const void* lhs, const void* rhs) {
    const char* const* left  = (const char* const*) lhs;
    const char* const* right = (const char* const*) rhs;

    return strcmp(*left, *right);
}

static int clear_environment(void) {
    char name[256];

    while (environ != 0 && environ[0] != 0) {
        const char* equals = strchr(environ[0], '=');

        size_t length = equals != 0 ? (size_t) (equals - environ[0]) : strlen(environ[0]);

        if (length + 1 > sizeof name) {
            errno = ENAMETOOLONG;

            return -1;
        }

        memcpy(name, environ[0], length);

        name[length] = '\0';

        if (unsetenv(name) != 0)
            return -1;
    }

    return 0;
}

int main(int argc, char** argv) {
    if (argc == 2 && cu_is_help(argv[1]))
        return cu_help("env", "[--sorted] [NAME=VALUE]... [COMMAND [ARG]...]",
                       "Print the environment, or run COMMAND with the assignments\n"
                       "applied.  Without --sorted entries keep environ order.\n"
                       "  -s, --sorted  sort entries by the whole NAME=VALUE bytes");

    if (argc == 2 && cu_is_version(argv[1]))
        return cu_tool_version("env");

    int sorted        = 0;
    int null_output   = 0;
    int first_command = 1;

    while (first_command < argc) {
        const char* option = argv[first_command];

        if (strcmp(option, "-s") == 0 || strcmp(option, "--sorted") == 0) {
            sorted = 1;

            ++first_command;

            continue;
        }

        if (strcmp(option, "-i") == 0 || strcmp(option, "--ignore-environment") == 0 ||
            strcmp(option, "-") == 0) {
            if (clear_environment() != 0)
                return env_failure("cannot clear environment");

            ++first_command;

            continue;
        }

        if (strcmp(option, "-0") == 0 || strcmp(option, "--null") == 0) {
            null_output = 1;

            ++first_command;

            continue;
        }

        if (strcmp(option, "-u") == 0 || strcmp(option, "--unset") == 0) {
            if (first_command + 1 >= argc)
                return env_usage();

            if (unsetenv(argv[first_command + 1]) != 0)
                return env_failure("cannot unset environment");

            first_command += 2;

            continue;
        }

        if (strncmp(option, "-u", 2) == 0 && option[2] != '\0') {
            if (unsetenv(option + 2) != 0)
                return env_failure("cannot unset environment");

            ++first_command;

            continue;
        }

        if (strncmp(option, "--unset=", 8) == 0) {
            if (unsetenv(option + 8) != 0)
                return env_failure("cannot unset environment");

            ++first_command;

            continue;
        }

        if (strcmp(option, "-C") == 0 || strcmp(option, "--chdir") == 0) {
            if (first_command + 1 >= argc)
                return env_usage();

            if (chdir(argv[first_command + 1]) != 0)
                return env_failure(strerror(errno));

            first_command += 2;

            continue;
        }

        if (strncmp(option, "-C", 2) == 0 && option[2] != '\0') {
            if (chdir(option + 2) != 0)
                return env_failure(strerror(errno));

            ++first_command;

            continue;
        }

        if (strncmp(option, "--chdir=", 8) == 0) {
            if (chdir(option + 8) != 0)
                return env_failure(strerror(errno));

            ++first_command;

            continue;
        }

        break;
    }

    while (first_command < argc) {
        const char* assignment = argv[first_command];
        const char* equals     = 0;

        if (assignment[0] == '-')
            return env_usage();

        for (const char* p = assignment; *p != '\0'; ++p) {
            if (*p == '=') {
                equals = p;

                break;
            }
        }

        if (equals == 0)
            break;

        if (equals == assignment)
            return env_usage();

        size_t name_length = (size_t) (equals - assignment);

        char* name = (char*) malloc(name_length + 1);
        if (name == 0)
            return env_failure("cannot set environment");

        memcpy(name, assignment, name_length);

        name[name_length] = '\0';

        int set_result = setenv(name, equals + 1, 1);

        free(name);

        if (set_result != 0)
            return env_failure("cannot set environment");

        ++first_command;
    }

    if (first_command == argc) {
        if (environ == 0)
            return 0;

        const char terminator = null_output ? '\0' : '\n';

        if (!sorted) {
            for (char** item = environ; *item != 0; ++item) {
                if (cu_puts(*item) < 0 || cu_puts_fd(CU_STDOUT, "") < 0 ||
                    cu_write_all(CU_STDOUT, &terminator, 1) < 0)
                    return 1;
            }

            return 0;
        }

        size_t count = 0;

        for (char** item = environ; *item != 0; ++item) {
            ++count;
        }

        if (count == 0)
            return 0;

        char** entries = (char**) malloc(count * sizeof *entries);
        if (entries == 0)
            return env_failure("cannot sort environment");

        for (size_t i = 0; i < count; ++i) {
            entries[i] = environ[i];
        }

        qsort(entries, count, sizeof *entries, compare_entries);

        for (size_t i = 0; i < count; ++i) {
            if (cu_puts(entries[i]) < 0 || cu_write_all(CU_STDOUT, &terminator, 1) < 0) {
                free(entries);

                return 1;
            }
        }

        free(entries);

        return 0;
    }

    if (execvp(argv[first_command], &argv[first_command]) < 0)
        return errno == ENOENT || errno == ENOTDIR ? ENV_EXIT_NOT_FOUND
                                                   : ENV_EXIT_CANNOT_EXECUTE;

    return ENV_EXIT_NOT_FOUND;
}
