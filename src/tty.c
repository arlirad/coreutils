#include "common.h"

#include <getopt.h>

static int print_help(void) {
    static const cu_option options[] = {
        {'s', "silent", NULL, "print nothing, only return an exit status"},
        {'q', "quiet", NULL, "print nothing, only return an exit status"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("tty", "[OPTION]...",
                           "Print the file name of the terminal connected to standard "
                           "input.\nExit status is 0 if standard input is a terminal, 1 "
                           "otherwise.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"silent", no_argument, NULL, 's'},
        {"quiet", no_argument, NULL, 'q'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int silent = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "sq", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "sq", long_options, NULL)) != -1) {
        switch (option) {
        case 's':
        case 'q':
            silent = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("tty");
        default:
            return cu_usage("tty", "[OPTION]...");
        }
    }

    if (optind != argc)
        return cu_usage("tty", "[OPTION]...");

    if (!isatty(CU_STDIN)) {
        if (!silent)
            cu_puts("not a tty\n");

        return 1;
    }

    const char* name = ttyname(CU_STDIN);
    if (name == NULL) {
        if (!silent)
            cu_puts("not a tty\n");

        return 1;
    }

    if (!silent && (cu_puts(name) < 0 || cu_puts("\n") < 0))
        return 1;

    return 0;
}
