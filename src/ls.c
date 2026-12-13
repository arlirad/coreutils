#include "common.h"
#include "ls_color.h"
#include "ls_layout.h"
#include "ls_mode.h"
#include <sys/ioctl.h>
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char*  name;
    size_t width;
    mode_t mode;
    int    has_mode;
    long   mtime;
    long   mtime_nsec;
    long   size;
} ls_entry;

typedef struct {
    int    detailed;
    int    color;
    int    columns;
    int    all;
    int    almost_all;
    size_t width;
    int    reverse;
    int    sort_time;
    int    sort_size;
    int    recursive;
    int    directory_only;
    int    human;
    int    classify;
    int    slash_only;
    int    one_per_line;
} ls_options;

/* qsort has no context argument. */
static const ls_options* sort_options;

static char* join_path(const char* parent, const char* name) {
    size_t a = strlen(parent), b = strlen(name);

    char* result = malloc(a + b + 2);
    if (result == 0)
        return 0;

    memcpy(result, parent, a);

    result[a] = (a != 0 && parent[a - 1] == '/') ? '\0' : '/';

    if (result[a] == '/')
        ++a;

    memcpy(result + a, name, b + 1);

    return result;
}

static char* duplicate_name(const char* name) {
    size_t length = strlen(name) + 1;

    char* copy = malloc(length);
    if (copy != 0)
        memcpy(copy, name, length);

    return copy;
}

static char indicator_char(mode_t mode, const ls_options* options) {
    if (S_ISDIR(mode))
        return options->classify || options->slash_only ? '/' : 0;

    if (!options->classify)
        return 0;

    if (S_ISLNK(mode))
        return '@';

    if (S_ISFIFO(mode))
        return '|';

    if (S_ISSOCK(mode))
        return '=';

    if (S_ISREG(mode) && (mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0)
        return '*';

    return 0;
}

static int put_name(const char* name, mode_t mode, int has_mode, int color,
                    const ls_options* options) {
    const char* code = color && has_mode ? cu_ls_color_code(mode) : 0;
    if (code != 0) {
        if (cu_puts(code) < 0)
            return -1;
    }

    if (cu_puts(name) < 0)
        return -1;

    if (code != 0 && cu_puts("\033[0m") < 0)
        return -1;

    char indicator = has_mode ? indicator_char(mode, options) : 0;
    if (indicator != 0) {
        char value = indicator;

        if (cu_write_all(CU_STDOUT, &value, 1) < 0)
            return -1;
    }

    return 0;
}

static int put_spaces(size_t count) {
    static const char spaces[] = "                                ";

    while (count != 0) {
        size_t chunk = count < sizeof spaces - 1 ? count : sizeof spaces - 1;

        if (cu_write_all(CU_STDOUT, spaces, chunk) < 0)
            return -1;

        count -= chunk;
    }

    return 0;
}

static int print_symlink_target(const char* path) {
    size_t capacity = 256;

    char* target = malloc(capacity);

    if (target == 0)
        return cu_error("ls", "out of memory");

    for (;;) {
        long count = readlink(path, target, capacity);
        if (count < 0) {
            free(target);

            return cu_error("ls", strerror(errno));
        }

        if ((size_t) count < capacity) {
            int status = 0;

            if (cu_puts(" -> ") < 0 ||
                cu_write_all(CU_STDOUT, target, (size_t) count) < 0)
                status = 1;

            free(target);

            return status;
        }

        if (capacity >= PATH_MAX) {
            free(target);

            return cu_error("ls", strerror(ENAMETOOLONG));
        }

        size_t next = capacity * 2 < PATH_MAX ? capacity * 2 : PATH_MAX;

        char* grown = realloc(target, next);

        if (grown == 0) {
            free(target);

            return cu_error("ls", "out of memory");
        }

        target   = grown;
        capacity = next;
    }
}

static void human_size(long value, char* buffer, size_t capacity) {
    static const char units[] = "KMGTPE";
    double            scaled  = (double) value;
    int               unit    = -1;

    while (scaled >= 1024.0 && unit + 1 < (int) sizeof units - 1) {
        scaled /= 1024.0;

        ++unit;
    }

    if (unit < 0)
        snprintf(buffer, capacity, "%ld", value);
    else if (scaled < 10.0)
        snprintf(buffer, capacity, "%.1f%c", scaled, units[unit]);
    else
        snprintf(buffer, capacity, "%.0f%c", scaled, units[unit]);
}

static int print_detailed(const char* path, const char* name, int color,
                          const ls_options* options) {
    struct stat info;

    if (lstat(path, &info) < 0)
        return cu_error("ls", strerror(errno));

    char mode[11];

    cu_ls_mode_string(info.st_mode, mode);

    char size_text[32];

    if (options->human)
        human_size((long) info.st_size, size_text, sizeof size_text);
    else
        snprintf(size_text, sizeof size_text, "%ld", (long) info.st_size);

    char line[256];
    int  length = snprintf(line, sizeof line, "%s %lu %u %u %s %ld ", mode, info.st_nlink,
                           info.st_uid, info.st_gid, size_text, (long) info.st_mtime);

    if (length < 0 || (size_t) length >= sizeof line ||
        cu_write_all(CU_STDOUT, line, (size_t) length) < 0)
        return 1;

    if (put_name(name, info.st_mode, 1, color, options) < 0)
        return 1;

    if (S_ISLNK(info.st_mode) && print_symlink_target(path) != 0)
        return 1;

    return cu_puts("\n") < 0;
}

static int compare_entries(const void* left, const void* right) {
    const ls_entry* first  = (const ls_entry*) left;
    const ls_entry* second = (const ls_entry*) right;

    int result = 0;

    if (sort_options->sort_time) {
        if (first->mtime != second->mtime)
            result = first->mtime > second->mtime ? -1 : 1;
        else if (first->mtime_nsec != second->mtime_nsec)
            result = first->mtime_nsec > second->mtime_nsec ? -1 : 1;
    }
    else if (sort_options->sort_size) {
        result = first->size > second->size ? -1 : first->size < second->size ? 1 : 0;
    }

    if (result == 0)
        result = strcmp(first->name, second->name);

    return sort_options->reverse ? -result : result;
}

static void free_entries(ls_entry* entries, size_t count) {
    if (entries == 0)
        return;

    for (size_t index = 0; index < count; ++index) {
        free(entries[index].name);
    }

    free(entries);
}

static int list_directory(const char* path, int headers, const ls_options* options);

static int is_dot_entry(const char* name) {
    return strcmp(name, ".") == 0 || strcmp(name, "..") == 0;
}

static int reserve_entry(ls_entry** entries, size_t* capacity, size_t needed) {
    if (needed < *capacity)
        return 0;

    size_t next = *capacity == 0 ? 16 : *capacity * 2;

    ls_entry* grown = realloc(*entries, next * sizeof(ls_entry));
    if (grown == 0)
        return -1;

    *entries  = grown;
    *capacity = next;

    return 0;
}

static int append_entry(ls_entry** entries, size_t* used, size_t* capacity,
                        const char* path, const char* name, int need_info) {
    if (reserve_entry(entries, capacity, *used) != 0)
        return -1;

    char* copy = duplicate_name(name);
    if (copy == 0)
        return -1;

    ls_entry* entry = &(*entries)[*used];

    entry->name       = copy;
    entry->width      = strlen(copy);
    entry->mode       = 0;
    entry->has_mode   = 0;
    entry->mtime      = 0;
    entry->mtime_nsec = 0;
    entry->size       = 0;

    if (need_info) {
        char*       child = join_path(path, copy);
        struct stat info;

        if (child != 0 && lstat(child, &info) == 0) {
            entry->mode       = info.st_mode;
            entry->has_mode   = 1;
            entry->mtime      = (long) info.st_mtim.tv_sec;
            entry->mtime_nsec = (long) info.st_mtim.tv_nsec;
            entry->size       = (long) info.st_size;
        }

        free(child);
    }

    ++*used;

    return 0;
}

static int collect_entries(const char* path, DIR* directory, const ls_options* options,
                           ls_entry** result, size_t* count) {
    ls_entry* entries = 0;

    size_t used      = 0;
    size_t capacity  = 0;
    int    error     = 0;
    int    color     = options->color && !options->detailed;
    int    hidden    = options->all || options->almost_all;
    int    need_info = color || options->sort_time || options->sort_size ||
                    options->classify || options->slash_only || options->recursive;

    if (options->all) {
        if (append_entry(&entries, &used, &capacity, path, ".", need_info) != 0 ||
            append_entry(&entries, &used, &capacity, path, "..", need_info) != 0)
            error = ENOMEM;
    }

    while (error == 0) {
        errno = 0;

        struct dirent* item = readdir(directory);

        if (item == 0) {
            if (errno != 0)
                error = errno;

            break;
        }

        if (is_dot_entry(item->d_name))
            continue;

        if (!hidden && item->d_name[0] == '.')
            continue;

        if (append_entry(&entries, &used, &capacity, path, item->d_name, need_info) !=
            0) {
            error = ENOMEM;

            break;
        }
    }

    if (error != 0) {
        free_entries(entries, used);

        errno = error;

        return -1;
    }

    *result = entries;
    *count  = used;

    return 0;
}

static int print_lines(const ls_entry* entries, size_t count, int color,
                       const ls_options* options) {
    for (size_t index = 0; index < count; ++index) {
        if (put_name(entries[index].name, entries[index].mode, entries[index].has_mode,
                     color, options) < 0 ||
            cu_puts("\n") < 0)
            return 1;
    }

    return 0;
}

static int print_columns(const ls_entry* entries, size_t count, size_t terminal_width,
                         int color, const ls_options* options) {
    size_t longest = 0;

    for (size_t index = 0; index < count; ++index) {
        if (entries[index].width > longest)
            longest = entries[index].width;
    }

    size_t column_count = cu_ls_column_count(longest, terminal_width);
    if (column_count > count)
        column_count = count;

    if (column_count <= 1)
        return print_lines(entries, count, color, options);

    size_t* widths        = malloc(count * sizeof(size_t));
    size_t* column_widths = malloc(column_count * sizeof(size_t));

    int status = 0;

    if (widths == 0 || column_widths == 0) {
        free(widths);
        free(column_widths);

        return cu_error("ls", "out of memory");
    }

    for (size_t index = 0; index < count; ++index) {
        widths[index] = entries[index].width;
    }

    size_t rows = cu_ls_row_count(count, column_count);

    for (size_t column = 0; column < column_count; ++column) {
        column_widths[column] = cu_ls_column_width(widths, count, rows, column);
    }

    for (size_t row = 0; row < rows && status == 0; ++row) {
        for (size_t column = 0; column < column_count; ++column) {
            size_t index = row + column * rows;
            if (index >= count)
                break;

            if (put_name(entries[index].name, entries[index].mode,
                         entries[index].has_mode, color, options) < 0) {
                status = 1;

                break;
            }

            if (row + (column + 1) * rows >= count)
                continue;

            size_t padding = column_widths[column] > entries[index].width
                                 ? column_widths[column] - entries[index].width
                                 : 0;

            if (put_spaces(padding + CU_LS_COLUMN_GAP) < 0) {
                status = 1;

                break;
            }
        }

        if (status == 0 && cu_puts("\n") < 0)
            status = 1;
    }

    free(widths);
    free(column_widths);

    return status;
}

static int list_directory(const char* path, int headers, const ls_options* options) {
    DIR* directory = opendir(path);
    if (directory == 0)
        return cu_error("ls", strerror(errno));

    if (headers && (cu_puts(path) < 0 || cu_puts(":\n") < 0)) {
        closedir(directory);

        return 1;
    }

    ls_entry* entries = 0;

    size_t count = 0;
    int    status;

    if (collect_entries(path, directory, options, &entries, &count) != 0) {
        status = cu_error("ls", strerror(errno));
    }
    else {
        if (count > 1)
            qsort(entries, count, sizeof(ls_entry), compare_entries);

        if (options->detailed) {
            status = 0;

            for (size_t index = 0; index < count; ++index) {
                char* child = join_path(path, entries[index].name);
                if (child == 0) {
                    status = cu_error("ls", "out of memory");

                    break;
                }

                int entry_status =
                    print_detailed(child, entries[index].name, options->color, options);

                free(child);

                if (entry_status != 0) {
                    status = entry_status;

                    break;
                }
            }
        }
        else if (options->columns) {
            status =
                print_columns(entries, count, options->width, options->color, options);
        }
        else {
            status = print_lines(entries, count, options->color, options);
        }

        if (status == 0 && options->recursive && !options->directory_only) {
            for (size_t index = 0; index < count; ++index) {
                if (!S_ISDIR(entries[index].mode) || is_dot_entry(entries[index].name))
                    continue;

                char* child = join_path(path, entries[index].name);
                if (child == 0) {
                    status = cu_error("ls", "out of memory");

                    break;
                }

                if (cu_puts("\n") < 0)
                    status = 1;
                else
                    status = list_directory(child, 1, options);

                free(child);

                if (status != 0)
                    break;
            }
        }
    }

    free_entries(entries, count);
    closedir(directory);

    return status;
}

static int is_directory_operand(const char* path, const ls_options* options) {
    struct stat info;

    if (lstat(path, &info) != 0)
        return 0;

    if (!options->detailed && S_ISLNK(info.st_mode)) {
        struct stat target;

        return stat(path, &target) == 0 && S_ISDIR(target.st_mode);
    }

    return S_ISDIR(info.st_mode);
}

static int list_one(const char* path, int headers, const ls_options* options) {
    struct stat single;

    int have_info = lstat(path, &single) == 0;

    if (!options->directory_only && !options->detailed && have_info &&
        S_ISLNK(single.st_mode)) {
        struct stat target;

        if (stat(path, &target) == 0 && S_ISDIR(target.st_mode))
            return list_directory(path, headers, options);
    }

    if (have_info && (options->directory_only || !S_ISDIR(single.st_mode))) {
        if (options->detailed)
            return print_detailed(path, path, options->color, options);

        return put_name(path, single.st_mode, 1, options->color, options) < 0 ||
               cu_puts("\n") < 0;
    }

    return list_directory(path, headers, options);
}

static int list_operands(const char* const* operands, size_t count,
                         const ls_options* options) {
    int headers = count > 1 || options->recursive;
    int printed = 0;
    int status  = 0;

    for (size_t index = 0; index < count; ++index) {
        if (is_directory_operand(operands[index], options))
            continue;

        if (list_one(operands[index], 0, options) == 0)
            printed = 1;
        else
            status = 1;
    }

    for (size_t index = 0; index < count; ++index) {
        if (!is_directory_operand(operands[index], options))
            continue;

        if (printed && cu_puts("\n") < 0)
            status = 1;

        if (list_one(operands[index], headers, options) == 0)
            printed = 1;
        else
            status = 1;
    }

    return status;
}

static void options_init(ls_options* options) {
    options->detailed       = 0;
    options->color          = 0;
    options->columns        = 0;
    options->all            = 0;
    options->almost_all     = 0;
    options->width          = 0;
    options->reverse        = 0;
    options->sort_time      = 0;
    options->sort_size      = 0;
    options->recursive      = 0;
    options->directory_only = 0;
    options->human          = 0;
    options->classify       = 0;
    options->slash_only     = 0;
    options->one_per_line   = 0;

    if (!isatty(CU_STDOUT))
        return;

    options->color = cu_ls_color_enabled(1, getenv("NO_COLOR") != 0);

    struct winsize window;

    if (ioctl(CU_STDOUT, TIOCGWINSZ, &window) == 0 && window.ws_col != 0) {
        options->columns = 1;
        options->width   = window.ws_col;
    }
}

static int parse_options(const char* value, ls_options* options) {
    if (value[1] == '-') {
        if (strncmp(value, "--color", 7) == 0 && (value[7] == '\0' || value[7] == '=')) {
            const char* when = value[7] == '=' ? value + 8 : "always";

            if (strcmp(when, "always") == 0 || strcmp(when, "yes") == 0 ||
                strcmp(when, "force") == 0)
                options->color = 1;
            else if (strcmp(when, "never") == 0 || strcmp(when, "no") == 0 ||
                     strcmp(when, "none") == 0)
                options->color = 0;
            else if (strcmp(when, "auto") == 0 || strcmp(when, "tty") == 0 ||
                     strcmp(when, "if-tty") == 0)
                options->color =
                    isatty(CU_STDOUT) && cu_ls_color_enabled(1, getenv("NO_COLOR") != 0);
            else
                return -1;

            return 0;
        }

        if (strcmp(value, "--all") == 0)
            options->all = 1;
        else if (strcmp(value, "--almost-all") == 0)
            options->almost_all = 1;
        else if (strcmp(value, "--long") == 0)
            options->detailed = 1;
        else if (strcmp(value, "--reverse") == 0)
            options->reverse = 1;
        else if (strcmp(value, "--recursive") == 0)
            options->recursive = 1;
        else if (strcmp(value, "--directory") == 0)
            options->directory_only = 1;
        else if (strcmp(value, "--human-readable") == 0)
            options->human = 1;
        else if (strcmp(value, "--classify") == 0)
            options->classify = 1;
        else if (strcmp(value, "--sort=time") == 0)
            options->sort_time = 1;
        else if (strcmp(value, "--sort=size") == 0)
            options->sort_size = 1;
        else
            return -1;

        return 0;
    }

    for (const char* option = value + 1; *option != '\0'; ++option) {
        switch (*option) {
        case 'a':
            options->all = 1;

            break;
        case 'A':
            options->almost_all = 1;

            break;
        case 'l':
            options->detailed = 1;

            break;
        case 'r':
            options->reverse = 1;

            break;
        case 't':
            options->sort_time = 1;

            break;
        case 'S':
            options->sort_size = 1;

            break;
        case 'R':
            options->recursive = 1;

            break;
        case 'd':
            options->directory_only = 1;

            break;
        case 'h':
            options->human = 1;

            break;
        case 'F':
            options->classify = 1;

            break;
        case 'p':
            options->slash_only = 1;

            break;
        case '1':
            options->one_per_line = 1;

            break;
        case 'C':
            options->columns = 1;

            break;
        default:
            return -1;
        }
    }

    return 0;
}

int main(int argc, char** argv) {
    cu_args    args;
    ls_options options;

    cu_args_init(&args, argc, argv);
    options_init(&options);

    /* The qsort comparator reads this, including on the no-operand path. */
    sort_options = &options;

    const char* path;

    if (argc == 1)
        return list_one(".", 0, &options);

    const char** operands = malloc((size_t) argc * sizeof *operands);
    if (operands == 0)
        return cu_error("ls", "out of memory");

    size_t operand_count = 0;

    while ((path = cu_args_next(&args)) != 0) {
        if (!args.options || path[0] != '-' || path[1] == '\0') {
            operands[operand_count++] = path;

            continue;
        }

        if (cu_arg_is(path, 0, "--help")) {
            free(operands);

            return cu_help_options(
                "ls", "[OPTION]... [FILE]...", "List information about the FILEs.",
                (const cu_option[]){
                    {'a', "all", NULL, "do not ignore entries starting with ."},
                    {'A', "almost-all", NULL, "do not list implied . and .."},
                    {'l', "long", NULL, "use a long listing format"},
                    {'r', "reverse", NULL, "reverse order while sorting"},
                    {'t', "sort", "time", "sort by modification time, newest first"},
                    {'S', NULL, NULL, "sort by file size, largest first"},
                    {'R', "recursive", NULL, "list subdirectories recursively"},
                    {'d', "directory", NULL,
                     "list directories themselves, not their contents"},
                    {'h', "human-readable", NULL, "with -l, print sizes like 1K 234M 2G"},
                    {'F', "classify", NULL, "append indicator (/=>@|) to entries"},
                    {'1', NULL, NULL, "list one file per line"},
                    {'C', NULL, NULL, "list entries by columns"}},
                12);
        }

        if (cu_is_version(path)) {
            free(operands);

            return cu_tool_version("ls");
        }

        if (parse_options(path, &options) != 0) {
            free(operands);

            return cu_error("ls", "unknown option");
        }
    }

    if (options.one_per_line)
        options.columns = 0;

    if (options.columns && options.width == 0)
        options.width = 80;

    int status = operand_count == 0 ? list_one(".", 0, &options)
                                    : list_operands(operands, operand_count, &options);

    free(operands);

    return status;
}
