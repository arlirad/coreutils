#include "common.h"
#include <sys/stat.h>

#include <dirent.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int                all;
    int                summarize;
    int                human;
    int                apparent;
    int                total;
    int                one_file_system;
    long               max_depth;
    unsigned long long unit;
} du_options;

typedef struct {
    dev_t device;
    ino_t inode;
} du_seen;

typedef struct {
    du_seen* entries;
    size_t   count;
    size_t   capacity;
} du_seen_set;

static void human_size(unsigned long long value, char* buffer, size_t capacity) {
    static const char units[] = "KMGTPE";

    double scaled = (double) value;
    int    unit   = -1;

    while (scaled >= 1024.0 && unit + 1 < (int) sizeof units - 1) {
        scaled /= 1024.0;

        ++unit;
    }

    if (unit < 0) {
        snprintf(buffer, capacity, "%llu", value);

        return;
    }

    if (scaled < 10.0) {
        unsigned long long tenths = (unsigned long long) (scaled * 10.0);

        if ((double) tenths < scaled * 10.0)
            ++tenths;

        snprintf(buffer, capacity, "%llu.%llu%c", tenths / 10, tenths % 10, units[unit]);
    }
    else {
        unsigned long long whole = (unsigned long long) scaled;

        if ((double) whole < scaled)
            ++whole;

        snprintf(buffer, capacity, "%llu%c", whole, units[unit]);
    }
}

static void print_size(unsigned long long bytes, const char* path,
                       const du_options* options) {
    char text[64];

    if (options->human) {
        human_size(bytes, text, sizeof text);
    }
    else {
        unsigned long long units = bytes / options->unit;

        if (bytes % options->unit != 0)
            ++units;

        snprintf(text, sizeof text, "%llu", units);
    }

    char line[PATH_MAX + 96];

    snprintf(line, sizeof line, "%s\t%s\n", text, path);
    cu_puts(line);
}

static unsigned long long entry_size(const struct stat* info, const du_options* options) {
    if (!options->apparent)
        return (unsigned long long) info->st_blocks * 512ULL;

    /* Like GNU du, a directory's apparent size is not counted: its entries
     * already account for the tree. */
    if (S_ISDIR(info->st_mode))
        return 0;

    return (unsigned long long) info->st_size;
}

static size_t seen_hash(dev_t device, ino_t inode) {
    unsigned long long key =
        (unsigned long long) device * 0x9e3779b97f4a7c15ULL ^ (unsigned long long) inode;

    key ^= key >> 33;
    key *= 0xff51afd7ed558ccdULL;
    key ^= key >> 33;

    return (size_t) key;
}

/* Return 1 when the entry was inserted, 0 when it was already present and -1
 * when the set could not grow. */
static int seen_insert(du_seen_set* set, dev_t device, ino_t inode) {
    if (set->capacity == 0 || set->count * 10 >= set->capacity * 7) {
        size_t next_capacity = set->capacity == 0 ? 64 : set->capacity * 2;

        du_seen* grown = calloc(next_capacity, sizeof *grown);

        if (grown == NULL)
            return -1;

        for (size_t index = 0; index < set->capacity; ++index) {
            if (set->entries[index].inode == 0 && set->entries[index].device == 0)
                continue;

            size_t slot =
                seen_hash(set->entries[index].device, set->entries[index].inode) &
                (next_capacity - 1);

            while (grown[slot].inode != 0 || grown[slot].device != 0) {
                slot = (slot + 1) & (next_capacity - 1);
            }

            grown[slot] = set->entries[index];
        }

        free(set->entries);

        set->entries  = grown;
        set->capacity = next_capacity;
    }

    size_t slot = seen_hash(device, inode) & (set->capacity - 1);

    while (set->entries[slot].inode != 0 || set->entries[slot].device != 0) {
        if (set->entries[slot].inode == inode && set->entries[slot].device == device)
            return 0;

        slot = (slot + 1) & (set->capacity - 1);
    }

    set->entries[slot].device = device;
    set->entries[slot].inode  = inode;

    ++set->count;

    return 1;
}

static unsigned long long walk(const char* path, const du_options* options, int depth,
                               dev_t root_device, du_seen_set* seen, int* status) {
    struct stat info;

    if (lstat(path, &info) != 0) {
        char detail[PATH_MAX + 128];

        snprintf(detail, sizeof detail, "cannot access '%s': %s", path, strerror(errno));
        cu_error("du", detail);

        *status = 1;

        return 0;
    }

    if (info.st_nlink > 1) {
        int inserted = seen_insert(seen, info.st_dev, info.st_ino);
        if (inserted < 0) {
            cu_error("du", "out of memory");

            *status = 1;

            return 0;
        }

        if (inserted == 0)
            return 0;
    }

    if (depth == 0)
        root_device = info.st_dev;

    unsigned long long total     = entry_size(&info, options);
    int                printable = 1;

    if (S_ISDIR(info.st_mode)) {
        if (options->one_file_system && depth > 0 && info.st_dev != root_device)
            return 0;

        DIR* directory = opendir(path);
        if (directory == NULL) {
            char detail[PATH_MAX + 128];

            snprintf(detail, sizeof detail, "cannot read directory '%s': %s", path,
                     strerror(errno));
            cu_error("du", detail);

            *status = 1;
        }
        else {
            struct dirent* item;

            while ((item = readdir(directory)) != NULL) {
                if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0)
                    continue;

                char* child = cu_child_path(path, item->d_name);
                if (child == NULL) {
                    cu_error("du", "out of memory");

                    *status = 1;

                    continue;
                }

                total += walk(child, options, depth + 1, root_device, seen, status);

                free(child);
            }

            closedir(directory);
        }
    }
    else if (!options->all && depth > 0) {
        printable = 0;
    }

    if (options->summarize && depth > 0)
        printable = 0;

    if (options->max_depth >= 0 && depth > options->max_depth)
        printable = 0;

    if (printable)
        print_size(total, path, options);

    return total;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'a', "all", NULL, "write counts for all files, not just directories"},
        {'b', "bytes", NULL, "equivalent to '--apparent-size --block-size=1'"},
        {'c', "total", NULL, "produce a grand total"},
        {'d', "max-depth", "N",
         "print the total for a directory only if it is N\n"
         "                          or fewer levels below the command line\n"
         "                          argument; 0 is the same as -s"},
        {'h', "human-readable", NULL, "print sizes in human readable format"},
        {'k', NULL, NULL, "like --block-size=1K"},
        {'m', NULL, NULL, "like --block-size=1M"},
        {'s', "summarize", NULL, "display only a total for each argument"},
        {'x', "one-file-system", NULL, "skip directories on different file systems"},
        {0, "apparent-size", NULL, "print apparent sizes rather than disk usage"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("du", "[OPTION]... [FILE]...",
                           "Summarize device usage of the set of FILEs, recursively "
                           "for directories.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"all", no_argument, NULL, 'a'},
        {"bytes", no_argument, NULL, 'b'},
        {"total", no_argument, NULL, 'c'},
        {"max-depth", required_argument, NULL, 'd'},
        {"human-readable", no_argument, NULL, 'h'},
        {"summarize", no_argument, NULL, 's'},
        {"one-file-system", no_argument, NULL, 'x'},
        {"apparent-size", no_argument, NULL, 1002},
        {"help", no_argument, NULL, 1000},
        {"version", no_argument, NULL, 1001},
        {NULL, 0, NULL, 0},
    };

    du_options options;

    memset(&options, 0, sizeof options);

    options.max_depth = -1;
    options.unit      = 1024;

    optind = 0;

    cu_permute_arguments(argc, argv, "abcd:hkmsx", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "abcd:hkmsx", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            options.all = 1;

            break;
        case 'b':
            options.apparent = 1;
            options.human    = 0;
            options.unit     = 1;

            break;
        case 'c':
            options.total = 1;

            break;
        case 'd': {
            errno = 0;

            char* end = NULL;

            long depth = strtol(optarg, &end, 10);

            if (errno != 0 || end == optarg || *end != '\0' || depth < 0) {
                char detail[256];

                snprintf(detail, sizeof detail, "invalid maximum depth '%s'", optarg);
                cu_error("du", detail);
                cu_try_help("du");

                return 1;
            }

            options.max_depth = depth;

            break;
        }
        case 'h':
            options.human = 1;

            break;
        case 'k':
            options.human = 0;
            options.unit  = 1024;

            break;
        case 'm':
            options.human = 0;
            options.unit  = 1024 * 1024;

            break;
        case 's':
            options.summarize = 1;

            break;
        case 'x':
            options.one_file_system = 1;

            break;
        case 1002:
            options.apparent = 1;

            break;
        case 1000:
            return print_help();
        case 1001:
            return cu_tool_version("du");
        default:
            return cu_usage("du", "[OPTION]... [FILE]...");
        }
    }

    int status = 0;

    du_seen_set seen = {0};

    unsigned long long grand_total = 0;

    if (optind == argc) {
        grand_total += walk(".", &options, 0, 0, &seen, &status);
    }
    else {
        for (int index = optind; index < argc; ++index) {
            grand_total += walk(argv[index], &options, 0, 0, &seen, &status);
        }
    }

    if (options.total)
        print_size(grand_total, "total", &options);

    free(seen.entries);

    return status;
}
