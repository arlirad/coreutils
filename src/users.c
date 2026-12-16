#include <astia/api/syscalls.h>

#include "common.h"

#include <getopt.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>

static int print_help(void) {
    static const cu_option options[] = {
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "users", "[FILE]",
        "Output who is currently logged in according to FILE (ignored).\n"
        "Astia has no utmp/wtmp database, so the names come from the kernel\n"
        "process snapshot: one name per account and controlling terminal.",
        options, sizeof options / sizeof options[0]);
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
            return cu_tool_version("users");
        default:
            return cu_usage("users", "[FILE]");
        }
    }

    if (argc - optind > 1)
        return cu_usage("users", "[FILE]");

    astia_process_info entries[ASTIA_PROCESS_SNAPSHOT_MAX];

    long count = astia_process_snapshot(entries, ASTIA_PROCESS_SNAPSHOT_MAX);

    if (count < 0)
        return cu_error("users", "process snapshot unavailable");

    char line[2048];
    int  used = 0;

    line[0] = '\0';

    for (long index = 0; index < count; ++index) {
        if (entries[index].pid <= 0 || entries[index].has_ctty == 0 ||
            entries[index].state == ASTIA_PROCESS_ZOMBIE ||
            entries[index].state == ASTIA_PROCESS_DEAD)
            continue;

        int duplicate = 0;

        for (long earlier = 0; earlier < index; ++earlier) {
            if (entries[earlier].pid > 0 && entries[earlier].has_ctty != 0 &&
                entries[earlier].state != ASTIA_PROCESS_ZOMBIE &&
                entries[earlier].state != ASTIA_PROCESS_DEAD &&
                entries[earlier].uid == entries[index].uid &&
                strcmp(entries[earlier].ctty, entries[index].ctty) == 0) {
                duplicate = 1;

                break;
            }
        }

        if (duplicate)
            continue;

        char uid_text[16];

        const char*    name    = NULL;
        struct passwd* account = getpwuid((uid_t) entries[index].uid);

        if (account != NULL && account->pw_name != NULL) {
            name = account->pw_name;
        }
        else {
            snprintf(uid_text, sizeof uid_text, "%u", entries[index].uid);

            name = uid_text;
        }

        int written = snprintf(line + used, sizeof line - (size_t) used, "%s%s",
                               used > 0 ? " " : "", name);

        if (written < 0 || (size_t) (used + written) >= sizeof line)
            break;

        used += written;
    }

    if (used > 0)
        line[used++] = '\n';

    return cu_write_all(CU_STDOUT, line, (size_t) used) < 0;
}
