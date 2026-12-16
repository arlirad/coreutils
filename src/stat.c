#include "common.h"
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <getopt.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int         follow_links;
static const char* format;

static int print_help(void) {
    static const cu_option options[] = {
        {'L', "dereference", NULL, "follow links"},
        {'c', "format", "FORMAT", "use FORMAT instead of the default output"},
        {'t', "terse", NULL, "print the information in terse form"},
        {0, "printf", "FORMAT",
         "like --format, but interpret backslash escapes,\n"
         "                          and do not output a mandatory\n"
         "                          trailing newline"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "stat", "[OPTION]... FILE...",
        "Display file or file system status.\n"
        "\n"
        "Valid format sequences for files are: %n name, %s size, %f raw mode in\n"
        "hex, %F file type, %a octal permissions, %A symbolic permissions, %u\n"
        "user id, %g group id, %U user name, %G group name, %h hard links, %i\n"
        "inode, %d device number, %D device number in hex, %t major device type\n"
        "in hex, %T minor device type in hex, %b blocks allocated, %B block size,\n"
        "%o optimal I/O size, %x %X access time, %y %Y modification time, %z %Z\n"
        "change time, %w %W birth time.",
        options, sizeof options / sizeof options[0]);
}

static void mode_string(mode_t mode, char out[11]) {
    if (S_ISDIR(mode))
        out[0] = 'd';
    else if (S_ISLNK(mode))
        out[0] = 'l';
    else if (S_ISCHR(mode))
        out[0] = 'c';
    else if (S_ISBLK(mode))
        out[0] = 'b';
    else if (S_ISFIFO(mode))
        out[0] = 'p';
    else if (S_ISSOCK(mode))
        out[0] = 's';
    else
        out[0] = '-';

    out[1] = mode & S_IRUSR ? 'r' : '-';
    out[2] = mode & S_IWUSR ? 'w' : '-';
    out[3] = mode & S_IXUSR ? (mode & S_ISUID ? 's' : 'x') : (mode & S_ISUID ? 'S' : '-');
    out[4] = mode & S_IRGRP ? 'r' : '-';
    out[5] = mode & S_IWGRP ? 'w' : '-';
    out[6] = mode & S_IXGRP ? (mode & S_ISGID ? 's' : 'x') : (mode & S_ISGID ? 'S' : '-');
    out[7] = mode & S_IROTH ? 'r' : '-';
    out[8] = mode & S_IWOTH ? 'w' : '-';
    out[9] = mode & S_IXOTH ? (mode & S_ISVTX ? 't' : 'x') : (mode & S_ISVTX ? 'T' : '-');
    out[10] = '\0';
}

static const char* file_type(const struct stat* info) {
    if (S_ISREG(info->st_mode))
        return info->st_size == 0 ? "regular empty file" : "regular file";

    if (S_ISDIR(info->st_mode))
        return "directory";

    if (S_ISLNK(info->st_mode))
        return "symbolic link";

    if (S_ISCHR(info->st_mode))
        return "character special file";

    if (S_ISBLK(info->st_mode))
        return "block special file";

    if (S_ISFIFO(info->st_mode))
        return "fifo";

    if (S_ISSOCK(info->st_mode))
        return "socket";

    return "weird file";
}

static void user_name(uid_t uid, char* buffer, size_t capacity) {
    struct passwd* entry = getpwuid(uid);
    if (entry == NULL)
        snprintf(buffer, capacity, "UNKNOWN");
    else
        snprintf(buffer, capacity, "%s", entry->pw_name);
}

static void group_name(gid_t gid, char* buffer, size_t capacity) {
    struct group* entry = getgrgid(gid);
    if (entry == NULL)
        snprintf(buffer, capacity, "UNKNOWN");
    else
        snprintf(buffer, capacity, "%s", entry->gr_name);
}

/* Offset of the local zone from UTC at WHEN, in seconds east of UTC. */
static long zone_offset(time_t when) {
    struct tm local;
    struct tm utc;

    localtime_r(&when, &local);
    gmtime_r(&when, &utc);

    long days = (long) local.tm_yday - (long) utc.tm_yday;

    return days * 86400L + (long) (local.tm_hour - utc.tm_hour) * 3600L +
           (long) (local.tm_min - utc.tm_min) * 60L + (local.tm_sec - utc.tm_sec);
}

static void time_value(const struct timespec* value, int human, char* buffer,
                       size_t capacity) {
    if (!human) {
        snprintf(buffer, capacity, "%lld", (long long) value->tv_sec);

        return;
    }

    time_t when = value->tv_sec;

    struct tm broken;

    localtime_r(&when, &broken);

    char date[64];

    strftime(date, sizeof date, "%Y-%m-%d %H:%M:%S", &broken);

    long          offset    = zone_offset(when);
    char          sign      = offset < 0 ? '-' : '+';
    unsigned long magnitude = (unsigned long) (offset < 0 ? -offset : offset);

    snprintf(buffer, capacity, "%s.%09ld %c%02lu%02lu", date, value->tv_nsec, sign,
             magnitude / 3600, (magnitude % 3600) / 60);
}

static void birth_time(const struct stat* info, int human, char* buffer,
                       size_t capacity) {
    /* Astia does not record a birth time; zero means unknown, as on Linux. */
    (void) info;

    if (human)
        snprintf(buffer, capacity, "-");
    else
        snprintf(buffer, capacity, "0");
}

static int print_verbose(const char* path, const struct stat* info) {
    char mode[11];
    char user[64];
    char group[64];
    char line[1200];
    char access[80];
    char modify[80];
    char change[80];
    char birth[80];
    char target[PATH_MAX + 1];

    mode_string(info->st_mode, mode);
    user_name(info->st_uid, user, sizeof user);
    group_name(info->st_gid, group, sizeof group);

    const char* arrow = "";
    const char* link  = "";

    if (S_ISLNK(info->st_mode)) {
        long length = readlink(path, target, sizeof target - 1);
        if (length >= 0) {
            target[length] = '\0';
            arrow          = " -> ";
            link           = target;
        }
    }

    time_value(&info->st_atim, 1, access, sizeof access);
    time_value(&info->st_mtim, 1, modify, sizeof modify);
    time_value(&info->st_ctim, 1, change, sizeof change);
    birth_time(info, 1, birth, sizeof birth);

    snprintf(line, sizeof line, "  File: %s%s%s\n", path, arrow, link);

    if (cu_puts(line) < 0)
        return -1;

    snprintf(line, sizeof line, "  Size: %-10llu\tBlocks: %-10llu IO Block: %-6llu %s\n",
             (unsigned long long) info->st_size, (unsigned long long) info->st_blocks,
             (unsigned long long) info->st_blksize, file_type(info));

    if (cu_puts(line) < 0)
        return -1;

    snprintf(line, sizeof line, "Device: %llu,%llu\tInode: %-10llu  Links: %llu\n",
             (unsigned long long) major(info->st_dev),
             (unsigned long long) minor(info->st_dev), (unsigned long long) info->st_ino,
             (unsigned long long) info->st_nlink);

    if (cu_puts(line) < 0)
        return -1;

    snprintf(line, sizeof line,
             "Access: (%04llo/%s)  Uid: (%5llu/%8s)   Gid: (%5llu/%8s)\n",
             (unsigned long long) (info->st_mode & 07777), mode,
             (unsigned long long) info->st_uid, user, (unsigned long long) info->st_gid,
             group);

    if (cu_puts(line) < 0)
        return -1;

    snprintf(line, sizeof line, "Access: %s\nModify: %s\nChange: %s\n Birth: %s\n",
             access, modify, change, birth);

    return cu_puts(line);
}

static void format_specifier(char specifier, const char* path, const struct stat* info,
                             char* buffer, size_t capacity) {
    char mode[11];
    char name[64];

    buffer[0] = '\0';

    switch (specifier) {
    case 'n':
        snprintf(buffer, capacity, "%s", path);
        break;
    case 's':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_size);
        break;
    case 'f':
        snprintf(buffer, capacity, "%llx", (unsigned long long) info->st_mode);
        break;
    case 'F':
        snprintf(buffer, capacity, "%s", file_type(info));
        break;
    case 'a':
        snprintf(buffer, capacity, "%llo", (unsigned long long) (info->st_mode & 07777));
        break;
    case 'A':
        mode_string(info->st_mode, mode);
        snprintf(buffer, capacity, "%s", mode);
        break;
    case 'u':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_uid);
        break;
    case 'g':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_gid);
        break;
    case 'U':
        user_name(info->st_uid, name, sizeof name);
        snprintf(buffer, capacity, "%s", name);
        break;
    case 'G':
        group_name(info->st_gid, name, sizeof name);
        snprintf(buffer, capacity, "%s", name);
        break;
    case 'h':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_nlink);
        break;
    case 'i':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_ino);
        break;
    case 'd':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_dev);
        break;
    case 'D':
        snprintf(buffer, capacity, "%llx", (unsigned long long) info->st_dev);
        break;
    case 't':
        snprintf(buffer, capacity, "%llx", (unsigned long long) major(info->st_rdev));
        break;
    case 'T':
        snprintf(buffer, capacity, "%llx", (unsigned long long) minor(info->st_rdev));
        break;
    case 'x':
        time_value(&info->st_atim, 1, buffer, capacity);
        break;
    case 'X':
        time_value(&info->st_atim, 0, buffer, capacity);
        break;
    case 'y':
        time_value(&info->st_mtim, 1, buffer, capacity);
        break;
    case 'Y':
        time_value(&info->st_mtim, 0, buffer, capacity);
        break;
    case 'z':
        time_value(&info->st_ctim, 1, buffer, capacity);
        break;
    case 'Z':
        time_value(&info->st_ctim, 0, buffer, capacity);
        break;
    case 'w':
        birth_time(info, 1, buffer, capacity);
        break;
    case 'W':
        birth_time(info, 0, buffer, capacity);
        break;
    case 'b':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_blocks);
        break;
    case 'B':
        snprintf(buffer, capacity, "512");
        break;
    case 'o':
        snprintf(buffer, capacity, "%llu", (unsigned long long) info->st_blksize);
        break;
    case '%':
        snprintf(buffer, capacity, "%%");
        break;
    default:
        snprintf(buffer, capacity, "?");
        break;
    }
}

/* Decode one backslash escape from TEXT, advancing it.  Returns the number of
 * bytes written to OUT. */
static size_t decode_escape(const char** text, char* out, size_t capacity) {
    const char* cursor = *text + 1;

    if (*cursor == '\0') {
        *text = cursor;

        return 0;
    }

    char value = 0;

    switch (*cursor) {
    case 'a':
        value = '\a';

        ++cursor;
        break;
    case 'b':
        value = '\b';

        ++cursor;
        break;
    case 'f':
        value = '\f';

        ++cursor;
        break;
    case 'n':
        value = '\n';

        ++cursor;
        break;
    case 'r':
        value = '\r';

        ++cursor;
        break;
    case 't':
        value = '\t';

        ++cursor;
        break;
    case 'v':
        value = '\v';

        ++cursor;
        break;
    case '\\':
        value = '\\';

        ++cursor;
        break;
    case '"':
        value = '"';

        ++cursor;
        break;
    case '0': {
        unsigned number = 0;
        int      digits = 0;

        ++cursor;

        while (digits < 3 && *cursor >= '0' && *cursor <= '7') {
            number = number * 8 + (unsigned) (*cursor - '0');

            ++cursor;
            ++digits;
        }

        value = (char) number;

        break;
    }
    default:
        value = *cursor;

        ++cursor;
        break;
    }

    *text = cursor;

    if (capacity == 0)
        return 0;

    out[0] = value;

    return 1;
}

static int print_formatted(const char* path, const struct stat* info, int escapes) {
    const char* cursor = format;

    char value[PATH_MAX + 64];

    while (*cursor != '\0') {
        if (*cursor == '\\' && escapes) {
            char   escaped = 0;
            size_t length  = decode_escape(&cursor, &escaped, sizeof escaped);

            if (length != 0 && cu_write_all(CU_STDOUT, &escaped, length) < 0)
                return -1;

            continue;
        }

        if (*cursor == '%' && cursor[1] != '\0') {
            format_specifier(cursor[1], path, info, value, sizeof value);

            cursor += 2;

            if (cu_puts(value) < 0)
                return -1;

            continue;
        }

        size_t length = 1;

        while (cursor[length] != '\0' && cursor[length] != '%' &&
               !(escapes && cursor[length] == '\\')) {
            ++length;
        }

        if (cu_write_all(CU_STDOUT, cursor, length) < 0)
            return -1;

        cursor += length;
    }

    return 0;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"dereference", no_argument, NULL, 'L'},
        {"format", required_argument, NULL, 'c'},
        {"printf", required_argument, NULL, 1000},
        {"terse", no_argument, NULL, 't'},
        {"help", no_argument, NULL, 1001},
        {"version", no_argument, NULL, 1002},
        {NULL, 0, NULL, 0},
    };

    follow_links = 0;
    format       = NULL;

    int escapes = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "Ltc:", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "Ltc:", long_options, NULL)) != -1) {
        switch (option) {
        case 'L':
            follow_links = 1;

            break;
        case 't':
            format  = "%n %s %b %f %u %g %D %i %h %t %T %X %Y %Z %W %o";
            escapes = 0;

            break;
        case 'c':
            format  = optarg;
            escapes = 0;

            break;
        case 1000:
            format  = optarg;
            escapes = 1;

            break;
        case 1001:
            return print_help();
        case 1002:
            return cu_tool_version("stat");
        default:
            return cu_usage("stat", "[OPTION]... FILE...");
        }
    }

    if (optind == argc)
        return cu_missing_operand("stat");

    int status = 0;

    for (int index = optind; index < argc; ++index) {
        struct stat info;

        int failed = follow_links ? stat(argv[index], &info) : lstat(argv[index], &info);

        if (failed != 0) {
            char detail[PATH_MAX + 128];

            snprintf(detail, sizeof detail, "cannot stat '%s': %s", argv[index],
                     strerror(errno));

            status |= cu_error("stat", detail);

            continue;
        }

        if (format != NULL) {
            if (print_formatted(argv[index], &info, escapes) < 0)
                status = 1;

            if (!escapes && cu_puts("\n") < 0)
                status = 1;
        }
        else if (print_verbose(argv[index], &info) < 0) {
            status = 1;
        }
    }

    return status;
}
