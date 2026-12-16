#include "common.h"

#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    NOHUP_EXIT_CANCELED       = 125,
    NOHUP_EXIT_CANNOT_EXECUTE = 126,
    NOHUP_EXIT_NOT_FOUND      = 127,
};

static int print_help(void) {
    static const cu_option options[] = {
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "nohup", "COMMAND [ARG]...",
        "Run COMMAND with hangup signals ignored, so it keeps running after the\n"
        "terminal is closed.  When standard output is a terminal it is appended to\n"
        "'nohup.out' (or $HOME/nohup.out when the current directory is not\n"
        "writable), standard error is sent to standard output, and standard input\n"
        "is read from /dev/null.",
        options, sizeof options / sizeof options[0]);
}

/* Append standard output to nohup.out, preferring the current directory and
 * falling back to $HOME.  Returns the file that was opened, or NULL. */
static const char* redirect_output(void) {
    static char path[1024];

    int fd = open("nohup.out", O_WRONLY | O_CREAT | O_APPEND, 0666);

    if (fd < 0) {
        const char* home = getenv("HOME");

        if (home == NULL || home[0] == '\0')
            return NULL;

        snprintf(path, sizeof path, "%s/nohup.out", home);

        fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0666);
        if (fd < 0)
            return NULL;

        if (dup2(fd, CU_STDOUT) < 0) {
            close(fd);

            return NULL;
        }

        if (fd != CU_STDOUT)
            close(fd);

        return path;
    }

    if (dup2(fd, CU_STDOUT) < 0) {
        close(fd);

        return NULL;
    }

    if (fd != CU_STDOUT)
        close(fd);

    return "nohup.out";
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"help", no_argument, NULL, 1000},
        {"version", no_argument, NULL, 1001},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    int option;

    while ((option = getopt_long(argc, argv, "", long_options, NULL)) != -1) {
        switch (option) {
        case 1000:
            return print_help();
        case 1001:
            return cu_tool_version("nohup");
        default:
            cu_try_help("nohup");

            return NOHUP_EXIT_CANCELED;
        }
    }

    if (optind == argc) {
        cu_puts_fd(CU_STDERR, "nohup: missing operand\n");
        cu_try_help("nohup");

        return NOHUP_EXIT_CANCELED;
    }

    /* An ignored disposition survives exec, which is what the command
     * inherits; a caught one would be reset. */
    (void) signal(SIGHUP, SIG_IGN);

    int output_is_tty = isatty(CU_STDOUT);
    int input_is_tty  = isatty(CU_STDIN);

    const char* output_name = NULL;

    if (output_is_tty) {
        output_name = redirect_output();
        if (output_name == NULL) {
            cu_puts_fd(CU_STDERR, "nohup: failed to open 'nohup.out'\n");

            return NOHUP_EXIT_CANCELED;
        }
    }

    if (input_is_tty) {
        int fd = open("/dev/null", O_RDONLY);
        if (fd >= 0) {
            (void) dup2(fd, CU_STDIN);

            if (fd != CU_STDIN)
                close(fd);
        }
    }

    char message[1100];

    if (output_is_tty && input_is_tty)
        snprintf(message, sizeof message,
                 "nohup: ignoring input and appending output to '%s'\n", output_name);
    else if (output_is_tty)
        snprintf(message, sizeof message, "nohup: appending output to '%s'\n",
                 output_name);
    else if (input_is_tty)
        snprintf(message, sizeof message, "nohup: ignoring input\n");
    else
        message[0] = '\0';

    if (message[0] != '\0')
        cu_puts_fd(CU_STDERR, message);

    if (isatty(CU_STDERR))
        (void) dup2(CU_STDOUT, CU_STDERR);

    execvp(argv[optind], &argv[optind]);

    int saved = errno;

    snprintf(message, sizeof message, "nohup: failed to run command '%s': %s\n",
             argv[optind], strerror(saved));
    cu_puts_fd(CU_STDERR, message);

    return saved == ENOENT || saved == ENOTDIR ? NOHUP_EXIT_NOT_FOUND
                                               : NOHUP_EXIT_CANNOT_EXECUTE;
}
