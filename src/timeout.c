#include "common.h"
#include "duration.h"
#include <sys/wait.h>

#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <strings.h>
#include <time.h>

enum {
    TIMEOUT_EXIT_TIMED_OUT  = 124,
    TIMEOUT_EXIT_FAILURE    = 125,
    TIMEOUT_EXIT_CANNOT_RUN = 126,
    TIMEOUT_EXIT_NOT_FOUND  = 127,
};

static volatile sig_atomic_t forwarded_signal;

static void forward_handler(int signal_number) {
    forwarded_signal = signal_number;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'k', "kill-after", "DURATION",
         "also send a KILL signal if COMMAND is still "
         "running\nafter DURATION"},
        {'s', "signal", "SIGNAL", "specify the signal to be sent on timeout"},
        {'v', "verbose", NULL, "diagnose to stderr any signal sent upon timeout"},
        {0, "preserve-status", NULL,
         "exit with the same status as COMMAND, even when the\n"
         "                          command times out"},
        {0, "foreground", NULL,
         "allow COMMAND to read from the TTY and get TTY signals;\n"
         "                          in this mode children of COMMAND will not be\n"
         "                          timed out"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "timeout", "[OPTION] DURATION COMMAND [ARG]...",
        "Start COMMAND, and kill it if still running after DURATION.\n"
        "DURATION is a number with an optional s, m, h or d suffix (seconds,\n"
        "minutes, hours or days); fractions are accepted.  The default signal is\n"
        "TERM.  Exit status 124 marks a timeout, 125 a timeout failure, and\n"
        "126/127 a COMMAND that could not be run or found.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("timeout", "[OPTION] DURATION COMMAND [ARG]...");

    return TIMEOUT_EXIT_FAILURE;
}

static const struct {
    const char* name;
    int         number;
} signal_names[] = {
    {"HUP", SIGHUP},   {"INT", SIGINT},     {"QUIT", SIGQUIT}, {"KILL", SIGKILL},
    {"TERM", SIGTERM}, {"USR1", SIGUSR1},   {"USR2", SIGUSR2}, {"ALRM", SIGALRM},
    {"CONT", SIGCONT}, {"STOP", SIGSTOP},   {"TSTP", SIGTSTP}, {"PIPE", SIGPIPE},
    {"CHLD", SIGCHLD}, {"WINCH", SIGWINCH},
};

static int parse_signal(const char* text) {
    if (text == NULL || text[0] == '\0')
        return -1;

    if (text[0] >= '0' && text[0] <= '9') {
        char* end = NULL;

        long number = strtol(text, &end, 10);

        if (end != text && *end == '\0' && number > 0 && number < NSIG)
            return (int) number;

        return -1;
    }

    const char* name = text;

    if (strncasecmp(name, "SIG", 3) == 0)
        name += 3;

    for (size_t index = 0; index < sizeof signal_names / sizeof signal_names[0];
         ++index) {
        if (strcasecmp(name, signal_names[index].name) == 0)
            return signal_names[index].number;
    }

    return -1;
}

static const char* signal_name(int signal_number) {
    static char unknown[16];

    for (size_t index = 0; index < sizeof signal_names / sizeof signal_names[0];
         ++index) {
        if (signal_names[index].number == signal_number)
            return signal_names[index].name;
    }

    snprintf(unknown, sizeof unknown, "%d", signal_number);

    return unknown;
}

static int compare(const struct timespec* now, const struct timespec* deadline) {
    if (now->tv_sec != deadline->tv_sec)
        return now->tv_sec > deadline->tv_sec;

    return now->tv_nsec >= deadline->tv_nsec;
}

static void add(struct timespec* value, const struct timespec* duration) {
    value->tv_sec += duration->tv_sec;
    value->tv_nsec += duration->tv_nsec;

    if (value->tv_nsec >= 1000000000L) {
        value->tv_nsec -= 1000000000L;

        ++value->tv_sec;
    }
}

static int command_status(int status) {
    if (WIFEXITED(status))
        return WEXITSTATUS(status);

    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);

    return TIMEOUT_EXIT_FAILURE;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"kill-after", required_argument, NULL, 'k'},
        {"signal", required_argument, NULL, 's'},
        {"verbose", no_argument, NULL, 'v'},
        {"preserve-status", no_argument, NULL, 1000},
        {"foreground", no_argument, NULL, 1001},
        {"help", no_argument, NULL, 1002},
        {"version", no_argument, NULL, 1003},
        {NULL, 0, NULL, 0},
    };

    int preserve_status = 0;
    int foreground      = 0;
    int verbose         = 0;
    int timeout_signal  = SIGTERM;

    const char* kill_after_text = NULL;

    optind = 0;

    int option;

    while ((option = getopt_long(argc, argv, "k:s:v", long_options, NULL)) != -1) {
        switch (option) {
        case 'k':
            kill_after_text = optarg;

            break;
        case 's':
            timeout_signal = parse_signal(optarg);
            if (timeout_signal < 0) {
                char message[256];

                snprintf(message, sizeof message, "'%s' is not a valid signal", optarg);

                return cu_error("timeout", message);
            }

            break;
        case 'v':
            verbose = 1;

            break;
        case 1000:
            preserve_status = 1;

            break;
        case 1001:
            foreground = 1;

            break;
        case 1002:
            return print_help();
        case 1003:
            return cu_tool_version("timeout");
        default:
            return usage();
        }
    }

    if (optind == argc) {
        cu_puts_fd(CU_STDERR, "timeout: missing operand\n");
        cu_try_help("timeout");

        return TIMEOUT_EXIT_FAILURE;
    }

    struct timespec duration;

    int duration_infinite = 0;

    if (cu_parse_duration(argv[optind], &duration, &duration_infinite) != 0) {
        char message[256];

        snprintf(message, sizeof message, "invalid time interval '%s'", argv[optind]);

        return cu_error("timeout", message);
    }

    struct timespec kill_after = {0, 0};

    int kill_after_infinite = 0;

    if (kill_after_text != NULL &&
        cu_parse_duration(kill_after_text, &kill_after, &kill_after_infinite) != 0) {
        char message[256];

        snprintf(message, sizeof message, "invalid time interval '%s'", kill_after_text);

        return cu_error("timeout", message);
    }

    if (optind + 1 == argc) {
        cu_puts_fd(CU_STDERR, "timeout: missing operand\n");
        cu_try_help("timeout");

        return TIMEOUT_EXIT_FAILURE;
    }

    char** command = &argv[optind + 1];

    pid_t child = fork();

    if (child < 0) {
        (void) cu_error("timeout", strerror(errno));

        return TIMEOUT_EXIT_FAILURE;
    }

    if (child == 0) {
        if (!foreground)
            (void) setpgid(0, 0);

        execvp(command[0], command);

        int saved = errno;

        char message[512];

        snprintf(message, sizeof message, "failed to run command '%s': %s\n", command[0],
                 strerror(saved));

        cu_puts_fd(CU_STDERR, message);

        _exit(saved == ENOENT || saved == ENOTDIR ? TIMEOUT_EXIT_NOT_FOUND
                                                  : TIMEOUT_EXIT_CANNOT_RUN);
    }

    pid_t kill_target = child;

    if (!foreground && setpgid(child, child) == 0)
        kill_target = -child;

    struct sigaction action;

    memset(&action, 0, sizeof action);

    action.sa_handler = forward_handler;

    sigemptyset(&action.sa_mask);

    (void) sigaction(SIGINT, &action, NULL);
    (void) sigaction(SIGTERM, &action, NULL);
    (void) sigaction(SIGQUIT, &action, NULL);
    (void) sigaction(SIGHUP, &action, NULL);

    struct timespec started;

    if (clock_gettime(CLOCK_MONOTONIC, &started) != 0)
        started = (struct timespec){0, 0};

    struct timespec deadline = started;

    add(&deadline, &duration);

    struct timespec kill_deadline = {0, 0};

    int timed_out    = 0;
    int kill_pending = 0;
    int waited       = 0;
    int status       = 0;

    for (;;) {
        int child_status = 0;

        pid_t done = waitpid(child, &child_status, WNOHANG);

        if (done == child) {
            status = child_status;
            waited = 1;

            break;
        }

        if (done < 0 && errno != EINTR)
            break;

        struct timespec now;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
            now = started;

        if (!timed_out && !duration_infinite && compare(&now, &deadline)) {
            timed_out = 1;

            if (verbose) {
                char message[512];

                snprintf(message, sizeof message,
                         "timeout: sending signal %s to command '%s'\n",
                         signal_name(timeout_signal), command[0]);
                cu_puts_fd(CU_STDERR, message);
            }

            if (kill(kill_target, timeout_signal) != 0 && errno == ESRCH)
                (void) kill(child, timeout_signal);

            if (kill_after_text != NULL && !kill_after_infinite) {
                kill_deadline = now;

                add(&kill_deadline, &kill_after);

                kill_pending = 1;
            }
        }

        if (kill_pending && compare(&now, &kill_deadline)) {
            kill_pending = 0;

            if (verbose) {
                char message[512];

                snprintf(message, sizeof message,
                         "timeout: sending signal KILL to command '%s'\n", command[0]);
                cu_puts_fd(CU_STDERR, message);
            }

            if (kill(kill_target, SIGKILL) != 0 && errno == ESRCH)
                (void) kill(child, SIGKILL);
        }

        if (forwarded_signal != 0) {
            int received = forwarded_signal;

            forwarded_signal = 0;

            (void) kill(kill_target, received);
        }

        struct timespec slice = {0, 10 * 1000 * 1000};

        (void) nanosleep(&slice, NULL);
    }

    if (!waited)
        return TIMEOUT_EXIT_FAILURE;

    if (timed_out) {
        if (preserve_status)
            return command_status(status);

        if (WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL)
            return 128 + SIGKILL;

        return TIMEOUT_EXIT_TIMED_OUT;
    }

    return command_status(status);
}
