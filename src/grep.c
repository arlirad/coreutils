#include "common.h"
#include "grep_regex.h"

#include <fcntl.h>
#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    gre_regex* regexes;
    size_t     regex_count;
    size_t     regex_capacity;
    char**     fixed;
    size_t     fixed_count;
    size_t     fixed_capacity;
} grep_patterns;

typedef struct {
    int           invert;
    int           numbered;
    int           insensitive;
    int           names;
    int           fixed_strings;
    int           count_only;
    int           list_match;
    int           list_no_match;
    int           quiet;
    int           suppress_errors;
    unsigned long max_count; /* 0 = unlimited */
} grep_options;

static int patterns_add_regex(grep_patterns* patterns, const char* text,
                              int insensitive) {
    if (patterns->regex_count == patterns->regex_capacity) {
        size_t next = patterns->regex_capacity == 0 ? 4 : patterns->regex_capacity * 2;

        gre_regex* grown = realloc(patterns->regexes, next * sizeof(gre_regex));

        if (grown == NULL)
            return -1;

        patterns->regexes        = grown;
        patterns->regex_capacity = next;
    }

    if (gre_compile(&patterns->regexes[patterns->regex_count], text, insensitive) != 0)
        return -1;

    ++patterns->regex_count;

    return 0;
}

static int patterns_add_fixed(grep_patterns* patterns, const char* text) {
    if (patterns->fixed_count == patterns->fixed_capacity) {
        size_t next = patterns->fixed_capacity == 0 ? 4 : patterns->fixed_capacity * 2;

        char** grown = realloc(patterns->fixed, next * sizeof(char*));

        if (grown == NULL)
            return -1;

        patterns->fixed          = grown;
        patterns->fixed_capacity = next;
    }

    char* copy = strdup(text);
    if (copy == NULL)
        return -1;

    patterns->fixed[patterns->fixed_count++] = copy;

    return 0;
}

static void patterns_free(grep_patterns* patterns) {
    for (size_t index = 0; index < patterns->regex_count; ++index) {
        gre_free(&patterns->regexes[index]);
    }

    for (size_t index = 0; index < patterns->fixed_count; ++index) {
        free(patterns->fixed[index]);
    }

    free(patterns->regexes);
    free(patterns->fixed);
}

static int add_pattern(grep_patterns* patterns, const grep_options* options,
                       const char* text) {
    if (options->fixed_strings)
        return patterns_add_fixed(patterns, text);

    return patterns_add_regex(patterns, text, options->insensitive);
}

/* Add every newline-separated pattern in PATH. */
static int add_pattern_file(grep_patterns* patterns, const grep_options* options,
                            const char* path) {
    int input = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);
    if (input < 0)
        return cu_error("grep", path) ? -1 : -1;

    cu_line_reader reader;

    int result = 0;

    cu_line_reader_init(&reader, input);

    for (;;) {
        int status = cu_read_line(&reader);
        if (status == 0)
            break;

        if (status < 0) {
            result = -1;

            break;
        }

        size_t length = reader.line_length;

        if (length != 0 && reader.line[length - 1] == '\n')
            reader.line[--length] = '\0';

        if (add_pattern(patterns, options, reader.line) != 0) {
            result = -1;

            break;
        }
    }

    cu_line_reader_destroy(&reader);

    if (input != CU_STDIN)
        close(input);

    return result;
}

static int fixed_contains(const char* line, size_t length, const char* pattern,
                          int insensitive) {
    const size_t pattern_length = strlen(pattern);
    if (pattern_length == 0)
        return 1;

    if (pattern_length > length)
        return 0;

    for (size_t start = 0; start + pattern_length <= length; ++start) {
        size_t offset = 0;

        while (offset < pattern_length) {
            unsigned char left  = (unsigned char) line[start + offset];
            unsigned char right = (unsigned char) pattern[offset];

            if (insensitive) {
                left  = (unsigned char) toupper(left);
                right = (unsigned char) toupper(right);
            }

            if (left != right)
                break;

            ++offset;
        }

        if (offset == pattern_length)
            return 1;
    }

    return 0;
}

/* 1 when any pattern matches, 0 when none does, -1 on an engine error. */
static int line_matches(const grep_patterns* patterns, const grep_options* options,
                        const char* line, size_t length) {
    for (size_t index = 0; index < patterns->fixed_count; ++index) {
        if (fixed_contains(line, length, patterns->fixed[index], options->insensitive))
            return 1;
    }

    for (size_t index = 0; index < patterns->regex_count; ++index) {
        int found = gre_match(&patterns->regexes[index], line, length);
        if (found < 0)
            return -1;

        if (found != 0)
            return 1;
    }

    return 0;
}

static int write_prefix(const char* name, unsigned long number, int numbered) {
    if (name != 0 && (cu_puts_fd(CU_STDOUT, name) < 0 || cu_puts_fd(CU_STDOUT, ":") < 0))
        return -1;

    if (numbered) {
        char prefix[32];
        int  length = snprintf(prefix, sizeof prefix, "%lu:", number);

        if (length < 0 || cu_write_all(CU_STDOUT, prefix, (size_t) length) < 0)
            return -1;
    }

    return 0;
}

static int grep_fd(int fd, const char* name, const char* label,
                   const grep_patterns* patterns, const grep_options* options,
                   int* matched_out) {
    cu_line_reader reader;

    unsigned long number   = 0;
    unsigned long selected = 0;
    int           matched  = 0;

    cu_line_reader_init(&reader, fd);

    for (;;) {
        int status = cu_read_line(&reader);
        if (status == 0)
            break;

        if (status < 0) {
            cu_line_reader_destroy(&reader);

            return status == -2 ? cu_error("grep", "out of memory")
                                : cu_error("grep", name);
        }

        char* line = reader.line;

        size_t length = reader.line_length;

        ++number;

        int found = line_matches(patterns, options, line, length);
        if (found < 0) {
            cu_line_reader_destroy(&reader);

            cu_error("grep", "match limit exceeded");

            return 2;
        }

        if ((found != 0) == (options->invert == 0)) {
            matched = 1;

            ++selected;

            if (options->quiet) {
                cu_line_reader_destroy(&reader);

                *matched_out = 1;

                return 0;
            }

            if (!options->count_only && !options->list_match && !options->list_no_match) {
                if (write_prefix(name, number, options->numbered) < 0) {
                    cu_line_reader_destroy(&reader);

                    return 2;
                }

                if (cu_write_all(CU_STDOUT, line, length) < 0) {
                    cu_line_reader_destroy(&reader);

                    return 2;
                }

                if (line[length - 1] != '\n' && cu_puts_fd(CU_STDOUT, "\n") < 0) {
                    cu_line_reader_destroy(&reader);

                    return 2;
                }
            }

            if (options->list_match) {
                if (cu_puts(label) < 0 || cu_puts("\n") < 0) {
                    cu_line_reader_destroy(&reader);

                    return 2;
                }

                cu_line_reader_destroy(&reader);

                *matched_out = 1;

                return 0;
            }

            if (options->max_count != 0 && selected >= options->max_count)
                break;
        }
    }

    cu_line_reader_destroy(&reader);

    *matched_out = matched;

    if (options->list_no_match) {
        if (!matched && (cu_puts(label) < 0 || cu_puts("\n") < 0))
            return 2;

        return matched ? 0 : 1;
    }

    if (options->count_only && !options->list_match) {
        if (name != 0 && cu_puts(name) < 0)
            return 2;

        if (name != 0 && cu_puts_fd(CU_STDOUT, ":") < 0)
            return 2;

        char buffer[32];
        int  length = snprintf(buffer, sizeof buffer, "%lu\n", selected);

        if (length < 0 || cu_write_all(CU_STDOUT, buffer, (size_t) length) < 0)
            return 2;
    }

    return matched ? 0 : 1;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "count", NULL, "print only a count of selected lines per FILE"},
        {'e', "regexp", "PATTERNS", "use PATTERNS for matching"},
        {'f', "file", "FILE", "take PATTERNS from FILE"},
        {'F', "fixed-strings", NULL, "PATTERNS are strings"},
        {'h', "no-filename", NULL, "suppress the file name prefix on output"},
        {'H', "with-filename", NULL, "print the file name for each match"},
        {'i', "ignore-case", NULL, "ignore case distinctions"},
        {'l', "files-with-matches", NULL, "print only names of FILEs with matches"},
        {'L', "files-without-match", NULL, "print only names of FILEs with no match"},
        {'m', "max-count", "NUM", "stop after NUM selected lines"},
        {'n', "line-number", NULL, "print line number with output lines"},
        {'q', "quiet", NULL, "suppress all normal output"},
        {'s', "no-messages", NULL, "suppress error messages"},
        {'v', "invert-match", NULL, "select non-matching lines"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("grep", "[OPTION]... PATTERNS [FILE]...",
                           "Search for PATTERNS in each FILE; - means standard "
                           "input.\nPatterns are POSIX basic regular expressions "
                           "unless -F is given.",
                           options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("grep", "[OPTION]... PATTERNS [FILE]...");

    return 2;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"count", no_argument, NULL, 'c'},
        {"regexp", required_argument, NULL, 'e'},
        {"file", required_argument, NULL, 'f'},
        {"fixed-strings", no_argument, NULL, 'F'},
        {"no-filename", no_argument, NULL, 'h'},
        {"with-filename", no_argument, NULL, 'H'},
        {"ignore-case", no_argument, NULL, 'i'},
        {"files-with-matches", no_argument, NULL, 'l'},
        {"files-without-match", no_argument, NULL, 'L'},
        {"max-count", required_argument, NULL, 'm'},
        {"line-number", no_argument, NULL, 'n'},
        {"quiet", no_argument, NULL, 'q'},
        {"silent", no_argument, NULL, 'q'},
        {"no-messages", no_argument, NULL, 's'},
        {"invert-match", no_argument, NULL, 'v'},
        {"help", no_argument, NULL, 1000},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    grep_options  options  = {0};
    grep_patterns patterns = {0};

    int patterns_given = 0;

    options.names = -1;

    optind = 0;

    cu_permute_arguments(argc, argv, "ce:f:FhHilLm:nqsvh", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "ce:f:FhHilLm:nqsvh", long_options, NULL)) !=
           -1) {
        switch (option) {
        case 'c':
            options.count_only = 1;

            break;
        case 'e':
            patterns_given = 1;

            if (add_pattern(&patterns, &options, optarg) != 0)
                goto pattern_error;

            break;
        case 'f':
            patterns_given = 1;

            if (add_pattern_file(&patterns, &options, optarg) != 0)
                goto pattern_error;

            break;
        case 'F':
            options.fixed_strings = 1;

            break;
        case 'h':
            options.names = 0;

            break;
        case 'H':
            options.names = 1;

            break;
        case 'i':
            options.insensitive = 1;

            break;
        case 'l':
            options.list_match = 1;

            break;
        case 'L':
            options.list_no_match = 1;

            break;
        case 'm': {
            char* end = NULL;

            errno = 0;

            unsigned long value = strtoul(optarg, &end, 10);

            if (errno != 0 || end == optarg || *end != '\0')
                return usage();

            options.max_count = value;

            break;
        }
        case 'n':
            options.numbered = 1;

            break;
        case 'q':
            options.quiet = 1;

            break;
        case 's':
            options.suppress_errors = 1;

            break;
        case 'v':
            options.invert = 1;

            break;
        case 1000:
            return print_help();
        case 'V':
            patterns_free(&patterns);

            return cu_tool_version("grep");
        default:
            patterns_free(&patterns);

            return usage();
        }
    }

    if (!patterns_given) {
        if (optind == argc)
            return usage();

        if (add_pattern(&patterns, &options, argv[optind]) != 0)
            goto pattern_error;

        ++optind;
    }

    int match_found = 0;
    int error_seen  = 0;

    int files = optind < argc;

    if (options.names < 0)
        options.names = files && argc - optind > 1;

    if (!files) {
        int matched = 0;

        int status =
            grep_fd(CU_STDIN, 0,
                    options.list_match || options.list_no_match ? "(standard input)" : 0,
                    &patterns, &options, &matched);

        match_found = matched;

        if (status == 2)
            error_seen = 1;
    }
    else {
        for (int index = optind; index < argc; ++index) {
            int fd =
                strcmp(argv[index], "-") == 0 ? CU_STDIN : open(argv[index], O_RDONLY);
            if (fd < 0) {
                if (!options.suppress_errors)
                    cu_error("grep", argv[index]);

                error_seen = 1;

                continue;
            }

            int matched = 0;

            int result = grep_fd(fd, options.names ? argv[index] : 0, argv[index],
                                 &patterns, &options, &matched);

            if (matched)
                match_found = 1;
            else if (result == 2)
                error_seen = 1;

            if (result == 2 && !matched)
                error_seen = 1;

            if (fd != CU_STDIN && cu_close(fd, "grep", argv[index]) != 0)
                error_seen = 1;

            if (options.quiet && match_found)
                break;
        }
    }

    patterns_free(&patterns);

    if (options.quiet && match_found)
        return 0;

    if (error_seen)
        return 2;

    return match_found ? 0 : 1;

pattern_error:
    patterns_free(&patterns);

    cu_error("grep", "invalid regular expression");

    return 2;
}
