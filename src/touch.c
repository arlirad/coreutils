#include "common.h"
#include <sys/stat.h>

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>

enum {
    TIME_OMIT = 0,
    TIME_NOW,
    TIME_EXPLICIT,
};

typedef struct {
    int             kind;
    struct timespec value;
} touch_time;

static int        no_create;
static int        no_dereference;
static touch_time explicit_time;
static int        date_given;

static touch_time access_time = {TIME_NOW, {0, 0}};
static touch_time modify_time = {TIME_NOW, {0, 0}};

static int parse_clock(const char* text, int* hour, int* minute, int* second) {
    if (sscanf(text, "%d:%d:%d", hour, minute, second) == 3)
        return 0;

    *second = 0;

    return sscanf(text, "%d:%d", hour, minute) == 2 ? 0 : -1;
}

/* A deliberately small subset of the date grammar: @seconds, now/today/
 * yesterday/tomorrow, YYYY-MM-DD[ T]HH:MM[:SS], and HH:MM[:SS] (today). */
static int parse_date(const char* text, struct timespec* result) {
    if (text[0] == '@') {
        errno = 0;

        char* end = NULL;

        long long seconds = strtoll(text + 1, &end, 10);

        if (errno != 0 || end == text + 1)
            return -1;

        long nanoseconds = 0;

        if (*end == '.') {
            long scale = 100000000;

            for (++end; *end >= '0' && *end <= '9'; ++end) {
                nanoseconds += (*end - '0') * scale;
                scale /= 10;
            }
        }

        if (*end != '\0')
            return -1;

        result->tv_sec  = (time_t) seconds;
        result->tv_nsec = nanoseconds;

        return 0;
    }

    struct timespec now;

    if (clock_gettime(CLOCK_REALTIME, &now) < 0)
        return -1;

    if (strcmp(text, "now") == 0 || strcmp(text, "today") == 0) {
        *result = now;

        return 0;
    }

    if (strcmp(text, "yesterday") == 0 || strcmp(text, "tomorrow") == 0) {
        *result = now;
        result->tv_sec += strcmp(text, "yesterday") == 0 ? -86400 : 86400;
        result->tv_nsec = 0;

        return 0;
    }

    struct tm parts;

    if (localtime_r(&now.tv_sec, &parts) == NULL)
        return -1;

    int year   = 0;
    int month  = 0;
    int day    = 0;
    int hour   = 0;
    int minute = 0;
    int second = 0;

    int fields = sscanf(text, "%d-%d-%d%*1[ T]%d:%d:%d", &year, &month, &day, &hour,
                        &minute, &second);

    if (fields >= 3 && year > 0) {
        /* A bare date means midnight. */
    }
    else if (parse_clock(text, &hour, &minute, &second) == 0) {
        year  = parts.tm_year + 1900;
        month = parts.tm_mon + 1;
        day   = parts.tm_mday;
    }
    else {
        return -1;
    }

    struct tm value = {0};

    value.tm_year  = year - 1900;
    value.tm_mon   = month - 1;
    value.tm_mday  = day;
    value.tm_hour  = hour;
    value.tm_min   = minute;
    value.tm_sec   = second;
    value.tm_isdst = -1;

    time_t seconds = mktime(&value);

    if (seconds == (time_t) -1)
        return -1;

    result->tv_sec  = seconds;
    result->tv_nsec = 0;

    return 0;
}

/* [[CC]YY]MMDDhhmm[.ss] */
static int parse_stamp(const char* text, struct timespec* result) {
    char digits[16];

    size_t length = 0;
    int    second = 0;

    while (*text != '\0' && *text != '.') {
        if (*text < '0' || *text > '9' || length + 1 >= sizeof digits)
            return -1;

        digits[length++] = *text++;
    }

    digits[length] = '\0';

    if (*text == '.') {
        ++text;

        if (text[0] < '0' || text[0] > '9' || text[1] < '0' || text[1] > '9')
            return -1;

        second = (text[0] - '0') * 10 + (text[1] - '0');
        text += 2;

        if (*text != '\0' || second > 60)
            return -1;
    }

    struct timespec now;

    if (clock_gettime(CLOCK_REALTIME, &now) < 0)
        return -1;

    struct tm parts;

    if (localtime_r(&now.tv_sec, &parts) == NULL)
        return -1;

    int year = parts.tm_year + 1900;

    const char* cursor = digits;

    if (length == 8) {
        /* MMDDhhmm, this year */
    }
    else if (length == 10) {
        int short_year = (cursor[0] - '0') * 10 + (cursor[1] - '0');

        year = short_year < 69 ? 2000 + short_year : 1900 + short_year;
        cursor += 2;
    }
    else if (length == 12) {
        year = 0;

        for (int index = 0; index < 4; ++index) {
            year = year * 10 + (cursor[index] - '0');
        }

        cursor += 4;
    }
    else {
        return -1;
    }

    int month  = (cursor[0] - '0') * 10 + (cursor[1] - '0');
    int day    = (cursor[2] - '0') * 10 + (cursor[3] - '0');
    int hour   = (cursor[4] - '0') * 10 + (cursor[5] - '0');
    int minute = (cursor[6] - '0') * 10 + (cursor[7] - '0');

    struct tm value = {0};

    value.tm_year  = year - 1900;
    value.tm_mon   = month - 1;
    value.tm_mday  = day;
    value.tm_hour  = hour;
    value.tm_min   = minute;
    value.tm_sec   = second;
    value.tm_isdst = -1;

    time_t seconds = mktime(&value);

    if (seconds == (time_t) -1)
        return -1;

    result->tv_sec  = seconds;
    result->tv_nsec = 0;

    return 0;
}

static int update_times(const char* path) {
    struct timespec times[2];

    times[0] =
        access_time.kind == TIME_EXPLICIT
            ? access_time.value
            : (struct timespec){0, access_time.kind == TIME_NOW ? UTIME_NOW : UTIME_OMIT};
    times[1] =
        modify_time.kind == TIME_EXPLICIT
            ? modify_time.value
            : (struct timespec){0, modify_time.kind == TIME_NOW ? UTIME_NOW : UTIME_OMIT};

    if (utimensat(AT_FDCWD, path, times, no_dereference ? AT_SYMLINK_NOFOLLOW : 0) == 0)
        return 0;

    if (errno != EINVAL)
        return -1;

    /* A kernel without UTIME_OMIT/UTIME_NOW: resolve the halves here. */
    struct stat     info;
    struct timespec now;

    if ((no_dereference ? lstat(path, &info) : stat(path, &info)) < 0 ||
        clock_gettime(CLOCK_REALTIME, &now) < 0)
        return -1;

    for (int index = 0; index < 2; ++index) {
        if (times[index].tv_nsec == UTIME_NOW)
            times[index] = now;
        else if (times[index].tv_nsec == UTIME_OMIT)
            times[index] = index == 0 ? info.st_atim : info.st_mtim;
    }

    return utimensat(AT_FDCWD, path, times, no_dereference ? AT_SYMLINK_NOFOLLOW : 0);
}

static int touch_one(const char* path) {
    struct stat info;

    int exists = (no_dereference ? lstat(path, &info) : stat(path, &info)) == 0;

    if (!exists && errno != ENOENT)
        return cu_error("touch", strerror(errno));

    if (!exists) {
        if (no_create)
            return 0;

        int fd = open(path, O_WRONLY | O_CREAT, 0666);
        if (fd < 0)
            return cu_error("touch", strerror(errno));

        if (close(fd) < 0)
            return cu_error("touch", strerror(errno));
    }

    if (update_times(path) < 0)
        return cu_error("touch", strerror(errno));

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'a', NULL, NULL, "change only the access time"},
        {'c', "no-create", NULL, "do not create any files"},
        {'d', "date", "STRING", "parse STRING and use it instead of current time"},
        {'f', NULL, NULL, "(ignored)"},
        {'m', NULL, NULL, "change only the modification time"},
        {'r', "reference", "FILE", "use this file's times instead of current time"},
        {'t', "stamp", "STAMP", "use [[CC]YY]MMDDhhmm[.ss] instead of current time"},
        {'h', "no-dereference", NULL,
         "affect each symbolic link instead of any\n"
         "                          referenced file"},
        {0, "time", "WORD",
         "change only the given type of time: atime, access, use,\n"
         "                          mtime, modify"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("touch", "[OPTION]... FILE...",
                           "Update the access and modification times of each FILE "
                           "to the current time.\n"
                           "A FILE argument that does not exist is created empty.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"no-create", no_argument, NULL, 'c'},
        {"date", required_argument, NULL, 'd'},
        {"reference", required_argument, NULL, 'r'},
        {"stamp", required_argument, NULL, 't'},
        {"no-dereference", no_argument, NULL, 'h'},
        {"time", required_argument, NULL, 1000},
        {"help", no_argument, NULL, 1001},
        {"version", no_argument, NULL, 1002},
        {NULL, 0, NULL, 0},
    };

    int want_access = 0;
    int want_modify = 0;
    int want_time   = 0;

    no_create          = 0;
    no_dereference     = 0;
    date_given         = 0;
    explicit_time.kind = TIME_EXPLICIT;
    access_time        = (touch_time){TIME_NOW, {0, 0}};
    modify_time        = (touch_time){TIME_NOW, {0, 0}};

    optind = 0;

    cu_permute_arguments(argc, argv, "acd:fmr:t:h", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "acd:fmr:t:h", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            want_access = 1;

            break;
        case 'm':
            want_modify = 1;

            break;
        case 'c':
            no_create = 1;

            break;
        case 'f':
            break; /* ignored, for compatibility */
        case 'h':
            no_dereference = 1;

            break;
        case 'd':
            if (parse_date(optarg, &explicit_time.value) != 0)
                return cu_error("touch", "invalid date format");

            date_given = 1;
            want_time  = 1;

            break;
        case 't':
            if (parse_stamp(optarg, &explicit_time.value) != 0)
                return cu_error("touch", "invalid date format");

            date_given = 1;
            want_time  = 1;

            break;
        case 'r': {
            struct stat info;

            if (stat(optarg, &info) < 0)
                return cu_error("touch", strerror(errno));

            access_time = (touch_time){TIME_EXPLICIT, info.st_atim};
            modify_time = (touch_time){TIME_EXPLICIT, info.st_mtim};

            want_time = 1;

            break;
        }
        case 1000:
            if (strcmp(optarg, "atime") == 0 || strcmp(optarg, "access") == 0 ||
                strcmp(optarg, "use") == 0) {
                want_access = 1;
                want_modify = 0;
            }
            else if (strcmp(optarg, "mtime") == 0 || strcmp(optarg, "modify") == 0) {
                want_access = 0;
                want_modify = 1;
            }
            else {
                return cu_error("touch", "invalid argument to --time");
            }

            break;
        case 1001:
            return print_help();
        case 1002:
            return cu_tool_version("touch");
        default:
            return cu_usage("touch", "[OPTION]... FILE...");
        }
    }

    if (!want_access && !want_modify) {
        want_access = 1;
        want_modify = 1;
    }

    if (date_given) {
        if (want_access)
            access_time = explicit_time;

        if (want_modify)
            modify_time = explicit_time;
    }
    else if (want_time) {
        /* --time without -d/-t/-r keeps the current time for that field. */
    }

    if (!want_access)
        access_time = (touch_time){TIME_OMIT, {0, 0}};

    if (!want_modify)
        modify_time = (touch_time){TIME_OMIT, {0, 0}};

    if (optind == argc)
        return cu_missing_file_operand("touch");

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        status |= touch_one(argv[index]);
    }

    return status;
}
