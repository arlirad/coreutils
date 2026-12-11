#include "common.h"

#include <ctype.h>
#include <getopt.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned char values[512];
    size_t        length;
} tr_set;

static int append(tr_set* set, unsigned char value) {
    if (set->length >= sizeof set->values)
        return -1;

    set->values[set->length++] = value;

    return 0;
}

static int append_range(tr_set* set, unsigned char first, unsigned char last) {
    if (last < first)
        return -1;

    for (unsigned int value = first; value <= last; ++value) {
        if (append(set, (unsigned char) value) != 0)
            return -1;
    }

    return 0;
}

static const char* class_characters(const char* name) {
    static char buffer[256];

    int (*predicate)(int) = NULL;

    if (strcmp(name, "alpha") == 0)
        predicate = isalpha;
    else if (strcmp(name, "digit") == 0)
        predicate = isdigit;
    else if (strcmp(name, "alnum") == 0)
        predicate = isalnum;
    else if (strcmp(name, "upper") == 0)
        predicate = isupper;
    else if (strcmp(name, "lower") == 0)
        predicate = islower;
    else if (strcmp(name, "space") == 0)
        predicate = isspace;
    else if (strcmp(name, "blank") == 0)
        predicate = isblank;
    else if (strcmp(name, "punct") == 0)
        predicate = ispunct;
    else if (strcmp(name, "print") == 0)
        predicate = isprint;
    else if (strcmp(name, "graph") == 0)
        predicate = isgraph;
    else if (strcmp(name, "xdigit") == 0)
        predicate = isxdigit;
    else if (strcmp(name, "cntrl") == 0)
        predicate = iscntrl;

    if (predicate == NULL)
        return NULL;

    size_t used = 0;

    for (int value = 0; value < 256; ++value) {
        if (predicate(value))
            buffer[used++] = (char) value;
    }

    buffer[used] = '\0';

    return buffer;
}

/* Expand one SET with ranges, escapes, character classes, [=c=] and [c*n]. */
static int expand_set(const char* text, tr_set* set) {
    set->length = 0;

    while (*text != '\0') {
        unsigned char first;

        if (text[0] == '\\' && text[1] != '\0') {
            ++text;

            switch (*text) {
            case 'a':
                first = '\a';

                break;
            case 'b':
                first = '\b';

                break;
            case 'f':
                first = '\f';

                break;
            case 'n':
                first = '\n';

                break;
            case 'r':
                first = '\r';

                break;
            case 't':
                first = '\t';

                break;
            case 'v':
                first = '\v';

                break;
            case '\\':
                first = '\\';

                break;
            default:
                if (*text >= '0' && *text <= '7') {
                    int value  = 0;
                    int digits = 0;

                    while (digits < 3 && *text >= '0' && *text <= '7') {
                        value = value * 8 + (*text++ - '0');

                        ++digits;
                    }

                    --text;

                    first = (unsigned char) value;
                }
                else {
                    first = (unsigned char) *text;
                }

                break;
            }

            ++text;
        }
        else if (text[0] == '[' && text[1] == ':') {
            const char* close = strstr(text + 2, ":]");
            if (close == NULL)
                return -1;

            size_t length = (size_t) (close - text - 2);
            char   name[32];

            const char* characters;

            if (length + 1 > sizeof name)
                return -1;

            memcpy(name, text + 2, length);

            name[length] = '\0';

            characters = class_characters(name);

            if (characters == NULL)
                return -1;

            for (const char* cursor = characters; *cursor != '\0'; ++cursor) {
                if (append(set, (unsigned char) *cursor) != 0)
                    return -1;
            }

            text = close + 2;

            continue;
        }
        else if (text[0] == '[' && text[1] == '=' && text[3] == '=' && text[4] == ']') {
            first = (unsigned char) text[2];
            text += 5;

            if (append(set, first) != 0)
                return -1;

            continue;
        }
        else {
            first = (unsigned char) *text++;
        }

        /* A range, unless the dash is the last character. */
        if (text[0] == '-' && text[1] != '\0') {
            ++text;

            unsigned char last;

            if (text[0] == '\\' && text[1] != '\0') {
                ++text;

                switch (*text) {
                case 'n':
                    last = '\n';

                    break;
                case 't':
                    last = '\t';

                    break;
                case '\\':
                    last = '\\';

                    break;
                default:
                    last = (unsigned char) *text;

                    break;
                }

                ++text;
            }
            else {
                last = (unsigned char) *text++;
            }

            if (append_range(set, first, last) != 0)
                return -1;

            continue;
        }

        /* [c*n] repeats the previous character. */
        if (text[0] == '[' && set->length != 0) {
            const char* close = strchr(text, ']');

            if (close != NULL && close[1] != '\0') {
                char* end = NULL;

                long repeat = strtol(text + 2, &end, 10);

                if (end != NULL && *end == ']' && repeat > 0) {
                    unsigned char value = set->values[set->length - 1];

                    for (long index = 1; index < repeat; ++index) {
                        if (append(set, value) != 0)
                            return -1;
                    }

                    text = close + 1;

                    continue;
                }
            }
        }

        if (append(set, first) != 0)
            return -1;
    }

    return 0;
}

static int in_set(const tr_set* set, unsigned char value) {
    for (size_t index = 0; index < set->length; ++index) {
        if (set->values[index] == value)
            return 1;
    }

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'c', "complement", NULL, "use the complement of SET1"},
        {'d', "delete", NULL, "delete characters in SET1, do not translate"},
        {'s', "squeeze-repeats", NULL,
         "replace each run of a repeated character with one"},
        {'t', "truncate-set1", NULL, "first truncate SET1 to length of SET2"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("tr", "[OPTION]... SET1 [SET2]",
                           "Translate, squeeze, and/or delete characters from standard "
                           "input, writing to standard output.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"complement", no_argument, NULL, 'c'},
        {"delete", no_argument, NULL, 'd'},
        {"squeeze-repeats", no_argument, NULL, 's'},
        {"truncate-set1", no_argument, NULL, 't'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    int complement = 0;
    int delete     = 0;
    int squeeze    = 0;
    int truncate   = 0;

    optind = 0;

    cu_permute_arguments(argc, argv, "cdsth", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "cdsth", long_options, NULL)) != -1) {
        switch (option) {
        case 'c':
            complement = 1;

            break;
        case 'd':
            delete = 1;
            break;
        case 's':
            squeeze = 1;

            break;
        case 't':
            truncate = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("tr");
        default:
            return cu_usage("tr", "[OPTION]... SET1 [SET2]");
        }
    }

    const int operands = argc - optind;

    if (operands < 1 || operands > 2)
        return cu_usage("tr", "[OPTION]... SET1 [SET2]");

    if (delete &&!squeeze && operands == 2)
        return cu_error("tr", "extra operand");

    tr_set first;

    if (expand_set(argv[optind], &first) != 0)
        return cu_error("tr", "invalid character set");

    tr_set second = {{0}, 0};

    if (operands == 2 && expand_set(argv[optind + 1], &second) != 0)
        return cu_error("tr", "invalid character set");

    unsigned char translation[256];
    unsigned char deletion[256];
    unsigned char squeezing[256];

    for (int value = 0; value < 256; ++value) {
        const unsigned char byte = (unsigned char) value;

        int selected = in_set(&first, byte);

        if (complement)
            selected = !selected;

        translation[value] = byte;
        deletion[value]    = selected;
        squeezing[value]   = 0;
    }

    if (!delete &&operands == 2 && second.length != 0) {
        size_t mapped = first.length;

        if (truncate && second.length < mapped)
            mapped = second.length;

        for (size_t index = 0; index < mapped; ++index) {
            unsigned char from = first.values[index];
            unsigned char to   = index < second.length ? second.values[index]
                                                       : second.values[second.length - 1];

            if (complement) {
                for (int value = 0; value < 256; ++value) {
                    if (!in_set(&first, (unsigned char) value))
                        translation[value] = to;
                }
            }
            else {
                translation[from] = to;
            }
        }
    }

    if (squeeze) {
        const tr_set* source = operands == 2 && !delete ? &second : &first;

        for (int value = 0; value < 256; ++value) {
            int selected = in_set(source, (unsigned char) value);

            if (complement && operands != 2)
                selected = !selected;

            squeezing[value] = (unsigned char) selected;
        }
    }

    char chunk[4096];
    int  last      = -1;
    int  have_last = 0;

    for (;;) {
        long got = cu_read_some(CU_STDIN, chunk, sizeof chunk);
        if (got < 0)
            return cu_error("tr", "read failed");

        if (got == 0)
            return 0;

        char output[4096];
        long used = 0;

        for (long index = 0; index < got; ++index) {
            unsigned char value = (unsigned char) chunk[index];

            if (delete &&deletion[value])
                continue;

            unsigned char mapped = translation[value];

            if (squeeze && squeezing[mapped] && have_last && last == mapped)
                continue;

            last      = mapped;
            have_last = 1;

            output[used++] = (char) mapped;
        }

        if (cu_write_all(CU_STDOUT, output, (size_t) used) < 0)
            return 1;
    }
}
