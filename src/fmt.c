#include "common.h"
#include "records.h"

#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char*  data;
    size_t length;
    size_t space_after; /* blanks following the word in the input */
} fmt_word;

static unsigned long width = 75;
static unsigned long goal;
static int           goal_given;
static const char*   prefix;
static int           split_only;
static int           uniform;

static fmt_word* words;
static size_t    word_count;
static size_t    word_capacity;

static cu_buffer paragraph_indent;

static int is_blank(char value) {
    return value == ' ' || value == '\t';
}

static int ends_sentence(const char* data, size_t length) {
    size_t end = length;

    while (end > 0 && (data[end - 1] == '"' || data[end - 1] == '\'' ||
                       data[end - 1] == ')' || data[end - 1] == ']')) {
        --end;
    }

    if (end == 0)
        return 0;

    char value = data[end - 1];

    return value == '.' || value == '!' || value == '?';
}

static int add_word(const char* data, size_t length, size_t space_after) {
    if (word_count == word_capacity) {
        size_t next = word_capacity == 0 ? 64 : word_capacity * 2;

        fmt_word* grown = realloc(words, next * sizeof *grown);

        if (grown == NULL)
            return -1;

        words         = grown;
        word_capacity = next;
    }

    char* copy = malloc(length == 0 ? 1 : length);
    if (copy == NULL)
        return -1;

    memcpy(copy, data, length);

    words[word_count].data        = copy;
    words[word_count].length      = length;
    words[word_count].space_after = space_after;

    ++word_count;

    return 0;
}

static void clear_words(void) {
    for (size_t index = 0; index < word_count; ++index) {
        free(words[index].data);
    }

    word_count = 0;
}

/* Add the words of CONTENT[START..LENGTH) to the paragraph. */
static int add_line(const char* content, size_t start, size_t length) {
    size_t position = start;

    while (position < length) {
        while (position < length && is_blank(content[position])) {
            ++position;
        }

        if (position == length)
            break;

        size_t begin = position;

        while (position < length && !is_blank(content[position])) {
            ++position;
        }

        size_t spaces = 0;

        while (position + spaces < length && is_blank(content[position + spaces])) {
            ++spaces;
        }

        if (position + spaces >= length)
            spaces = 0; /* end of line: the join decides the spacing */

        if (add_word(content + begin, position - begin, spaces) != 0)
            return -1;
    }

    return 0;
}

static size_t gap(size_t index) {
    if (uniform)
        return 1;

    if (words[index].space_after != 0)
        return words[index].space_after;

    return ends_sentence(words[index].data, words[index].length) ? 2 : 1;
}

static int write_text(const char* data, size_t length) {
    return cu_write_all(CU_STDOUT, data, length);
}

/* Optimal fill for the collected paragraph, following fmt's cost model:
 * (goal - length)^2 plus a penalty for ragged neighbours. */
static int flush_paragraph(size_t indent_length) {
    if (word_count == 0)
        return 0;

    size_t count = word_count;

    long long* cost        = malloc((count + 1) * sizeof *cost);
    size_t*    next        = malloc((count + 1) * sizeof *next);
    size_t*    line_length = malloc((count + 1) * sizeof *line_length);

    if (cost == NULL || next == NULL || line_length == NULL) {
        free(cost);
        free(next);
        free(line_length);

        return -1;
    }

    cost[count]        = 0;
    next[count]        = count;
    line_length[count] = 0;

    for (size_t start = count; start-- > 0;) {
        long long best   = LLONG_MAX / 4;
        size_t    length = indent_length + words[start].length;
        size_t    stop   = start + 1;

        for (;;) {
            long long candidate;

            if (stop == count) {
                candidate = 0;
            }
            else {
                long long difference = (long long) goal - (long long) length;

                candidate = 100 * difference * difference;

                if (next[stop] != count) {
                    long long ragged = (long long) length - (long long) line_length[stop];

                    candidate += 50 * ragged * ragged;
                }

                candidate += cost[stop];
            }

            if (candidate < best) {
                best               = candidate;
                next[start]        = stop;
                line_length[start] = length;
            }

            if (stop == count)
                break;

            length += gap(stop - 1) + words[stop].length;

            ++stop;

            if (length >= width)
                break;
        }

        cost[start] = best + 4900;
    }

    cu_buffer output;

    cu_buffer_init(&output);

    int status = 0;

    for (size_t start = 0; start < count;) {
        size_t stop = next[start];

        if (start != 0 || paragraph_indent.length != 0) {
            if (cu_buffer_append(&output, paragraph_indent.data,
                                 paragraph_indent.length) != 0) {
                status = -1;

                break;
            }
        }

        for (size_t word = start; word < stop; ++word) {
            if (word != start) {
                size_t spaces = gap(word - 1);

                for (size_t space = 0; space < spaces; ++space) {
                    if (cu_buffer_push(&output, ' ') != 0) {
                        status = -1;

                        goto done;
                    }
                }
            }

            if (cu_buffer_append(&output, words[word].data, words[word].length) != 0) {
                status = -1;

                goto done;
            }
        }

        if (cu_buffer_push(&output, '\n') != 0) {
            status = -1;

            break;
        }

        start = stop;
    }

done:

    if (status == 0 && cu_buffer_flush(&output, CU_STDOUT) != 0)
        status = -1;

    cu_buffer_free(&output);

    free(cost);
    free(next);
    free(line_length);

    clear_words();

    paragraph_indent.length = 0;

    return status;
}

static int starts_with(const char* line, size_t length, const char* text) {
    size_t text_length = strlen(text);

    return length >= text_length && memcmp(line, text, text_length) == 0;
}

static int format_line(const cu_record* line, int* paragraph_open,
                       size_t* indent_length) {
    const char* content = line->data;

    size_t length = line->length;

    if (prefix != NULL) {
        if (!starts_with(content, length, prefix)) {
            if (*paragraph_open && flush_paragraph(*indent_length) != 0)
                return -1;

            *paragraph_open = 0;

            if (write_text(content, length) != 0 || write_text("\n", 1) != 0)
                return -1;

            return 0;
        }

        content += strlen(prefix);
        length -= strlen(prefix);
    }

    size_t indent = 0;

    while (indent < length && is_blank(content[indent])) {
        ++indent;
    }

    int blank = indent == length;

    if (blank || (*paragraph_open && indent != *indent_length)) {
        if (*paragraph_open && flush_paragraph(*indent_length) != 0)
            return -1;

        *paragraph_open = 0;

        if (blank) {
            if (write_text(content, length) != 0 || write_text("\n", 1) != 0)
                return -1;

            return 0;
        }
    }

    if (!*paragraph_open) {
        if (prefix != NULL &&
            cu_buffer_append(&paragraph_indent, prefix, strlen(prefix)) != 0)
            return -1;

        if (cu_buffer_append(&paragraph_indent, content, indent) != 0)
            return -1;

        *indent_length  = paragraph_indent.length;
        *paragraph_open = 1;
    }

    if (add_line(content, indent, length) != 0)
        return -1;

    if (split_only && flush_paragraph(*indent_length) != 0)
        return -1;

    if (split_only)
        *paragraph_open = 0;

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'g', "goal", "WIDTH", "goal width (default of 93% of width)"},
        {'p', "prefix", "STRING",
         "reformat only lines beginning with STRING,\n"
         "                          reattaching the prefix to reformatted lines"},
        {'s', "split-only", NULL, "split long lines, but do not refill"},
        {'u', "uniform-spacing", NULL, "one space between words, two after sentences"},
        {'w', "width", "WIDTH", "maximum line width (default of 75 columns)"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "fmt", "[-WIDTH] [OPTION]... [FILE]...",
        "Reformat each paragraph in the FILE(s), writing to standard\n"
        "output.  The option -WIDTH is an abbreviated form of --width\n"
        "DIGITS.  With no FILE, or when FILE is -, read standard input.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("fmt", "[-WIDTH] [OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    width      = 75;
    goal       = 0;
    goal_given = 0;
    prefix     = NULL;
    split_only = 0;
    uniform    = 0;
    word_count = 0;

    static const struct option long_options[] = {
        {"goal", required_argument, NULL, 'g'},
        {"prefix", required_argument, NULL, 'p'},
        {"split-only", no_argument, NULL, 's'},
        {"uniform-spacing", no_argument, NULL, 'u'},
        {"width", required_argument, NULL, 'w'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "g:p:suw:hV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "g:p:suw:hV", long_options, NULL)) != -1) {
        switch (option) {
        case 'g': {
            char* end = NULL;

            goal = strtoul(optarg, &end, 10);

            if (end == optarg || *end != '\0')
                return cu_error("fmt", "invalid goal width");

            goal_given = 1;

            break;
        }
        case 'p':
            prefix = optarg;

            break;
        case 's':
            split_only = 1;

            break;
        case 'u':
            uniform = 1;

            break;
        case 'w': {
            char* end = NULL;

            width = strtoul(optarg, &end, 10);

            if (end == optarg || *end != '\0' || width == 0)
                return cu_error("fmt", "invalid width");

            break;
        }
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("fmt");
        default:
            return usage();
        }
    }

    if (goal_given && goal > width)
        width = goal + 10;

    if (!goal_given)
        goal = width * 187 / 200;

    if (goal > width)
        goal = width;

    cu_buffer_init(&paragraph_indent);

    int    status         = 0;
    int    paragraph_open = 0;
    size_t indent_length  = 0;

    int inputs = optind == argc ? 1 : argc - optind;

    for (int index = 0; index < inputs; ++index) {
        const char* path = optind == argc ? "-" : argv[optind + index];

        int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

        if (fd < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

            status = cu_error("fmt", message);

            continue;
        }

        cu_record_list lines;

        cu_record_list_init(&lines);

        if (cu_read_records(fd, '\n', &lines) != 0) {
            status = cu_error("fmt", "read error");
        }
        else {
            for (size_t line = 0; line < lines.count; ++line) {
                if (format_line(&lines.records[line], &paragraph_open, &indent_length) !=
                    0) {
                    status = cu_error("fmt", "write error");

                    break;
                }
            }
        }

        cu_record_list_free(&lines);

        if (fd != CU_STDIN)
            status |= cu_close(fd, "fmt", path) != 0 ? 1 : 0;

        if (status != 0)
            break;
    }

    if (paragraph_open && flush_paragraph(indent_length) != 0)
        status = cu_error("fmt", "write error");

    cu_buffer_free(&paragraph_indent);

    return status;
}
