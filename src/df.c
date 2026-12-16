#include "common.h"
#include <sys/stat.h>
#include <sys/statvfs.h>

#include <getopt.h>
#include <mntent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    DF_SOURCE = 0,
    DF_SIZE,
    DF_USED,
    DF_AVAIL,
    DF_PERCENT,
    DF_TARGET,
    DF_COLUMNS,
};

typedef struct {
    char* cell[DF_COLUMNS];
} df_row;

typedef struct {
    df_row* rows;
    size_t  count;
    size_t  capacity;
} df_table;

typedef struct {
    int                human;
    int                posix;
    int                all;
    unsigned long long block_size;
} df_options;

static const char* const df_headers[DF_COLUMNS] = {"Filesystem", NULL,   "Used",
                                                   "Available",  "Use%", "Mounted on"};

static const size_t df_min_width[DF_COLUMNS] = {14, 5, 5, 5, 4, 0};

static const int df_align_right[DF_COLUMNS] = {0, 1, 1, 1, 1, 0};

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

static void format_blocks(unsigned long long bytes, const df_options* options,
                          char* buffer, size_t capacity) {
    if (options->human) {
        human_size(bytes, buffer, capacity);

        return;
    }

    unsigned long long units = bytes / options->block_size;

    if (bytes % options->block_size != 0)
        ++units;

    snprintf(buffer, capacity, "%llu", units);
}

static const char* size_header(const df_options* options, char* buffer, size_t capacity) {
    if (options->human)
        return "Size";

    if (options->posix) {
        snprintf(buffer, capacity, "%llu-blocks", options->block_size);

        return buffer;
    }

    if (options->block_size == 1024)
        return "1K-blocks";

    snprintf(buffer, capacity, "%llu-blocks", options->block_size);

    return buffer;
}

static int table_add(df_table* table, const char* source, const char* size,
                     const char* used, const char* available, const char* percent,
                     const char* target) {
    if (table->count == table->capacity) {
        size_t next = table->capacity == 0 ? 8 : table->capacity * 2;

        df_row* grown = realloc(table->rows, next * sizeof *grown);

        if (grown == NULL)
            return -1;

        table->rows     = grown;
        table->capacity = next;
    }

    df_row* row = &table->rows[table->count];

    memset(row, 0, sizeof *row);

    const char* values[DF_COLUMNS] = {source, size, used, available, percent, target};

    for (int column = 0; column < DF_COLUMNS; ++column) {
        row->cell[column] = strdup(values[column]);

        if (row->cell[column] == NULL)
            return -1;
    }

    ++table->count;

    return 0;
}

static void table_free(df_table* table) {
    for (size_t row = 0; row < table->count; ++row) {
        for (int column = 0; column < DF_COLUMNS; ++column) {
            free(table->rows[row].cell[column]);
        }
    }

    free(table->rows);

    table->rows     = NULL;
    table->count    = 0;
    table->capacity = 0;
}

/* Append one filesystem line, or report why its statistics are unavailable. */
static int add_usage_row(df_table* table, const df_options* options, const char* source,
                         const char* target, int* status) {
    struct statvfs stats;

    if (statvfs(target, &stats) != 0) {
        char detail[1024];

        snprintf(detail, sizeof detail, "%s: %s", target, strerror(errno));
        cu_error("df", detail);

        *status = 1;

        return -1;
    }

    unsigned long long block       = stats.f_frsize != 0 ? stats.f_frsize : stats.f_bsize;
    unsigned long long total       = (unsigned long long) stats.f_blocks * block;
    unsigned long long free_blocks = (unsigned long long) stats.f_bfree * block;
    unsigned long long available   = (unsigned long long) stats.f_bavail * block;
    unsigned long long used        = total > free_blocks ? total - free_blocks : 0;

    if (total == 0 && !options->all)
        return 0;

    char size_text[64];
    char used_text[64];
    char avail_text[64];
    char percent_text[64];
    char header[64];

    (void) size_header(options, header, sizeof header);

    format_blocks(total, options, size_text, sizeof size_text);
    format_blocks(used, options, used_text, sizeof used_text);
    format_blocks(available, options, avail_text, sizeof avail_text);

    unsigned long long denominator = used + available;
    if (denominator == 0) {
        snprintf(percent_text, sizeof percent_text, "-");
    }
    else {
        unsigned long long hundred = used * 100;
        unsigned long long percent = hundred / denominator;

        if (hundred % denominator != 0)
            ++percent;

        snprintf(percent_text, sizeof percent_text, "%llu%%", percent);
    }

    if (table_add(table, source, size_text, used_text, avail_text, percent_text,
                  target) != 0) {
        cu_error("df", "out of memory");

        *status = 1;

        return -1;
    }

    return 0;
}

typedef struct {
    dev_t* entries;
    size_t count;
    size_t capacity;
} df_devices;

static int device_seen(df_devices* devices, dev_t device) {
    for (size_t index = 0; index < devices->count; ++index) {
        if (devices->entries[index] == device)
            return 1;
    }

    if (devices->count == devices->capacity) {
        size_t next = devices->capacity == 0 ? 16 : devices->capacity * 2;

        dev_t* grown = realloc(devices->entries, next * sizeof *grown);

        if (grown == NULL)
            return 1;

        devices->entries  = grown;
        devices->capacity = next;
    }

    devices->entries[devices->count++] = device;

    return 0;
}

/* Longest mount point that prefixes PATH.  On success the device name and
 * mount point are copied into SOURCE and TARGET and 1 is returned. */
static int mount_for_path(FILE* mounts, const char* path, char* source,
                          size_t source_capacity, char* target, size_t target_capacity) {
    char best_dir[1024];
    char best_source[1024];

    best_dir[0]    = '\0';
    best_source[0] = '\0';

    rewind(mounts);

    struct mntent* entry;

    while ((entry = getmntent(mounts)) != NULL) {
        size_t length = strlen(entry->mnt_dir);

        if (length > strlen(path))
            continue;

        if (strncmp(entry->mnt_dir, path, length) != 0)
            continue;

        if (length > 1 && path[length] != '\0' && path[length] != '/')
            continue;

        if (length >= strlen(best_dir)) {
            snprintf(best_dir, sizeof best_dir, "%s", entry->mnt_dir);
            snprintf(best_source, sizeof best_source, "%s", entry->mnt_fsname);
        }
    }

    if (best_dir[0] == '\0')
        return 0;

    snprintf(source, source_capacity, "%s", best_source);
    snprintf(target, target_capacity, "%s", best_dir);

    return 1;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'a', "all", NULL, "include pseudo, duplicate, inaccessible file systems"},
        {'h', "human-readable", NULL, "print sizes in powers of 1024 (e.g. 1023M)"},
        {'k', NULL, NULL, "like --block-size=1K"},
        {'P', "portability", NULL, "use the POSIX output format"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("df", "[OPTION]... [FILE]...",
                           "Show information about the file system on which each "
                           "FILE resides, or all file systems by default.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"all", no_argument, NULL, 'a'},
        {"human-readable", no_argument, NULL, 'h'},
        {"portability", no_argument, NULL, 'P'},
        {"help", no_argument, NULL, 1000},
        {"version", no_argument, NULL, 1001},
        {NULL, 0, NULL, 0},
    };

    df_options options;

    memset(&options, 0, sizeof options);

    options.block_size = 1024;

    optind = 0;

    cu_permute_arguments(argc, argv, "ahkP", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "ahkP", long_options, NULL)) != -1) {
        switch (option) {
        case 'a':
            options.all = 1;

            break;
        case 'h':
            options.human = 1;

            break;
        case 'k':
            options.human      = 0;
            options.block_size = 1024;

            break;
        case 'P':
            options.posix = 1;

            break;
        case 1000:
            return print_help();
        case 1001:
            return cu_tool_version("df");
        default:
            return cu_usage("df", "[OPTION]... [FILE]...");
        }
    }

    df_table table = {0};

    int status = 0;

    char header[64];

    const char* size_text = size_header(&options, header, sizeof header);

    if (table_add(&table, df_headers[DF_SOURCE], size_text, df_headers[DF_USED],
                  options.human ? "Avail" : df_headers[DF_AVAIL],
                  options.posix && !options.human ? "Capacity" : df_headers[DF_PERCENT],
                  df_headers[DF_TARGET]) != 0) {
        cu_error("df", "out of memory");

        return 1;
    }

    if (optind < argc) {
        for (int index = optind; index < argc; ++index) {
            char source[1024];
            char target[1024];

            struct stat argument_info;

            if (stat(argv[index], &argument_info) != 0) {
                char detail[1024];

                snprintf(detail, sizeof detail, "%s: %s", argv[index], strerror(errno));
                cu_error("df", detail);

                status = 1;

                continue;
            }

            snprintf(source, sizeof source, "%s", argv[index]);
            snprintf(target, sizeof target, "%s", argv[index]);

            FILE* mounts = setmntent("/proc/mounts", "r");
            if (mounts != NULL) {
                (void) mount_for_path(mounts, argv[index], source, sizeof source, target,
                                      sizeof target);

                endmntent(mounts);
            }

            (void) add_usage_row(&table, &options, source, target, &status);
        }
    }
    else {
        FILE* mounts = setmntent("/proc/mounts", "r");

        df_devices devices = {0};

        if (mounts != NULL) {
            struct mntent* entry;

            while ((entry = getmntent(mounts)) != NULL) {
                if (!options.all) {
                    struct stat info;

                    if (stat(entry->mnt_dir, &info) != 0)
                        continue;

                    if (device_seen(&devices, info.st_dev))
                        continue;
                }

                (void) add_usage_row(&table, &options, entry->mnt_fsname, entry->mnt_dir,
                                     &status);
            }

            endmntent(mounts);
        }

        free(devices.entries);

        if (table.count == 1)
            (void) add_usage_row(&table, &options, "/", "/", &status);
    }

    size_t widths[DF_COLUMNS];

    for (int column = 0; column < DF_COLUMNS; ++column) {
        widths[column] = df_min_width[column];

        for (size_t row = 0; row < table.count; ++row) {
            size_t length = strlen(table.rows[row].cell[column]);

            if (length > widths[column])
                widths[column] = length;
        }
    }

    for (size_t row = 0; row < table.count; ++row) {
        for (int column = 0; column < DF_COLUMNS; ++column) {
            const char* cell = table.rows[row].cell[column];

            size_t length = strlen(cell);
            size_t fill   = length < widths[column] ? widths[column] - length : 0;

            if (column != 0)
                cu_puts(" ");

            if (df_align_right[column]) {
                for (size_t space = 0; space < fill; ++space) {
                    cu_puts(" ");
                }
            }

            cu_puts(cell);

            if (column + 1 < DF_COLUMNS && !df_align_right[column]) {
                for (size_t space = 0; space < fill; ++space) {
                    cu_puts(" ");
                }
            }
        }

        cu_puts("\n");
    }

    table_free(&table);

    return status;
}
