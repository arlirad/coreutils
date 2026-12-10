#include "common.h"

#include <limits.h>
#include <stdlib.h>

#define CU_PWD_CWD_LIMIT (4 * PATH_MAX)

static int print_cwd(void) {
    size_t capacity = PATH_MAX;

    char* cwd = malloc(capacity);
    if (cwd == 0)
        return cu_error("pwd", "out of memory");

    for (;;) {
        if (getcwd(cwd, capacity) != 0)
            break;

        if (errno != ERANGE || capacity >= CU_PWD_CWD_LIMIT) {
            int status = cu_error("pwd", errno == ERANGE ? strerror(ENAMETOOLONG)
                                                         : strerror(errno));

            free(cwd);

            return status;
        }

        size_t next = capacity * 2 < CU_PWD_CWD_LIMIT ? capacity * 2 : CU_PWD_CWD_LIMIT;

        char* grown = realloc(cwd, next);
        if (grown == 0) {
            free(cwd);

            return cu_error("pwd", "out of memory");
        }

        cwd      = grown;
        capacity = next;
    }

    int status = cu_puts(cwd) < 0 || cu_puts("\n") < 0;

    free(cwd);

    return status;
}

int main(int argc, char** argv) {
    static const cu_option options[] = {
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    if (argc == 2 && cu_is_help(argv[1]))
        return cu_help_options("pwd", "",
                               "Print the name of the current working directory.",
                               options, sizeof options / sizeof options[0]);

    if (argc == 2 && cu_is_version(argv[1]))
        return cu_tool_version("pwd");

    if (argc != 1)
        return cu_usage("pwd", "");

    return print_cwd();
}
