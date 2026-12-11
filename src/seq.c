#include "common.h"

#include <ctype.h>
#include <getopt.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int looks_integral(const char* text) {
    for (const char* cursor = text; *cursor != '\0'; ++cursor) {
        if (*cursor == '.' || *cursor == 'e' || *cursor == 'E')
            return 0;
    }

    return 1;
}

static int decimals_of(const char* text) {
    const char* point = strchr(text, '.');
    if (point == NULL)
        return 0;

    int digits = 0;

    for (const char* cursor = point + 1; *cursor >= '0' && *cursor <= '9'; ++cursor) {
        ++digits;
    }

    return digits;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'f', "format", "FORMAT", "use printf style floating-point FORMAT"},
        {'s', "separator", "STRING", "separate numbers with STRING (default: \\n)"},
        {'w', "equal-width", NULL, "equalize width by padding with leading zeroes"},
        {'h', "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("seq",
                           "[OPTION]... LAST\\n  or:  seq [OPTION]... "
                           "FIRST LAST\\n  or:  seq [OPTION]... FIRST "
                           "INCREMENT LAST",
                           "Print numbers from FIRST to LAST in INCREMENT steps.",
                           options, sizeof options / sizeof options[0]);
}

static int print_number(const char* format, int width, int precision, int integral,
                        double value) {
    char buffer[256];

    int length;

    if (format != NULL)
        length = snprintf(buffer, sizeof buffer, format, value);
    else if (integral)
        length = width > 0
                     ? snprintf(buffer, sizeof buffer, "%0*lld", width, (long long) value)
                     : snprintf(buffer, sizeof buffer, "%lld", (long long) value);
    else if (width > 0)
        length = snprintf(buffer, sizeof buffer, "%0*.*f", width, precision, value);
    else
        length = snprintf(buffer, sizeof buffer, "%.*f", precision, value);

    if (length < 0)
        return 1;

    return cu_write_all(CU_STDOUT, buffer,
                        (size_t) length < sizeof buffer ? (size_t) length
                                                        : sizeof buffer - 1);
}

static int valid_format(const char* format) {
    int conversions = 0;

    for (const char* cursor = format; *cursor != '\0'; ++cursor) {
        if (*cursor != '%')
            continue;

        ++cursor;

        if (*cursor == '%')
            continue;

        while (*cursor != '\0' && strchr("-+ #0'", *cursor) != NULL) {
            ++cursor;
        }

        while (*cursor >= '0' && *cursor <= '9') {
            ++cursor;
        }

        if (*cursor == '.') {
            ++cursor;

            while (*cursor >= '0' && *cursor <= '9') {
                ++cursor;
            }
        }

        while (*cursor == 'l' || *cursor == 'L') {
            ++cursor;
        }

        if (strchr("aAeEfgG", *cursor) == NULL)
            return 0;

        ++conversions;
    }

    return conversions == 1;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"format", required_argument, NULL, 'f'},
        {"separator", required_argument, NULL, 's'},
        {"equal-width", no_argument, NULL, 'w'},
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    const char* format    = NULL;
    const char* separator = "\n";

    int equal = 0;

    optind = 0;

    int option;

    while ((option = getopt_long(argc, argv, "+f:s:wh", long_options, NULL)) != -1) {
        switch (option) {
        case 'f':
            format = optarg;

            break;
        case 's':
            separator = optarg;

            break;
        case 'w':
            equal = 1;

            break;
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("seq");
        default:
            return cu_usage("seq", "[OPTION]... LAST");
        }
    }

    const int operands = argc - optind;

    if (operands < 1 || operands > 3)
        return cu_usage("seq", "[OPTION]... LAST");

    if (format != NULL && !valid_format(format))
        return cu_error("seq", "format string must contain exactly one %-directive");

    if (equal && format != NULL)
        return cu_error("seq", "format string may not be specified when printing "
                               "equal width strings");

    const char* first_text = operands == 1 ? "1" : argv[optind];
    const char* step_text  = operands == 3 ? argv[optind + 1] : "1";
    const char* last_text  = operands == 3   ? argv[optind + 2]
                             : operands == 2 ? argv[optind + 1]
                                             : argv[optind];

    char* end = NULL;

    const double first = strtod(first_text, &end);

    if (end == first_text || *end != '\0')
        return cu_error("seq", "invalid floating point argument");

    const double step = strtod(step_text, &end);

    if (end == step_text || *end != '\0')
        return cu_error("seq", "invalid floating point argument");

    const double last = strtod(last_text, &end);

    if (end == last_text || *end != '\0')
        return cu_error("seq", "invalid floating point argument");

    if (step == 0)
        return cu_error("seq", "invalid Zero increment value: '0'");

    const int integral = looks_integral(first_text) && looks_integral(step_text) &&
                         looks_integral(last_text);

    int precision = decimals_of(first_text);

    if (decimals_of(step_text) > precision)
        precision = decimals_of(step_text);

    if (decimals_of(last_text) > precision)
        precision = decimals_of(last_text);

    double span = (last - first) / step;
    if (span < 0)
        return 0;

    long long count = (long long) (span + 1e-9) + 1;

    int width = 0;

    if (equal) {
        char buffer[256];

        int first_length =
            integral ? snprintf(buffer, sizeof buffer, "%lld", (long long) first)
                     : snprintf(buffer, sizeof buffer, "%.*f", precision, first);

        width = first_length > 0 ? first_length : 0;

        int last_length = integral
                              ? snprintf(buffer, sizeof buffer, "%lld", (long long) last)
                              : snprintf(buffer, sizeof buffer, "%.*f", precision, last);

        if (last_length > width)
            width = last_length;
    }

    int status = 0;

    for (long long index = 0; index < count; ++index) {
        const double value = first + (double) index * step;

        if (index != 0 && cu_puts(separator) < 0) {
            status = 1;

            break;
        }

        if (print_number(format, width, precision, integral, value) != 0) {
            status = 1;

            break;
        }
    }

    if (cu_puts("\n") < 0)
        status = 1;

    return status;
}
