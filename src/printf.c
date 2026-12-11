#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int status;

static int emit(const char* text, size_t length) {
    return cu_write_all(CU_STDOUT, text, length);
}

static int emit_char(char value) {
    return emit(&value, 1);
}

/* Expand echo-style escapes into OUT, returning the length or -1 when OUT is
 * too small.  STOPS the whole program on \c, like the standard tool. */
static long expand_escapes(const char* text, char* out, size_t capacity, int stop,
                           int* stopped) {
    size_t used = 0;

    while (*text != '\0') {
        char value = *text++;

        if (value != '\\' || *text == '\0') {
            if (used + 1 >= capacity)
                return -1;

            out[used++] = value;

            continue;
        }

        value = *text++;

        switch (value) {
        case 'a':
            value = '\a';

            break;
        case 'b':
            value = '\b';

            break;
        case 'c':
            if (stop) {
                if (stopped != 0)
                    *stopped = 1;

                return (long) used;
            }

            value = 'c';

            break;
        case 'e':
            value = 033;

            break;
        case 'f':
            value = '\f';

            break;
        case 'n':
            value = '\n';

            break;
        case 'r':
            value = '\r';

            break;
        case 't':
            value = '\t';

            break;
        case 'v':
            value = '\v';

            break;
        case '\\':
            value = '\\';

            break;
        case '0': {
            int number = 0;
            int digits = 0;

            while (digits < 3 && *text >= '0' && *text <= '7') {
                number = number * 8 + (*text++ - '0');

                ++digits;
            }

            value = (char) number;

            break;
        }
        case 'x': {
            int number = 0;
            int digits = 0;

            while (digits < 2 && isxdigit((unsigned char) *text)) {
                int digit = *text <= '9' ? *text - '0' : (*text | 32) - 'a' + 10;

                number = number * 16 + digit;

                ++text;
                ++digits;
            }

            if (digits == 0) {
                if (used + 2 >= capacity)
                    return -1;

                out[used++] = '\\';
                value       = 'x';
            }
            else {
                value = (char) number;
            }

            break;
        }
        default:
            if (used + 2 >= capacity)
                return -1;

            out[used++] = '\\';

            break;
        }

        if (used + 1 >= capacity)
            return -1;

        out[used++] = value;
    }

    return (long) used;
}

/* A numeric argument: an optional quoted character, then strtoimax base 0. */
static long long parse_integer(const char* text) {
    while (*text == ' ' || *text == '\t') {
        ++text;
    }

    if ((*text == '\'' || *text == '"') && text[1] != '\0') {
        char quote = *text++;
        if (quote == '\'')
            return (long long) (unsigned char) *text;

        if (text[0] != '\0' && text[1] == quote)
            return (long long) (unsigned char) *text;
    }

    char* end = NULL;

    errno = 0;

    long long value = strtoll(text, &end, 0);

    if (end == text) {
        cu_puts_fd(CU_STDERR, "printf: '");
        cu_puts_fd(CU_STDERR, text);
        cu_puts_fd(CU_STDERR, "': expected a numeric value\n");

        status = 1;
    }

    return value;
}

static double parse_double(const char* text) {
    char* end = NULL;

    errno = 0;

    double value = strtod(text, &end);

    if (end == text) {
        cu_puts_fd(CU_STDERR, "printf: '");
        cu_puts_fd(CU_STDERR, text);
        cu_puts_fd(CU_STDERR, "': expected a numeric value\n");

        status = 1;
    }

    return value;
}

static int quote_argument(const char* text) {
    int needs_quote = *text == 0;
    int has_single  = 0;
    int has_double  = 0;

    for (const char* cursor = text; *cursor != 0; ++cursor) {
        if (*cursor == 39)
            has_single = 1;

        if (*cursor == 34 || *cursor == 36 || *cursor == 96)
            has_double = 1;

        if (!isalnum((unsigned char) *cursor) && strchr("/._-+@%:,=", *cursor) == 0)
            needs_quote = 1;
    }

    if (!needs_quote)
        return cu_puts(text);

    const int  prefer_double = has_single && !has_double;
    const char quote         = prefer_double ? 34 : 39;

    if (emit_char(quote) < 0)
        return -1;

    for (const char* cursor = text; *cursor != 0; ++cursor) {
        if (prefer_double) {
            if (*cursor == 34 || *cursor == 36 || *cursor == 96 || *cursor == 92) {
                if (emit_char(92) < 0)
                    return -1;
            }
        }
        else if (*cursor == 39 || *cursor == 92) {
            if (emit_char(92) < 0)
                return -1;
        }

        if (emit_char(*cursor) < 0)
            return -1;
    }

    return emit_char(quote);
}

/* One conversion, already split into flags/width/precision. */
typedef struct {
    char        conversion;
    int         width;
    int         precision;
    int         left;
    int         plus;
    int         space;
    int         alternate;
    int         zero;
    const char* argument;
} conversion_spec;

static int format_conversion(const conversion_spec* spec, const char* argument) {
    char pattern[32];
    char buffer[512];

    size_t used = 0;

    pattern[used++] = '%';

    if (spec->left)
        pattern[used++] = '-';

    if (spec->plus)
        pattern[used++] = '+';

    if (spec->space)
        pattern[used++] = ' ';

    if (spec->alternate)
        pattern[used++] = '#';

    if (spec->zero)
        pattern[used++] = '0';

    if (spec->width > 0)
        used +=
            (size_t) snprintf(pattern + used, sizeof pattern - used, "%d", spec->width);

    if (spec->precision >= 0)
        used += (size_t) snprintf(pattern + used, sizeof pattern - used, ".%d",
                                  spec->precision);

    int length = 0;

    switch (spec->conversion) {
    case 'd':
    case 'i':
        pattern[used++] = 'l';
        pattern[used++] = 'l';
        pattern[used++] = 'd';
        pattern[used]   = '\0';
        length = snprintf(buffer, sizeof buffer, pattern, parse_integer(argument));

        break;
    case 'u':
    case 'o':
    case 'x':
    case 'X':
        pattern[used++] = 'l';
        pattern[used++] = 'l';
        pattern[used++] = spec->conversion;
        pattern[used]   = '\0';
        length          = snprintf(buffer, sizeof buffer, pattern,
                                   (unsigned long long) parse_integer(argument));

        break;
    case 'c':
        pattern[used++] = 'c';
        pattern[used]   = '\0';
        length          = snprintf(buffer, sizeof buffer, pattern,
                          argument[0] != '\0' ? argument[0] : 0);

        break;
    case 's':
        pattern[used++] = 's';
        pattern[used]   = '\0';
        length          = snprintf(buffer, sizeof buffer, pattern, argument);

        break;
    case 'e':
    case 'E':
    case 'f':
    case 'F':
    case 'g':
    case 'G':
    case 'a':
    case 'A':
        pattern[used++] = spec->conversion;
        pattern[used]   = '\0';
        length = snprintf(buffer, sizeof buffer, pattern, parse_double(argument));

        break;
    default:
        return 0;
    }

    if (length < 0)
        return -1;

    return emit(buffer,
                (size_t) length < sizeof buffer ? (size_t) length : sizeof buffer - 1);
}

static int format_text(const char* format, const char** arguments, int argument_count,
                       int* consumed) {
    const char* cursor = format;

    *consumed = 0;

    while (*cursor != '\0') {
        if (*cursor != '\\' && *cursor != '%') {
            const char* run = cursor;

            while (*cursor != '\0' && *cursor != '\\' && *cursor != '%') {
                ++cursor;
            }

            if (emit(run, (size_t) (cursor - run)) < 0)
                return -1;

            continue;
        }

        if (*cursor == 92) {
            size_t length = 2;

            if (cursor[1] == '0') {
                length = 2;

                while (length < 5 && cursor[length] >= '0' && cursor[length] <= '7') {
                    ++length;
                }
            }
            else if (cursor[1] == 'x') {
                length = 2;

                while (length < 4 && isxdigit((unsigned char) cursor[length])) {
                    ++length;
                }
            }

            char slice[8];
            char buffer[8];

            memcpy(slice, cursor, length);

            slice[length] = 0;

            long expanded = expand_escapes(slice, buffer, sizeof buffer, 0, 0);

            if (expanded < 0)
                return -1;

            if (expanded > 0 && emit(buffer, (size_t) expanded) < 0)
                return -1;

            cursor += length;

            continue;
        }

        ++cursor; /* the % */

        if (*cursor == '%') {
            if (emit_char('%') < 0)
                return -1;

            ++cursor;

            continue;
        }

        conversion_spec spec = {0, 0, -1, 0, 0, 0, 0, 0, 0};

        for (;;) {
            if (*cursor == '-')
                spec.left = 1;
            else if (*cursor == '+')
                spec.plus = 1;
            else if (*cursor == ' ')
                spec.space = 1;
            else if (*cursor == '#')
                spec.alternate = 1;
            else if (*cursor == '0')
                spec.zero = 1;
            else
                break;

            ++cursor;
        }

        if (*cursor == '*') {
            ++cursor;

            const char* value = *consumed < argument_count ? arguments[*consumed] : "0";

            ++*consumed;

            spec.width = (int) parse_integer(value);

            if (spec.width < 0) {
                spec.left  = 1;
                spec.width = -spec.width;
            }
        }
        else {
            while (*cursor >= '0' && *cursor <= '9') {
                spec.width = spec.width * 10 + (*cursor++ - '0');
            }
        }

        if (*cursor == '.') {
            ++cursor;

            spec.precision = 0;

            if (*cursor == '*') {
                ++cursor;

                const char* value =
                    *consumed < argument_count ? arguments[*consumed] : "0";

                ++*consumed;

                spec.precision = (int) parse_integer(value);

                if (spec.precision < 0)
                    spec.precision = -1;
            }
            else {
                while (*cursor >= '0' && *cursor <= '9') {
                    spec.precision = spec.precision * 10 + (*cursor++ - '0');
                }
            }
        }

        while (*cursor == 'l' || *cursor == 'h' || *cursor == 'j' || *cursor == 'z' ||
               *cursor == 't' || *cursor == 'L') {
            ++cursor;
        }

        spec.conversion = *cursor;

        if (*cursor != '\0')
            ++cursor;

        const int supplied = *consumed < argument_count;

        const char* argument = supplied ? arguments[*consumed] : "";

        ++*consumed;

        if (!supplied) {
            switch (spec.conversion) {
            case 'd':
            case 'i':
            case 'u':
            case 'o':
            case 'x':
            case 'X':
            case 'e':
            case 'E':
            case 'f':
            case 'F':
            case 'g':
            case 'G':
            case 'a':
            case 'A':
                argument = "0";

                break;
            default:
                break;
            }
        }

        if (spec.conversion == 'b') {
            size_t capacity = strlen(argument) + 1;

            char* expanded = malloc(capacity);

            if (expanded == 0)
                return -1;

            int  stopped = 0;
            long length  = expand_escapes(argument, expanded, capacity, 1, &stopped);

            if (length < 0) {
                free(expanded);

                return -1;
            }

            int written = emit(expanded, (size_t) length);

            free(expanded);

            if (written < 0)
                return -1;

            if (stopped) {
                *consumed = argument_count;

                return 0;
            }

            continue;
        }

        if (spec.conversion == 'q') {
            if (quote_argument(argument) < 0)
                return -1;

            continue;
        }

        if (format_conversion(&spec, argument) < 0)
            return -1;
    }

    return 0;
}

static int print_usage(void) {
    cu_usage("printf", "FORMAT [ARGUMENT]...");

    return 1;
}

int main(int argc, char** argv) {
    int first = 1;

    for (int index = 1; index < argc; ++index) {
        if (cu_arg_is(argv[index], 0, "--help"))
            return cu_help(
                "printf", "FORMAT [ARGUMENT]...",
                "Print ARGUMENT(s) according to FORMAT, reusing FORMAT as needed.");

        if (cu_arg_is(argv[index], 0, "--version"))
            return cu_tool_version("printf");

        if (strcmp(argv[index], "--") == 0) {
            first = index + 1;

            break;
        }

        break;
    }

    if (first >= argc)
        return print_usage();

    const char* format = argv[first];

    const char** arguments = (const char**) (argv + first + 1);

    int remaining = argc - first - 1;

    for (;;) {
        int consumed = 0;

        if (format_text(format, arguments, remaining, &consumed) < 0)
            return 1;

        if (consumed == 0 || remaining <= consumed)
            break;

        arguments += consumed;
        remaining -= consumed;
    }

    return status != 0 ? 1 : 0;
}
