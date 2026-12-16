#include <astia/api/syscalls.h>

#include "common.h"

#include <getopt.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>

static int heading;
static int count_only;
static int only_current;

static int is_terminal_entry(const astia_process_info* entry) {
    return entry->pid > 0 && entry->has_ctty != 0 &&
           entry->state != ASTIA_PROCESS_ZOMBIE && entry->state != ASTIA_PROCESS_DEAD;
}

static int same_session(const astia_process_info* left, const astia_process_info* right) {
    return left->uid == right->uid && strcmp(left->ctty, right->ctty) == 0;
}

static const char* account_name(uint32_t uid, char* buffer, size_t capacity) {
    struct passwd* account = getpwuid((uid_t) uid);

    if (account != NULL && account->pw_name != NULL)
        return account->pw_name;

    snprintf(buffer, capacity, "%u", uid);

    return buffer;
}

/* -m names the session the caller belongs to: prefer the caller's own
 * process record, then the terminal behind standard input. */
static int matches_current_terminal(const astia_process_info* entry,
                                    const astia_process_info* self) {
    if (self != NULL && self->has_ctty != 0)
        return entry->uid == self->uid && strcmp(entry->ctty, self->ctty) == 0;

    const char* name = ttyname(CU_STDIN);
    if (name == NULL)
        return 0;

    const char* base = strrchr(name, '/');

    base = base != NULL ? base + 1 : name;

    return strcmp(base, entry->ctty) == 0 || strcmp(name, entry->ctty) == 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'H', "heading", NULL, "print line of column headings"},
        {'m', NULL, NULL, "only hostname and user associated with standard input"},
        {'q', "count", NULL, "all login names and number of users logged on"},
        {'s', "short", NULL, "print only name, line, and time (default)"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "who", "[OPTION]... [ am i ]",
        "Print information about users who are currently logged in.\n"
        "Astia has no utmp/wtmp database, so sessions are taken from the kernel\n"
        "process snapshot: one entry per account and controlling terminal.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    return cu_usage("who", "[OPTION]... [ am i ]");
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"heading", no_argument, NULL, 'H'}, {"count", no_argument, NULL, 'q'},
        {"short", no_argument, NULL, 's'},   {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'}, {NULL, 0, NULL, 0},
    };

    heading      = 0;
    count_only   = 0;
    only_current = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "Hmqs", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "Hmqs", long_options, NULL)) != -1) {
        switch (option) {
        case 'H':
            heading = 1;

            break;
        case 'm':
            only_current = 1;

            break;
        case 'q':
            count_only = 1;

            break;
        case 's':
            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("who");
        default:
            return usage();
        }
    }

    if (argc - optind == 2 && strcmp(argv[optind], "am") == 0 &&
        (strcmp(argv[optind + 1], "i") == 0 || strcmp(argv[optind + 1], "I") == 0))
        only_current = 1;
    else if (optind != argc)
        return cu_error("who", "reading utmp files is not supported on Astia");

    astia_process_info entries[ASTIA_PROCESS_SNAPSHOT_MAX];

    long count = astia_process_snapshot(entries, ASTIA_PROCESS_SNAPSHOT_MAX);

    if (count < 0)
        return cu_error("who", "process snapshot unavailable");

    const astia_process_info* self = NULL;

    for (long index = 0; index < count; ++index) {
        if (entries[index].pid == getpid()) {
            self = &entries[index];

            break;
        }
    }

    if (count_only) {
        char line[2048];
        int  used  = 0;
        int  users = 0;

        line[0] = '\0';

        for (long index = 0; index < count; ++index) {
            if (!is_terminal_entry(&entries[index]))
                continue;

            if (only_current && !matches_current_terminal(&entries[index], self))
                continue;

            int duplicate = 0;

            for (long earlier = 0; earlier < index; ++earlier) {
                if (is_terminal_entry(&entries[earlier]) &&
                    same_session(&entries[earlier], &entries[index])) {
                    duplicate = 1;

                    break;
                }
            }

            if (duplicate)
                continue;

            char uid_text[16];

            const char* name =
                account_name(entries[index].uid, uid_text, sizeof uid_text);

            int written = snprintf(line + used, sizeof line - (size_t) used, "%s%s",
                                   users > 0 ? " " : "", name);

            if (written < 0 || (size_t) (used + written) >= sizeof line)
                break;

            used += written;

            ++users;
        }

        int written =
            snprintf(line + used, sizeof line - (size_t) used, "\n# users=%d\n", users);
        if (written < 0)
            return 1;

        used = (size_t) (used + written) >= sizeof line ? (int) sizeof line - 1
                                                        : used + written;

        return cu_write_all(CU_STDOUT, line, (size_t) used) < 0;
    }

    if (heading) {
        if (cu_puts("USER     TTY\n") < 0)
            return 1;
    }

    int status = 0;

    for (long index = 0; index < count; ++index) {
        if (!is_terminal_entry(&entries[index]))
            continue;

        if (only_current && !matches_current_terminal(&entries[index], self))
            continue;

        int duplicate = 0;

        for (long earlier = 0; earlier < index; ++earlier) {
            if (is_terminal_entry(&entries[earlier]) &&
                same_session(&entries[earlier], &entries[index])) {
                duplicate = 1;

                break;
            }
        }

        if (duplicate)
            continue;

        char uid_text[16];

        const char* name = account_name(entries[index].uid, uid_text, sizeof uid_text);

        char line[128];

        int written = snprintf(line, sizeof line, "%-8s %s\n", name, entries[index].ctty);

        if (written < 0 || (size_t) written >= sizeof line ||
            cu_write_all(CU_STDOUT, line, (size_t) written) < 0)
            status = 1;
    }

    return status;
}
