#include "common.h"

#include <getopt.h>
#include <grp.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int ok = 1;

static int just_context;
static int option_zero;
static int just_group_list;
static int just_group;
static int use_real;
static int just_user;
static int use_name;
static int multiple_users;

static uid_t real_uid;
static uid_t effective_uid;
static gid_t real_gid;
static gid_t effective_gid;

typedef struct {
    gid_t* items;
    size_t count;
    size_t capacity;
} group_set;

static void error_message(const char* format, ...) {
    char buffer[256];

    va_list arguments;

    va_start(arguments, format);
    vsnprintf(buffer, sizeof buffer, format, arguments);
    va_end(arguments);

    cu_puts_fd(CU_STDERR, "id: ");
    cu_puts_fd(CU_STDERR, buffer);
    cu_puts_fd(CU_STDERR, "\n");
}

static void try_help(void) {
    cu_puts_fd(CU_STDERR, "Try 'id --help' for more information.\n");
}

static int group_set_add(group_set* set, gid_t gid) {
    for (size_t index = 0; index < set->count; ++index) {
        if (set->items[index] == gid)
            return 0;
    }

    if (set->count == set->capacity) {
        size_t next = set->capacity == 0 ? 16 : set->capacity * 2;

        gid_t* grown = realloc(set->items, next * sizeof(gid_t));

        if (grown == NULL)
            return -1;

        set->items    = grown;
        set->capacity = next;
    }

    set->items[set->count++] = gid;

    return 0;
}

static int group_member(const struct group* entry, const char* name) {
    if (entry->gr_mem == NULL)
        return 0;

    for (char** member = entry->gr_mem; *member != NULL; ++member) {
        if (strcmp(*member, name) == 0)
            return 1;
    }

    return 0;
}

/* The primary group first, then the supplementary list, without duplicates:
 * the order GNU id prints (it skips the primary again when walking the list). */
static int current_groups(gid_t primary, group_set* set) {
    if (group_set_add(set, primary) != 0)
        return -1;

    int count = getgroups(0, NULL);
    if (count < 0)
        return -1;

    if (count == 0)
        return 0;

    gid_t* groups = malloc((size_t) count * sizeof(gid_t));
    if (groups == NULL)
        return -1;

    count = getgroups(count, groups);
    if (count < 0) {
        free(groups);

        return -1;
    }

    for (int index = 0; index < count; ++index) {
        if (group_set_add(set, groups[index]) != 0) {
            free(groups);

            return -1;
        }
    }

    free(groups);

    return 0;
}

/* Groups of another account: its primary group plus every group that lists it
 * as a member, read from the group database instead of the process state. */
static int user_groups(const char* name, gid_t primary, group_set* set) {
    if (primary != (gid_t) -1 && group_set_add(set, primary) != 0)
        return -1;

    setgrent();

    struct group* entry;

    while ((entry = getgrent()) != NULL) {
        if (!group_member(entry, name))
            continue;

        if (group_set_add(set, entry->gr_gid) != 0) {
            endgrent();

            return -1;
        }
    }

    endgrent();

    return 0;
}

static int collect_groups(const char* user_name, gid_t primary, group_set* set) {
    return user_name != NULL ? user_groups(user_name, primary, set)
                             : current_groups(primary, set);
}

static int print_group(gid_t gid, int names) {
    struct group* entry = names ? getgrgid(gid) : NULL;

    int result = 1;

    if (names && entry == NULL) {
        error_message("cannot find name for group ID %u", (unsigned) gid);

        result = 0;
    }

    if (entry != NULL)
        printf("%s", entry->gr_name);
    else
        printf("%u", (unsigned) gid);

    return result;
}

static int print_group_list(const char* user_name, uid_t owner_uid, gid_t owner_gid,
                            gid_t effective_group, int names, char delimiter) {
    int result = 1;

    struct passwd* owner = NULL;

    if (user_name != NULL) {
        owner = getpwuid(owner_uid);
        if (owner == NULL)
            result = 0;
    }

    if (!print_group(owner_gid, names))
        result = 0;

    if (effective_group != owner_gid) {
        putchar(delimiter);

        if (!print_group(effective_group, names))
            result = 0;
    }

    group_set groups = {0};

    gid_t primary = user_name != NULL ? (owner != NULL ? owner->pw_gid : (gid_t) -1)
                                      : effective_group;

    if (collect_groups(user_name, primary, &groups) != 0) {
        if (user_name != NULL)
            error_message("failed to get groups for user '%s'", user_name);
        else
            error_message("failed to get groups for the current process");

        free(groups.items);

        return 0;
    }

    for (size_t index = 0; index < groups.count; ++index) {
        if (groups.items[index] == owner_gid || groups.items[index] == effective_group)
            continue;

        putchar(delimiter);

        if (!print_group(groups.items[index], names))
            result = 0;
    }

    free(groups.items);

    return result;
}

static void print_user(uid_t uid) {
    struct passwd* user = NULL;

    if (use_name) {
        user = getpwuid(uid);
        if (user == NULL) {
            error_message("cannot find name for user ID %u", (unsigned) uid);

            ok = 0;
        }
    }

    if (user != NULL)
        printf("%s", user->pw_name);
    else
        printf("%u", (unsigned) uid);
}

static void print_full_info(const char* user_name) {
    struct passwd* user = getpwuid(real_uid);

    printf("uid=%u", (unsigned) real_uid);

    if (user != NULL)
        printf("(%s)", user->pw_name);

    struct group* group = getgrgid(real_gid);

    printf(" gid=%u", (unsigned) real_gid);

    if (group != NULL)
        printf("(%s)", group->gr_name);

    if (effective_uid != real_uid) {
        user = getpwuid(effective_uid);

        printf(" euid=%u", (unsigned) effective_uid);

        if (user != NULL)
            printf("(%s)", user->pw_name);
    }

    if (effective_gid != real_gid) {
        group = getgrgid(effective_gid);

        printf(" egid=%u", (unsigned) effective_gid);

        if (group != NULL)
            printf("(%s)", group->gr_name);
    }

    group_set groups  = {0};
    gid_t     primary = effective_gid;

    if (user_name != NULL) {
        struct passwd* owner = getpwuid(real_uid);

        primary = owner != NULL ? owner->pw_gid : (gid_t) -1;
    }

    if (collect_groups(user_name, primary, &groups) != 0) {
        if (user_name != NULL)
            error_message("failed to get groups for user '%s'", user_name);
        else
            error_message("failed to get groups for the current process");

        ok = 0;

        free(groups.items);

        return;
    }

    if (groups.count > 0)
        printf(" groups=");

    for (size_t index = 0; index < groups.count; ++index) {
        if (index > 0)
            putchar(',');

        printf("%u", (unsigned) groups.items[index]);

        group = getgrgid(groups.items[index]);
        if (group != NULL)
            printf("(%s)", group->gr_name);
    }

    free(groups.items);
}

static void print_stuff(const char* user_name) {
    if (just_user)
        print_user(use_real ? real_uid : effective_uid);
    else if (just_group)
        ok &= print_group(use_real ? real_gid : effective_gid, use_name);
    else if (just_group_list)
        ok &= print_group_list(user_name, real_uid, real_gid, effective_gid, use_name,
                               option_zero ? '\0' : ' ');
    else
        print_full_info(user_name);

    /* -zG with several users needs a record separator that cannot appear in
     * the data, so each record ends with two NULs. */
    if (option_zero && just_group_list && multiple_users) {
        putchar('\0');
        putchar('\0');
    }
    else {
        putchar(option_zero ? '\0' : '\n');
    }
}

/* GNU getopt permutes: options may follow operands.  The Astia getopt stops at
 * the first non-option, so move the options (and the "--" terminator) ahead of
 * the operands, keeping their relative order. */
static void permute_arguments(int argc, char** argv) {
    if (argc <= 2)
        return;

    char** ordered = malloc((size_t) argc * sizeof(char*));
    if (ordered == NULL)
        return;

    size_t next            = 0;
    int    terminator_seen = 0;

    ordered[next++] = argv[0];

    for (int index = 1; index < argc; ++index) {
        if (terminator_seen || argv[index][0] != '-' || argv[index][1] == '\0')
            continue;

        ordered[next++] = argv[index];

        if (strcmp(argv[index], "--") == 0)
            terminator_seen = 1;
    }

    terminator_seen = 0;

    for (int index = 1; index < argc; ++index) {
        if (!terminator_seen && argv[index][0] == '-' && argv[index][1] != '\0') {
            if (strcmp(argv[index], "--") == 0)
                terminator_seen = 1;

            continue;
        }

        ordered[next++] = argv[index];
    }

    for (int index = 1; index < argc; ++index) {
        argv[index] = ordered[index];
    }

    free(ordered);
}

static int print_help(void) {
    return cu_help(
        "id", "[OPTION]... [USER]...",
        "Print user and group information for each specified USER,\n"
        "or (when USER omitted) for the current process.\n"
        "\n"
        "  -a             ignore, for compatibility with other versions\n"
        "  -Z, --context  print only the security context of the process\n"
        "  -g, --group    print only the effective group ID\n"
        "  -G, --groups   print all group IDs\n"
        "  -n, --name     print a name instead of a number, for -u, -g, -G\n"
        "  -r, --real     print the real ID instead of the effective ID,\n"
        "                   with -u, -g, -G\n"
        "  -u, --user     print only the effective user ID\n"
        "  -z, --zero     delimit entries with NUL characters, not whitespace;\n"
        "                   not permitted in default format\n"
        "  -h, --help     display this help and exit\n"
        "      --version  output version information and exit");
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"context", no_argument, NULL, 'Z'}, {"group", no_argument, NULL, 'g'},
        {"groups", no_argument, NULL, 'G'},  {"name", no_argument, NULL, 'n'},
        {"real", no_argument, NULL, 'r'},    {"user", no_argument, NULL, 'u'},
        {"zero", no_argument, NULL, 'z'},    {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'v'}, {NULL, 0, NULL, 0},
    };

    permute_arguments(argc, argv);

    opterr = 0;

    int option;

    while ((option = getopt_long(argc, argv, "agnruzGZh", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            break;
        case 'Z':
            error_message("--context (-Z) works only on an SELinux-enabled kernel");

            return 1;
        case 'g':
            just_group = 1;

            break;
        case 'G':
            just_group_list = 1;

            break;
        case 'n':
            use_name = 1;

            break;
        case 'r':
            use_real = 1;

            break;
        case 'u':
            just_user = 1;

            break;
        case 'z':
            option_zero = 1;

            break;
        case 'h':
            return print_help();
        case 'v':
            return cu_tool_version("id");
        default:
            if (optopt != 0)
                error_message("invalid option -- '%c'", optopt);
            else
                error_message("unrecognized option '%s'", argv[optind - 1]);

            try_help();

            return 1;
        }
    }

    if (just_user + just_group + just_group_list + just_context > 1) {
        error_message("cannot print \"only\" of more than one choice");

        return 1;
    }

    int default_format = !(just_user || just_group || just_group_list || just_context);

    if (default_format && (use_real || use_name)) {
        error_message("printing only names or real IDs requires -u, -g, or -G");

        return 1;
    }

    if (default_format && option_zero) {
        error_message("option --zero not permitted in default format");

        return 1;
    }

    int user_count = argc - optind;
    if (user_count > 0) {
        multiple_users = user_count > 1;

        for (int index = optind; index < argc; ++index) {
            const char*    specification = argv[index];
            struct passwd* user          = NULL;

            if (*specification != '\0') {
                user = getpwnam(specification);
                if (user == NULL) {
                    char* end = NULL;

                    unsigned long value = strtoul(specification, &end, 10);

                    if (end != specification && *end == '\0' &&
                        value <= (unsigned long) (uid_t) -1)
                        user = getpwuid((uid_t) value);
                }
            }

            if (user == NULL) {
                error_message("'%s': no such user", specification);

                ok = 0;

                continue;
            }

            real_uid = effective_uid = user->pw_uid;
            real_gid = effective_gid = user->pw_gid;

            print_stuff(user->pw_name);
        }
    }
    else {
        real_uid      = getuid();
        effective_uid = geteuid();
        real_gid      = getgid();
        effective_gid = getegid();

        print_stuff(NULL);
    }

    return ok ? 0 : 1;
}
