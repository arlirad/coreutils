#include "common.h"
#include "duration.h"

#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>

static int print_help(void) {
    static const cu_option options[] = {
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("sleep", "NUMBER[SUFFIX]...",
                           "Pause for NUMBER seconds.  SUFFIX may be 's' for "
                           "seconds (the default),\n'm' for minutes, 'h' for hours "
                           "or 'd' for days.  Multiple NUMBER\narguments are added.  "
                           "'inf' waits forever.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    return cu_usage("sleep", "NUMBER[SUFFIX]...");
}

static int subtract(const struct timespec* later, const struct timespec* earlier,
                    struct timespec* result) {
    result->tv_sec  = later->tv_sec - earlier->tv_sec;
    result->tv_nsec = later->tv_nsec - earlier->tv_nsec;

    if (result->tv_nsec < 0) {
        result->tv_nsec += 1000000000L;

        --result->tv_sec;
    }

    return result->tv_sec < 0 || (result->tv_sec == 0 && result->tv_nsec <= 0);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    int option;

    while ((option = getopt_long(argc, argv, "", long_options, NULL)) != -1) {
        switch (option) {
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("sleep");
        default:
            return usage();
        }
    }

    if (optind == argc)
        return cu_missing_operand("sleep");

    struct timespec total = {0, 0};

    int infinite = 0;

    for (int index = optind; index < argc; ++index) {
        struct timespec part;

        int part_infinite;

        if (cu_parse_duration(argv[index], &part, &part_infinite) != 0) {
            char message[256];

            snprintf(message, sizeof message, "invalid time interval '%s'", argv[index]);
            cu_error("sleep", message);
            cu_try_help("sleep");

            return 1;
        }

        if (part_infinite)
            infinite = 1;
        else
            cu_duration_add(&total, &part);
    }

    if (infinite) {
        for (;;) {
            pause();
        }
    }

    struct timespec started;

    if (clock_gettime(CLOCK_MONOTONIC, &started) != 0) {
        while (nanosleep(&total, &total) != 0 && errno == EINTR) {
        }

        return 0;
    }

    struct timespec deadline;

    deadline.tv_sec  = started.tv_sec + total.tv_sec;
    deadline.tv_nsec = started.tv_nsec + total.tv_nsec;

    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_nsec -= 1000000000L;

        ++deadline.tv_sec;
    }

    for (;;) {
        struct timespec now;
        struct timespec remaining;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
            return 0;

        if (subtract(&deadline, &now, &remaining))
            return 0;

        if (nanosleep(&remaining, NULL) == 0)
            return 0;

        if (errno != EINTR)
            return cu_error("sleep", strerror(errno));
    }
}
