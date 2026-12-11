#include "common.h"

#include <fcntl.h>
#include <signal.h>

int main(int argc, char** argv) {
    cu_args args;

    cu_args_init(&args, argc, argv);

    int append            = 0;
    int ignore_interrupts = 0;

    const char* value;

    int first_file = argc;

    while ((value = cu_args_next(&args)) != 0) {
        if (cu_is_help(value))
            return cu_help("tee", "[-ai] [FILE]...",
                           "Copy standard input to standard output and FILEs.\n"
                           "  -a, --append            append to the given FILEs\n"
                           "  -i, --ignore-interrupts ignore interrupt signals");

        if (cu_is_version(value))
            return cu_tool_version("tee");

        if (args.options && value[0] == '-' && value[1] != '\0') {
            if (value[1] == '-') {
                if (cu_arg_is(value, 0, "--append")) {
                    append = 1;

                    continue;
                }

                if (cu_arg_is(value, 0, "--ignore-interrupts")) {
                    ignore_interrupts = 1;

                    continue;
                }

                return cu_error("tee", "unknown option");
            }

            int known = 1;

            for (const char* option = value + 1; *option != '\0'; ++option) {
                if (*option == 'a')
                    append = 1;
                else if (*option == 'i')
                    ignore_interrupts = 1;
                else
                    known = 0;
            }

            if (known)
                continue;

            return cu_error("tee", "unknown option");
        }

        first_file = args.index - 1;

        break;
    }

    if (ignore_interrupts)
        (void) signal(SIGINT, SIG_IGN);

    if (argc - first_file > 32)
        return cu_error("tee", "too many output files");

    int fds[32];

    const char* names[32];

    int count  = 0;
    int status = 0;

    for (int i = first_file; i < argc; ++i) {
        int fd = open(argv[i], O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0666);
        if (fd < 0) {
            cu_error("tee", argv[i]);

            status = 1;

            continue;
        }

        fds[count]   = fd;
        names[count] = argv[i];

        ++count;
    }

    char buffer[4096];

    for (;;) {
        long length = cu_read_some(CU_STDIN, buffer, sizeof buffer);
        if (length == 0)
            break;

        if (length < 0) {
            status = 1;

            break;
        }

        if (cu_write_all(CU_STDOUT, buffer, (size_t) length) < 0)
            status = 1;

        for (int i = 0; i < count; ++i) {
            if (cu_write_all(fds[i], buffer, (size_t) length) < 0)
                status = 1;
        }
    }

    for (int i = 0; i < count; ++i) {
        status |= cu_close(fds[i], "tee", names[i]);
    }

    return status;
}
