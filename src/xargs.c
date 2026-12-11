#include "common.h"
#include <sys/wait.h>

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    char** items;
    size_t count;
    size_t capacity;
} string_list;

static int list_append(string_list* list, const char* text, size_t length) {
    if (list->count == list->capacity) {
        size_t next = list->capacity == 0 ? 32 : list->capacity * 2;

        char** grown = realloc(list->items, next * sizeof(char*));

        if (grown == NULL)
            return -1;

        list->items    = grown;
        list->capacity = next;
    }

    char* copy = malloc(length + 1);
    if (copy == NULL)
        return -1;

    memcpy(copy, text, length);

    copy[length] = '\0';

    list->items[list->count++] = copy;

    return 0;
}

static void list_free(string_list* list) {
    for (size_t index = 0; index < list->count; ++index) {
        free(list->items[index]);
    }

    free(list->items);
}

static int read_input(int fd, char** data, size_t* length) {
    size_t capacity = 8192;
    size_t used     = 0;

    char* buffer = malloc(capacity);

    if (buffer == NULL)
        return -1;

    for (;;) {
        if (used + 4096 + 1 > capacity) {
            capacity *= 2;

            char* grown = realloc(buffer, capacity);

            if (grown == NULL) {
                free(buffer);

                return -1;
            }

            buffer = grown;
        }

        long got = cu_read_some(fd, buffer + used, 4096);
        if (got < 0) {
            free(buffer);

            return -1;
        }

        if (got == 0)
            break;

        used += (size_t) got;
    }

    buffer[used] = '\0';
    *data        = buffer;
    *length      = used;

    return 0;
}

/* Whitespace separated words with quotes and backslash escapes. */
static int tokenize_words(const char* data, size_t length, string_list* items,
                          const char* end_marker) {
    size_t position = 0;

    while (position < length) {
        while (position < length && (data[position] == ' ' || data[position] == '\t' ||
                                     data[position] == '\n' || data[position] == '\v' ||
                                     data[position] == '\f' || data[position] == '\r')) {
            ++position;
        }

        if (position >= length)
            break;

        char item[PATH_MAX * 4];

        size_t used = 0;

        while (position < length) {
            char value = data[position];

            if (value == ' ' || value == '\t' || value == '\n' || value == '\v' ||
                value == '\f' || value == '\r')
                break;

            ++position;

            if (value == 39 || value == 34) {
                char quote = value;

                while (position < length && data[position] != quote) {
                    if (data[position] == 92 && quote == 34 && position + 1 < length)
                        ++position;

                    if (used + 1 < sizeof item)
                        item[used++] = data[position];

                    ++position;
                }

                if (position < length)
                    ++position;
            }
            else if (value == 92 && position < length) {
                if (used + 1 < sizeof item)
                    item[used++] = data[position];

                ++position;
            }
            else if (used + 1 < sizeof item) {
                item[used++] = value;
            }
        }

        if (end_marker != NULL && strlen(end_marker) == used &&
            memcmp(item, end_marker, used) == 0)
            break;

        if (list_append(items, item, used) != 0)
            return -1;
    }

    return 0;
}

/* Records separated by DELIMITER, no quoting. */
static int tokenize_records(const char* data, size_t length, string_list* items,
                            char delimiter) {
    size_t start = 0;

    for (size_t position = 0; position <= length; ++position) {
        if (position != length && data[position] != delimiter)
            continue;

        if (position > start) {
            if (list_append(items, data + start, position - start) != 0)
                return -1;
        }

        start = position + 1;
    }

    return 0;
}

static int run_command(char** arguments, int verbose) {
    if (verbose) {
        for (int index = 0; arguments[index] != NULL; ++index) {
            cu_puts_fd(CU_STDERR, index == 0 ? "" : " ");
            cu_puts_fd(CU_STDERR, arguments[index]);
        }

        cu_puts_fd(CU_STDERR, "\n");
    }

    pid_t child = fork();
    if (child < 0)
        return -1;

    if (child == 0) {
        execvp(arguments[0], arguments);
        _exit(127);
    }

    int status = 0;

    if (waitpid(child, &status, 0) != child)
        return -1;

    if (WIFSIGNALED(status))
        return 125;

    return WEXITSTATUS(status);
}

static int print_help(void) {
    static const cu_option options[] = {
        {'0', "null", NULL, "items are separated by a null, not whitespace"},
        {'a', "arg-file", "FILE", "read arguments from FILE, not standard input"},
        {'d', "delimiter", "DELIM", "items are separated by DELIM"},
        {'E', "eof", "EOF", "set end of file string to EOF"},
        {'I', "replace", "R", "replace R in INITIAL-ARGS with names read"},
        {'L', "max-lines", "N", "use at most N nonblank input lines per command"},
        {'n', "max-args", "N", "use at most N arguments per command line"},
        {'p', "interactive", NULL, "prompt before running each command"},
        {'P', "max-procs", "N", "run at most N processes at a time (1 is honoured)"},
        {'r', "no-run-if-empty", NULL, "do not run the command if the input is empty"},
        {'s', "max-chars", "N", "limit the command line to N characters"},
        {'t', "verbose", NULL, "print the command before executing it"},
        {'x', "exit", NULL, "exit if the size is exceeded"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("xargs", "[OPTION]... COMMAND [INITIAL-ARGS]...",
                           "Run COMMAND with arguments read from standard input.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"null", no_argument, NULL, '0'},
        {"arg-file", required_argument, NULL, 'a'},
        {"delimiter", required_argument, NULL, 'd'},
        {"eof", required_argument, NULL, 'E'},
        {"replace", required_argument, NULL, 'I'},
        {"max-lines", required_argument, NULL, 'L'},
        {"max-args", required_argument, NULL, 'n'},
        {"max-procs", required_argument, NULL, 'P'},
        {"no-run-if-empty", no_argument, NULL, 'r'},
        {"max-chars", required_argument, NULL, 's'},
        {"verbose", no_argument, NULL, 't'},
        {"exit", no_argument, NULL, 'x'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int  no_run           = 0;
    int  verbose          = 0;
    int  exit_on_overflow = 0;
    long max_args         = -1;
    long max_lines        = -1;
    long max_chars        = 131072;

    const char* replace    = NULL;
    const char* end_marker = NULL;
    const char* input_path = NULL;

    char delimiter        = '\n';
    int  custom_delimiter = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "0a:d:E:I:L:n:P:rs:txh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "0a:d:E:I:L:n:P:rs:txh", long_options,
                                 NULL)) != -1) {
        switch (option) {
        case '0':
            delimiter        = '\0';
            custom_delimiter = 1;

            break;
        case 'a':
            input_path = optarg;

            break;
        case 'd':
            custom_delimiter = 1;

            if (strcmp(optarg, "\\n") == 0)
                delimiter = '\n';
            else if (strcmp(optarg, "\\0") == 0)
                delimiter = '\0';
            else if (strcmp(optarg, "\\t") == 0)
                delimiter = '\t';
            else
                delimiter = optarg[0];

            break;
        case 'E':
            end_marker = optarg[0] == '\0' ? NULL : optarg;

            break;
        case 'I':
            replace   = optarg;
            max_lines = 1;

            break;
        case 'L':
            max_lines = strtol(optarg, NULL, 10);

            break;
        case 'n':
            max_args = strtol(optarg, NULL, 10);

            break;
        case 'P':
            break; /* one at a time */
        case 'r':
            no_run = 1;

            break;
        case 's':
            max_chars = strtol(optarg, NULL, 10);

            break;
        case 't':
            verbose = 1;

            break;
        case 'x':
            exit_on_overflow = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("xargs");
        default:
            return cu_usage("xargs", "[OPTION]... COMMAND [INITIAL-ARGS]...");
        }
    }

    int initial = optind;

    char* input = NULL;

    size_t length = 0;

    int input_fd = CU_STDIN;

    if (input_path != NULL) {
        input_fd = open(input_path, O_RDONLY);
        if (input_fd < 0)
            return cu_error("xargs", input_path);
    }

    if (read_input(input_fd, &input, &length) != 0)
        return cu_error("xargs", "cannot read input");

    if (input_fd != CU_STDIN)
        close(input_fd);

    string_list items = {0};

    int collected = custom_delimiter ? tokenize_records(input, length, &items, delimiter)
                                     : tokenize_words(input, length, &items, end_marker);

    free(input);

    if (collected != 0)
        return cu_error("xargs", "out of memory");

    if (items.count == 0) {
        if (!no_run && replace == NULL) {
            char* empty_command[argc + 2];

            int count = 0;

            if (optind < argc) {
                for (int index = optind; index < argc; ++index) {
                    empty_command[count++] = argv[index];
                }
            }
            else {
                empty_command[count++] = "echo";
            }

            empty_command[count] = NULL;

            int result = run_command(empty_command, verbose);

            list_free(&items);

            return result > 0 ? (result == 126 || result == 127 ? result : 123) : 0;
        }

        list_free(&items);

        return 0;
    }

    int status = 0;

    /* The command line: initial arguments, then the items. */
    size_t base = initial < argc ? (size_t) (argc - initial) : 0;

    char** command_template = malloc((base + 2) * sizeof(char*));

    if (command_template == NULL) {
        list_free(&items);

        return 1;
    }

    if (base == 0) {
        command_template[0] = "echo";
        base                = 1;
    }
    else {
        for (size_t index = 0; index < base; ++index) {
            command_template[index] = argv[initial + (int) index];
        }
    }

    command_template[base] = NULL;

    if (replace != NULL) {
        const size_t replace_length = strlen(replace);

        for (size_t index = 0; index < items.count; ++index) {
            char** arguments = malloc((base + 1) * sizeof(char*));
            if (arguments == NULL)
                break;

            for (size_t slot = 0; slot < base; ++slot) {
                const char* source = command_template[slot];

                size_t needed =
                    strlen(source) +
                    strlen(items.items[index]) * (replace_length != 0 ? 1 : 0) + 1;

                char* expanded = malloc(needed + 1);

                if (expanded == NULL) {
                    arguments[slot] = NULL;

                    break;
                }

                size_t used = 0;

                for (const char* cursor = source; *cursor != '\0';) {
                    if (replace_length != 0 &&
                        strncmp(cursor, replace, replace_length) == 0) {
                        size_t item_length = strlen(items.items[index]);

                        memcpy(expanded + used, items.items[index], item_length);

                        used += item_length;
                        cursor += replace_length;
                    }
                    else {
                        expanded[used++] = *cursor++;
                    }
                }

                expanded[used]  = '\0';
                arguments[slot] = expanded;
            }

            arguments[base] = NULL;

            int result = run_command(arguments, verbose);

            for (size_t slot = 0; slot < base; ++slot) {
                free(arguments[slot]);
            }

            free(arguments);

            if (result > 0) {
                status = 123;

                if (result == 127 || result == 126)
                    status = result;
            }
        }

        free(command_template);
        list_free(&items);

        return status;
    }

    size_t position = 0;

    while (position < items.count) {
        size_t batch      = 0;
        size_t characters = 0;

        for (size_t index = 0; index < base; ++index) {
            characters += strlen(command_template[index]) + 1;
        }

        while (position + batch < items.count) {
            size_t item_length = strlen(items.items[position + batch]);

            if (max_args >= 0 && batch >= (size_t) max_args)
                break;

            if (max_lines >= 0 && batch >= (size_t) max_lines)
                break;

            if (characters + item_length + 1 > (size_t) max_chars) {
                if (batch == 0)
                    return cu_error("xargs", "argument line too long");

                if (exit_on_overflow) {
                    status = 1;

                    position = items.count;

                    break;
                }

                break;
            }

            characters += item_length + 1;

            ++batch;
        }

        if (batch == 0)
            break;

        char** arguments = malloc((base + batch + 1) * sizeof(char*));
        if (arguments == NULL)
            break;

        for (size_t index = 0; index < base; ++index) {
            arguments[index] = command_template[index];
        }

        for (size_t index = 0; index < batch; ++index) {
            arguments[base + index] = items.items[position + index];
        }

        arguments[base + batch] = NULL;

        int result = run_command(arguments, verbose);

        free(arguments);

        if (result > 0) {
            if (result == 127 || result == 126)
                status = result;
            else if (result == 255)
                status = 124;
            else if (status == 0)
                status = 123;
        }

        position += batch;
    }

    free(command_template);
    list_free(&items);

    return status;
}
