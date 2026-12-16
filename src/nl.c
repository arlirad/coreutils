#include "common.h"

#include <ctype.h>
#include <fcntl.h>
#include <getopt.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    STYLE_ALL,
    STYLE_NONEMPTY,
    STYLE_NONE,
    STYLE_REGEX,
};

enum {
    SECTION_HEADER,
    SECTION_BODY,
    SECTION_FOOTER,
};

enum {
    FORMAT_LEFT,
    FORMAT_RIGHT,
    FORMAT_ZERO,
};

typedef struct {
    int     style;
    regex_t expression;
    int     compiled;
} nl_style;

static nl_style    header_style;
static nl_style    body_style;
static nl_style    footer_style;
static char        header_delimiter[7];
static char        body_delimiter[5];
static char        footer_delimiter[3];
static long        line_number   = 1;
static long        start_number  = 1;
static long        increment     = 1;
static long        join_blank    = 1;
static int         width         = 6;
static int         number_format = FORMAT_RIGHT;
static const char* separator     = "\t";
static int         no_renumber;

static void free_style(nl_style* style) {
    if (style->compiled) {
        regfree(&style->expression);

        style->compiled = 0;
    }
}

static int parse_style(nl_style* style, const char* text) {
    free_style(style);

    switch (text[0]) {
    case 'a':
        style->style = STYLE_ALL;

        return 0;
    case 't':
        style->style = STYLE_NONEMPTY;

        return 0;
    case 'n':
        style->style = STYLE_NONE;

        return 0;
    case 'p': {
        int status = regcomp(&style->expression, text + 1, 0);
        if (status != 0) {
            char message[256];

            regerror(status, &style->expression, message, sizeof message);

            return cu_error("nl", message);
        }

        style->style    = STYLE_REGEX;
        style->compiled = 1;

        return 0;
    }
    }

    return cu_error("nl", "invalid numbering style");
}

static void set_section_delimiters(const char* text) {
    char first  = text[0];
    char second = text[1];

    snprintf(header_delimiter, sizeof header_delimiter, "%c%c%c%c%c%c", first, second,
             first, second, first, second);
    snprintf(body_delimiter, sizeof body_delimiter, "%c%c%c%c", first, second, first,
             second);
    snprintf(footer_delimiter, sizeof footer_delimiter, "%c%c", first, second);
}

/* A section delimiter is a line consisting of the delimiter characters only;
 * the newline is not part of the comparison. */
static int section_of(const char* line, size_t length) {
    if (length != 0 && line[length - 1] == '\n')
        --length;

    size_t header_length = strlen(header_delimiter);

    if (length == header_length && memcmp(line, header_delimiter, header_length) == 0)
        return SECTION_HEADER;

    size_t body_length = strlen(body_delimiter);

    if (length == body_length && memcmp(line, body_delimiter, body_length) == 0)
        return SECTION_BODY;

    size_t footer_length = strlen(footer_delimiter);

    if (length == footer_length && memcmp(line, footer_delimiter, footer_length) == 0)
        return SECTION_FOOTER;

    return -1;
}

static int blank_line(const char* line, size_t length) {
    return length == 0 || (length == 1 && line[0] == '\n');
}

static int style_numbers(const nl_style* style, const char* line, size_t length,
                         int blank, unsigned long blank_run) {
    switch (style->style) {
    case STYLE_ALL:
        if (!blank)
            return 1;

        return blank_run % (unsigned long) join_blank == 0;
    case STYLE_NONEMPTY:
        return !blank;
    case STYLE_REGEX: {
        size_t content = length;

        if (content != 0 && line[content - 1] == '\n')
            --content;

        char* copy = malloc(content + 1);

        int match;

        if (copy == NULL)
            return -1;

        memcpy(copy, line, content);

        copy[content] = '\0';

        match = regexec(&style->expression, copy, 0, NULL, 0) == 0;

        free(copy);

        return match;
    }
    }

    return 0;
}

static int write_number(long number) {
    char buffer[64];
    int  length;

    switch (number_format) {
    case FORMAT_LEFT:
        length = snprintf(buffer, sizeof buffer, "%-*ld", width, number);

        break;
    case FORMAT_ZERO:
        length = snprintf(buffer, sizeof buffer, "%0*ld", width, number);

        break;
    default:
        length = snprintf(buffer, sizeof buffer, "%*ld", width, number);

        break;
    }

    if (length < 0 || (size_t) length >= sizeof buffer)
        return -1;

    if (cu_write_all(CU_STDOUT, buffer, (size_t) length) < 0)
        return -1;

    return cu_puts_fd(CU_STDOUT, separator);
}

static int write_padding(void) {
    char spaces[64];

    memset(spaces, ' ', sizeof spaces);

    size_t count = (width < 0 ? 0 : (size_t) width) + strlen(separator);

    while (count != 0) {
        size_t chunk = count < sizeof spaces ? count : sizeof spaces;

        if (cu_write_all(CU_STDOUT, spaces, chunk) < 0)
            return -1;

        count -= chunk;
    }

    return 0;
}

static int nl_fd(int fd, const char* name) {
    cu_line_reader reader;

    cu_line_reader_init(&reader, fd);

    int           section   = SECTION_BODY;
    unsigned long blank_run = 0;
    int           status    = 0;

    for (;;) {
        int read_status = cu_read_line(&reader);
        if (read_status == 0)
            break;

        if (read_status < 0) {
            status = read_status == -2 ? cu_error("nl", "out of memory")
                                       : cu_error("nl", name);

            break;
        }

        const char* line = reader.line;

        size_t length = reader.line_length;

        int next_section = section_of(line, length);

        if (next_section >= 0) {
            if (!no_renumber)
                line_number = start_number;

            section   = next_section;
            blank_run = 0;

            if (cu_puts_fd(CU_STDOUT, "\n") < 0) {
                status = 1;

                break;
            }

            continue;
        }

        int blank = blank_line(line, length);
        if (blank)
            ++blank_run;
        else
            blank_run = 0;

        const nl_style* style = section == SECTION_HEADER   ? &header_style
                                : section == SECTION_FOOTER ? &footer_style
                                                            : &body_style;

        int numbered = style_numbers(style, line, length, blank, blank_run);

        if (numbered < 0) {
            status = cu_error("nl", "out of memory");

            break;
        }

        if (numbered) {
            if (write_number(line_number) < 0) {
                status = 1;

                break;
            }

            line_number += increment;
        }
        else if (write_padding() < 0) {
            status = 1;

            break;
        }

        if (cu_write_all(CU_STDOUT, line, length) < 0) {
            status = 1;

            break;
        }
    }

    cu_line_reader_destroy(&reader);

    return status;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'b', "body-numbering", "STYLE", "use STYLE for numbering body lines"},
        {'d', "section-delimiter", "CC", "use CC for separating logical pages"},
        {'f', "footer-numbering", "STYLE", "use STYLE for numbering footer lines"},
        {'h', "header-numbering", "STYLE", "use STYLE for numbering header lines"},
        {'i', "line-increment", "NUMBER", "line number increment at each line"},
        {'l', "join-blank-lines", "NUMBER", "group of NUMBER empty lines counted as one"},
        {'n', "number-format", "FORMAT", "insert line numbers according to FORMAT"},
        {'p', "no-renumber", NULL, "do not reset numbering after special delimiters"},
        {'s', "number-separator", "STRING", "add STRING after (possible) line number"},
        {'v', "starting-line-number", "NUMBER", "first line number on each logical page"},
        {'w', "number-width", "NUMBER", "number of columns for line numbers"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "nl", "[OPTION]... [FILE]...",
        "Write each FILE to standard output, with line numbers added.\n"
        "STYLE is one of:\n"
        "  a      number all lines\n"
        "  t      number only nonempty lines\n"
        "  n      number no lines\n"
        "  pBRE   number only lines that contain a match for the basic regular\n"
        "         expression, BRE\n"
        "FORMAT is one of:\n"
        "  ln     left justified, no leading zeros\n"
        "  rn     right justified, no leading zeros\n"
        "  rz     right justified, leading zeros",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("nl", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    header_style.style = STYLE_NONE;
    body_style.style   = STYLE_NONEMPTY;
    footer_style.style = STYLE_NONE;
    line_number        = 1;
    start_number       = 1;
    increment          = 1;
    join_blank         = 1;
    width              = 6;
    number_format      = FORMAT_RIGHT;
    separator          = "\t";
    no_renumber        = 0;

    set_section_delimiters("\\:");

    static const struct option long_options[] = {
        {"body-numbering", required_argument, NULL, 'b'},
        {"section-delimiter", required_argument, NULL, 'd'},
        {"footer-numbering", required_argument, NULL, 'f'},
        {"header-numbering", required_argument, NULL, 'h'},
        {"line-increment", required_argument, NULL, 'i'},
        {"join-blank-lines", required_argument, NULL, 'l'},
        {"number-format", required_argument, NULL, 'n'},
        {"no-renumber", no_argument, NULL, 'p'},
        {"number-separator", required_argument, NULL, 's'},
        {"starting-line-number", required_argument, NULL, 'v'},
        {"number-width", required_argument, NULL, 'w'},
        {"help", no_argument, NULL, 'H'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "b:d:f:h:i:l:n:ps:v:w:HV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "b:d:f:h:i:l:n:ps:v:w:HV", long_options,
                                 NULL)) != -1) {
        switch (option) {
        case 'b':
            if (parse_style(&body_style, optarg) != 0)
                return 1;

            break;
        case 'd':
            if (strlen(optarg) != 2)
                return cu_error("nl", "invalid section delimiter");

            set_section_delimiters(optarg);

            break;
        case 'f':
            if (parse_style(&footer_style, optarg) != 0)
                return 1;

            break;
        case 'h':
            if (parse_style(&header_style, optarg) != 0)
                return 1;

            break;
        case 'i':
            increment = strtol(optarg, NULL, 10);

            break;
        case 'l':
            join_blank = strtol(optarg, NULL, 10);
            if (join_blank <= 0)
                return cu_error("nl", "invalid line number increment");

            break;
        case 'n':
            if (strcmp(optarg, "ln") == 0)
                number_format = FORMAT_LEFT;
            else if (strcmp(optarg, "rn") == 0)
                number_format = FORMAT_RIGHT;
            else if (strcmp(optarg, "rz") == 0)
                number_format = FORMAT_ZERO;
            else
                return cu_error("nl", "invalid line number field format");

            break;
        case 'p':
            no_renumber = 1;

            break;
        case 's':
            separator = optarg;

            break;
        case 'v':
            start_number = strtol(optarg, NULL, 10);

            break;
        case 'w':
            width = (int) strtol(optarg, NULL, 10);

            break;
        case 'H':
            return print_help();
        case 'V':
            return cu_tool_version("nl");
        default:
            return usage();
        }
    }

    line_number = start_number;

    int status = 0;

    if (optind == argc) {
        status = nl_fd(CU_STDIN, "-");
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

            if (fd < 0) {
                char message[256];

                snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

                status = cu_error("nl", message);

                continue;
            }

            status |= nl_fd(fd, path);

            if (fd != CU_STDIN)
                status |= cu_close(fd, "nl", path) != 0 ? 1 : 0;
        }
    }

    free_style(&header_style);
    free_style(&body_style);
    free_style(&footer_style);

    return status;
}
