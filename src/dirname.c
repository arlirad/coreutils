#include "common.h"

#include <string.h>

static int all_slashes(const char* value) {
    if (value[0] == '\0')
        return 0;

    for (const char* cursor = value; *cursor != '\0'; ++cursor) {
        if (*cursor != '/')
            return 0;
    }

    return 1;
}

static int print_dirname(const char* value, char terminator) {
    if (all_slashes(value))
        return cu_puts("/") < 0 || cu_write_all(CU_STDOUT, &terminator, 1) < 0;

    size_t end = strlen(value);

    while (end != 0 && value[end - 1] == '/') {
        --end;
    }

    size_t slash = end;

    while (slash != 0 && value[slash - 1] != '/') {
        --slash;
    }

    if (slash == 0)
        return cu_puts(".") < 0 || cu_write_all(CU_STDOUT, &terminator, 1) < 0;

    while (slash > 1 && value[slash - 1] == '/') {
        --slash;
    }

    return cu_write_all(CU_STDOUT, value, slash) < 0 ||
           cu_write_all(CU_STDOUT, &terminator, 1) < 0;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"zero", no_argument, NULL, 'z'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int zero = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "zh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "zh", long_options, NULL)) != -1) {
        switch (option) {
        case 'z':
            zero = 1;

            break;
        case 'h':
            return cu_help_options(
                "dirname", "NAME...", "Print the directory component of each NAME.",
                (const cu_option[]){{'z', "zero", NULL, "end each output line with NUL"},
                                    {'h', "help", NULL, "display this help and exit"},
                                    {0, "version", NULL,
                                     "output version information "
                                     "and exit"}},
                3);
        case 'V':
            return cu_tool_version("dirname");
        default:
            return cu_usage("dirname", "NAME...");
        }
    }

    if (optind == argc)
        return cu_usage("dirname", "NAME...");

    const char terminator = zero ? '\0' : '\n';
    int        status     = 0;

    for (int index = optind; index < argc; ++index) {
        status |= print_dirname(argv[index], terminator);
    }

    return status;
}
