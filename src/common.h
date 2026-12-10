#pragma once

#include <errno.h>
#include <getopt.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CU_STDIN 0
#define CU_STDOUT 1
#define CU_STDERR 2

typedef struct {
    int    argc;
    char** argv;
    int    index;
    int    options;
} cu_args;

static long cu_read_some(int fd, void* buffer, size_t length) {
    for (;;) {
        long got = read(fd, buffer, (unsigned long) length);

        if (got < 0 && errno == EINTR)
            continue;

        return got;
    }
}

static int cu_write_all(int fd, const void* data, size_t length) {
    const char* bytes = (const char*) data;

    while (length != 0) {
        long written = write(fd, bytes, (unsigned long) length);

        if (written < 0 && errno == EINTR)
            continue;

        if (written == 0) {
            errno = EPIPE;

            return -1;
        }

        if (written < 0)
            return -1;

        bytes += written;
        length -= (size_t) written;
    }

    return 0;
}

/* GNU getopt permutes: options may follow operands.  The Astia getopt stops at
 * the first non-option, so move the options (and the "--" terminator) ahead of
 * the operands, keeping the relative order of both groups.  An option's
 * separate argument travels with it, which needs the same OPTSTRING and
 * LONG_OPTIONS the tool passes to getopt_long. */
static void cu_permute_arguments(int argc, char** argv, const char* optstring,
                                 const struct option* long_options) {
    if (argc <= 2)
        return;

    char** ordered = malloc((size_t) argc * sizeof(char*));
    int*   kind    = malloc((size_t) argc * sizeof(int));

    if (ordered == NULL || kind == NULL) {
        free(ordered);
        free(kind);

        return;
    }

    const char* short_options = optstring;

    while (*short_options == ':' || *short_options == '+' || *short_options == '-') {
        ++short_options;
    }

    int after_terminator = 0;

    kind[0] = 0;

    for (int index = 1; index < argc; ++index) {
        char* argument = argv[index];

        if (after_terminator || argument[0] != '-' || argument[1] == '\0') {
            kind[index] = 0;

            continue;
        }

        kind[index] = 1;

        if (argument[1] == '-') {
            if (argument[2] == '\0') {
                after_terminator = 1;

                continue;
            }

            const char* equals = strchr(argument + 2, '=');

            size_t length =
                equals != NULL ? (size_t) (equals - argument - 2) : strlen(argument + 2);
            int needs = 0;

            if (equals == NULL && long_options != NULL) {
                for (int entry = 0; long_options[entry].name != NULL; ++entry) {
                    if (strlen(long_options[entry].name) == length &&
                        strncmp(long_options[entry].name, argument + 2, length) == 0) {
                        needs = long_options[entry].has_arg == required_argument;

                        break;
                    }
                }
            }

            if (needs && index + 1 < argc)
                kind[++index] = 2;

            continue;
        }

        for (int position = 1; argument[position] != '\0'; ++position) {
            const char* spec = strchr(short_options, argument[position]);

            if (spec == NULL || spec[1] != ':')
                continue;

            if (argument[position + 1] == '\0' && index + 1 < argc)
                kind[++index] = 2;

            break;
        }
    }

    size_t next = 0;

    ordered[next++] = argv[0];

    for (int index = 1; index < argc; ++index) {
        if (kind[index] != 0)
            ordered[next++] = argv[index];
    }

    for (int index = 1; index < argc; ++index) {
        if (kind[index] == 0)
            ordered[next++] = argv[index];
    }

    for (int index = 1; index < argc; ++index) {
        argv[index] = ordered[index];
    }

    free(ordered);
    free(kind);
}

static char* cu_child_path(const char* parent, const char* name) {
    size_t parent_length = strlen(parent);
    size_t name_length   = strlen(name);
    int    slash         = parent_length != 0 && parent[parent_length - 1] != '/';

    char* result = malloc(parent_length + (size_t) slash + name_length + 1);
    if (result == 0)
        return 0;

    memcpy(result, parent, parent_length);

    if (slash)
        result[parent_length++] = '/';

    memcpy(result + parent_length, name, name_length + 1);

    return result;
}

typedef struct {
    unsigned char* items;
    size_t         count;
    size_t         capacity;
    size_t         item_size;
} cu_stack;

static void cu_stack_init(cu_stack* stack, size_t item_size) {
    stack->items     = 0;
    stack->count     = 0;
    stack->capacity  = 0;
    stack->item_size = item_size;
}

static void cu_stack_destroy(cu_stack* stack) {
    free(stack->items);

    stack->items    = 0;
    stack->count    = 0;
    stack->capacity = 0;
}

static void* cu_stack_top(const cu_stack* stack) {
    if (stack->count == 0)
        return 0;

    return stack->items + (stack->count - 1) * stack->item_size;
}

static int cu_stack_push(cu_stack* stack, const void* item) {
    if (stack->count == stack->capacity) {
        size_t next_capacity = stack->capacity == 0 ? 8 : stack->capacity * 2;

        unsigned char* grown = realloc(stack->items, next_capacity * stack->item_size);
        if (grown == 0)
            return -1;

        stack->items    = grown;
        stack->capacity = next_capacity;
    }

    memcpy(stack->items + stack->count * stack->item_size, item, stack->item_size);
    ++stack->count;

    return 0;
}

static void cu_stack_pop(cu_stack* stack) {
    if (stack->count != 0)
        --stack->count;
}

typedef struct {
    int    fd;
    char   chunk[4096];
    size_t chunk_offset;
    size_t chunk_length;
    char*  line;
    size_t line_capacity;
    size_t line_length;
} cu_line_reader;

static void cu_line_reader_init(cu_line_reader* reader, int fd) {
    reader->fd            = fd;
    reader->chunk_offset  = 0;
    reader->chunk_length  = 0;
    reader->line          = 0;
    reader->line_capacity = 0;
    reader->line_length   = 0;
}

static void cu_line_reader_destroy(cu_line_reader* reader) {
    free(reader->line);

    reader->line = 0;
}

static int cu_line_reserve(cu_line_reader* reader, size_t extra) {
    size_t needed = reader->line_length + extra + 1;

    if (needed <= reader->line_capacity)
        return 0;

    size_t next = reader->line_capacity == 0 ? 4096 : reader->line_capacity;

    char* grown;

    while (next < needed) {
        next *= 2;
    }

    grown = (char*) realloc(reader->line, next);
    if (grown == 0)
        return -2;

    reader->line          = grown;
    reader->line_capacity = next;

    return 0;
}

static int cu_read_line(cu_line_reader* reader) {
    reader->line_length = 0;

    for (;;) {
        if (reader->chunk_offset == reader->chunk_length) {
            long got = cu_read_some(reader->fd, reader->chunk, sizeof reader->chunk);
            if (got < 0)
                return -1;

            if (got == 0) {
                if (reader->line_length == 0)
                    return 0;

                break;
            }

            reader->chunk_offset = 0;
            reader->chunk_length = (size_t) got;
        }

        char* newline = memchr(reader->chunk + reader->chunk_offset, '\n',
                               reader->chunk_length - reader->chunk_offset);

        size_t take =
            newline != 0 ? (size_t) (newline - (reader->chunk + reader->chunk_offset)) + 1
                         : reader->chunk_length - reader->chunk_offset;

        int status = cu_line_reserve(reader, take);
        if (status != 0)
            return status;

        memcpy(reader->line + reader->line_length, reader->chunk + reader->chunk_offset,
               take);

        reader->line_length += take;
        reader->chunk_offset += take;

        if (newline != 0)
            break;
    }

    reader->line[reader->line_length] = '\0';

    return 1;
}

static int cu_puts(const char* text) {
    size_t length = 0;

    while (text[length] != '\0') {
        ++length;
    }

    return cu_write_all(CU_STDOUT, text, length);
}

static int cu_puts_fd(int fd, const char* text) {
    return cu_write_all(fd, text, __builtin_strlen(text));
}

static void cu_args_init(cu_args* args, int argc, char** argv) {
    args->argc    = argc;
    args->argv    = argv;
    args->index   = 1;
    args->options = 1;
}

/* Return the next operand.  Options are left to the utility so each command
 * can keep its own small, documented option set. */
static const char* cu_args_next(cu_args* args) {
    while (args->index < args->argc) {
        const char* value = args->argv[args->index++];

        if (args->options && value[0] == '-' && value[1] == '-' && value[2] == '\0') {
            args->options = 0;

            continue;
        }

        return value;
    }

    return 0;
}

static int cu_arg_is(const char* value, const char* short_name, const char* long_name) {
    return (short_name != 0 && __builtin_strcmp(value, short_name) == 0) ||
           (long_name != 0 && __builtin_strcmp(value, long_name) == 0);
}

static int cu_is_help(const char* value) {
    return cu_arg_is(value, "-h", "--help");
}

static int cu_is_version(const char* value) {
    return __builtin_strcmp(value, "--version") == 0;
}

static int cu_usage(const char* name, const char* synopsis) {
    cu_puts_fd(CU_STDERR, "usage: ");
    cu_puts_fd(CU_STDERR, name);

    if (synopsis[0] != '\0') {
        cu_puts_fd(CU_STDERR, " ");
        cu_puts_fd(CU_STDERR, synopsis);
    }

    cu_puts_fd(CU_STDERR, "\n");

    /* The standard utilities use EXIT_FAILURE for usage errors. */
    return 1;
}

static int cu_help(const char* name, const char* synopsis, const char* details) {
    cu_puts_fd(CU_STDOUT, "Usage: ");
    cu_puts_fd(CU_STDOUT, name);

    if (synopsis[0] != '\0') {
        cu_puts_fd(CU_STDOUT, " ");
        cu_puts_fd(CU_STDOUT, synopsis);
    }

    cu_puts_fd(CU_STDOUT, "\n\n");
    cu_puts_fd(CU_STDOUT, details);
    cu_puts_fd(CU_STDOUT, "\n");

    return 0;
}

/* One row of a utility's option table for cu_help_options.  SHORT_NAME is 0
 * for a long-only option, LONG_NAME is NULL for a short-only one, and
 * ARGUMENT is the placeholder (already bracketed when optional) or NULL. */
typedef struct {
    char        short_name;
    const char* long_name;
    const char* argument;
    const char* description;
} cu_option;

static size_t cu_option_prefix(const cu_option* option, char* buffer, size_t capacity) {
    size_t used = 0;

    if (option->short_name != 0) {
        if (used + 1 < capacity)
            buffer[used++] = '-';

        if (used + 1 < capacity)
            buffer[used++] = option->short_name;

        if (option->long_name != NULL) {
            if (used + 2 < capacity) {
                buffer[used++] = ',';
                buffer[used++] = ' ';
            }
        }
    }
    else if (option->long_name != NULL) {
        /* Align a long-only option under the long name of "-x, --name". */
        for (int space = 0; space < 4 && used + 1 < capacity; ++space) {
            buffer[used++] = ' ';
        }
    }

    if (option->long_name != NULL) {
        for (int dash = 0; dash < 2 && used + 1 < capacity; ++dash) {
            buffer[used++] = '-';
        }

        for (const char* cursor = option->long_name;
             *cursor != '\0' && used + 1 < capacity;) {
            buffer[used++] = *cursor++;
        }
    }

    if (option->argument != NULL) {
        char separator = option->long_name != NULL ? '=' : ' ';

        if (used + 1 < capacity)
            buffer[used++] = separator;

        for (const char* cursor = option->argument;
             *cursor != '\0' && used + 1 < capacity;) {
            buffer[used++] = *cursor++;
        }
    }

    buffer[used] = '\0';

    return used;
}

static int cu_print_options(const cu_option* options, size_t count) {
    size_t width = 0;

    for (size_t index = 0; index < count; ++index) {
        char   prefix[96];
        size_t length = cu_option_prefix(&options[index], prefix, sizeof prefix);

        if (length > width)
            width = length;
    }

    for (size_t index = 0; index < count; ++index) {
        char   prefix[96];
        size_t length = cu_option_prefix(&options[index], prefix, sizeof prefix);

        if (cu_puts_fd(CU_STDOUT, "  ") < 0 ||
            cu_write_all(CU_STDOUT, prefix, length) < 0)
            return -1;

        for (size_t pad = length; pad < width + 2; ++pad) {
            if (cu_puts_fd(CU_STDOUT, " ") < 0)
                return -1;
        }

        if (cu_puts_fd(CU_STDOUT, options[index].description) < 0 ||
            cu_puts_fd(CU_STDOUT, "\n") < 0)
            return -1;
    }

    return 0;
}

static int cu_help_options(const char* name, const char* synopsis, const char* details,
                           const cu_option* options, size_t count) {
    cu_puts_fd(CU_STDOUT, "Usage: ");
    cu_puts_fd(CU_STDOUT, name);

    if (synopsis != NULL && synopsis[0] != '\0') {
        cu_puts_fd(CU_STDOUT, " ");
        cu_puts_fd(CU_STDOUT, synopsis);
    }

    cu_puts_fd(CU_STDOUT, "\n\n");

    if (details != NULL && details[0] != '\0') {
        cu_puts_fd(CU_STDOUT, details);
        cu_puts_fd(CU_STDOUT, "\n\n");
    }

    return cu_print_options(options, count) < 0 ? 1 : 0;
}

static void cu_try_help(const char* name) {
    cu_puts_fd(CU_STDERR, "Try '");
    cu_puts_fd(CU_STDERR, name);
    cu_puts_fd(CU_STDERR, " --help' for more information.\n");
}

static int cu_version(const char* name) {
    cu_puts_fd(CU_STDOUT, name);
    cu_puts_fd(CU_STDOUT, " (Astia coreutils) 0.1\n");

    return 0;
}

static int cu_error(const char* name, const char* detail) {
    cu_write_all(CU_STDERR, name, __builtin_strlen(name));
    cu_write_all(CU_STDERR, ": ", 2);
    cu_write_all(CU_STDERR, detail, __builtin_strlen(detail));
    cu_write_all(CU_STDERR, "\n", 1);

    return 1;
}

/* Close a descriptor the utility opened and fold a failure into its exit
 * status.  close() is the last point where a delayed-write or remote backend
 * can report lost data, so the caller must not ignore it.  Do not retry on
 * EINTR: POSIX leaves the descriptor state unspecified after an interrupted
 * close, and Linux has already released it.
 *
 * Callers must only pass descriptors opened by the utility itself.  Standard
 * input, output, and error belong to the invoking process and must not be
 * closed here. */
static int cu_close(int fd, const char* utility, const char* name) {
    if (close(fd) == 0)
        return 0;

    cu_puts_fd(CU_STDERR, utility);
    cu_puts_fd(CU_STDERR, ": ");
    cu_puts_fd(CU_STDERR, name);
    cu_puts_fd(CU_STDERR, ": close failed\n");

    return 1;
}
