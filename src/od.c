#include "common.h"
#include "records.h"

#include <ctype.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    OD_NAMED,
    OD_CHAR,
    OD_SIGNED,
    OD_UNSIGNED,
    OD_OCTAL,
    OD_HEX,
};

typedef struct {
    int    kind;
    size_t size;
} od_format;

static char      address_radix = 'o';
static size_t    skip_bytes;
static int       limit_given;
static size_t    limit_bytes;
static int       show_duplicates;
static int       address_given;
static size_t    bytes_per_line = 16;
static od_format formats[32];
static size_t    format_count;

static void add_format(int kind, size_t size) {
    if (format_count == sizeof formats / sizeof formats[0])
        return;

    formats[format_count].kind = kind;
    formats[format_count].size = size;

    ++format_count;
}

static int size_for_suffix(const char* cursor, size_t* size) {
    switch (*cursor) {
    case 'C':
        *size = 1;

        return 1;
    case 'S':
        *size = 2;

        return 1;
    case 'I':
        *size = 4;

        return 1;
    case 'L':
        *size = 8;

        return 1;
    case '1':
        *size = 1;

        return 1;
    case '2':
        *size = 2;

        return 1;
    case '4':
        *size = 4;

        return 1;
    case '8':
        *size = 8;

        return 1;
    }

    return 0;
}

static int parse_type(const char* text) {
    const char* cursor = text;

    while (*cursor != '\0') {
        int    kind;
        size_t size = 4;

        switch (*cursor) {
        case 'a':
            kind = OD_NAMED;
            size = 1;

            break;
        case 'c':
            kind = OD_CHAR;
            size = 1;

            break;
        case 'd':
            kind = OD_SIGNED;

            break;
        case 'o':
            kind = OD_OCTAL;

            break;
        case 'u':
            kind = OD_UNSIGNED;

            break;
        case 'x':
            kind = OD_HEX;

            break;
        default:
            return -1;
        }

        ++cursor;

        if (kind == OD_NAMED || kind == OD_CHAR) {
            size_t suffix;

            if (*cursor != '\0' && size_for_suffix(cursor, &suffix)) {
                if (suffix != 1)
                    return -1;

                ++cursor;
            }
        }
        else if (size_for_suffix(cursor, &size)) {
            ++cursor;
        }

        add_format(kind, size);
    }

    return 0;
}

static int parse_number(const char* text, size_t* value) {
    char* end = NULL;

    errno = 0;

    unsigned long long number = strtoull(text, &end, 0);

    if (end == text || errno == ERANGE)
        return -1;

    unsigned long long multiplier = 1;

    switch (*end) {
    case 'b':
        multiplier = 512;

        ++end;

        break;
    case 'k':
    case 'K':
        multiplier = 1024;

        ++end;

        break;
    case 'm':
    case 'M':
        multiplier = 1024 * 1024;

        ++end;

        break;
    case 'g':
    case 'G':
        multiplier = 1024 * 1024 * 1024;

        ++end;

        break;
    }

    if (*end != '\0')
        return -1;

    *value = (size_t) (number * multiplier);

    return 0;
}

static int address_digits(size_t address) {
    int digits = 1;

    size_t value = address;

    while (value >= (address_radix == 'x' ? 16u : address_radix == 'd' ? 10u : 8u)) {
        value /= address_radix == 'x' ? 16u : address_radix == 'd' ? 10u : 8u;

        ++digits;
    }

    int minimum = address_radix == 'x' ? 6 : 7;

    return digits < minimum ? minimum : digits;
}

static int write_address(cu_buffer* output, size_t address, int width) {
    char buffer[32];
    int  length;

    if (address_radix == 'x')
        length = snprintf(buffer, sizeof buffer, "%0*lx", width, (unsigned long) address);
    else if (address_radix == 'd')
        length = snprintf(buffer, sizeof buffer, "%0*lu", width, (unsigned long) address);
    else
        length = snprintf(buffer, sizeof buffer, "%0*lo", width, (unsigned long) address);

    if (length < 0 || (size_t) length >= sizeof buffer)
        return -1;

    return cu_buffer_append(output, buffer, (size_t) length);
}

static long long signed_value(unsigned long long value, size_t size) {
    if (size >= sizeof(long long))
        return (long long) value;

    unsigned shift = (unsigned) (64 - size * 8);

    return (long long) (value << shift) >> shift;
}

static int decimal_digits(size_t size) {
    switch (size) {
    case 1:
        return 3;
    case 2:
        return 5;
    case 4:
        return 10;
    }

    return 20;
}

static int signed_digits(size_t size) {
    switch (size) {
    case 1:
        return 4;
    case 2:
        return 6;
    case 4:
        return 11;
    }

    return 20;
}

static int octal_digits(size_t size) {
    return (int) ((size * 8 + 2) / 3);
}

static const char* const named_characters[] = {
    "nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel", "bs",  "ht",  "nl",
    "vt",  "ff",  "cr",  "so",  "si",  "dle", "dc1", "dc2", "dc3", "dc4", "nak",
    "syn", "etb", "can", "em",  "sub", "esc", "fs",  "gs",  "rs",  "us",  "sp",
};

static int write_named(cu_buffer* output, unsigned char value) {
    char field[16];
    int  length;

    if (value < 33)
        length = snprintf(field, sizeof field, " %3s", named_characters[value]);
    else if (value == 127)
        length = snprintf(field, sizeof field, " %3s", "del");
    else
        length = snprintf(field, sizeof field, " %3c", (char) value);

    if (length < 0)
        return -1;

    return cu_buffer_append(output, field, (size_t) length);
}

static int write_character(cu_buffer* output, unsigned char value) {
    char field[16];
    int  length;

    switch (value) {
    case '\0':
        length = snprintf(field, sizeof field, " %3s", "\\0");

        break;
    case '\a':
        length = snprintf(field, sizeof field, " %3s", "\\a");

        break;
    case '\b':
        length = snprintf(field, sizeof field, " %3s", "\\b");

        break;
    case '\f':
        length = snprintf(field, sizeof field, " %3s", "\\f");

        break;
    case '\n':
        length = snprintf(field, sizeof field, " %3s", "\\n");

        break;
    case '\r':
        length = snprintf(field, sizeof field, " %3s", "\\r");

        break;
    case '\t':
        length = snprintf(field, sizeof field, " %3s", "\\t");

        break;
    case '\v':
        length = snprintf(field, sizeof field, " %3s", "\\v");

        break;
    default:
        if (isprint(value))
            length = snprintf(field, sizeof field, " %3c", (char) value);
        else
            length = snprintf(field, sizeof field, " %03o", value);

        break;
    }

    if (length < 0)
        return -1;

    return cu_buffer_append(output, field, (size_t) length);
}

static int write_fields(cu_buffer* output, const od_format* format, const char* bytes,
                        size_t count, size_t offset) {
    size_t units = format->size == 0 ? count : (count + format->size - 1) / format->size;

    for (size_t unit = 0; unit < units; ++unit) {
        size_t start     = unit * format->size;
        size_t available = count - start < format->size ? count - start : format->size;
        size_t size      = format->size == 0 ? 1 : format->size;

        unsigned long long value = 0;

        for (size_t byte = 0; byte < available; ++byte) {
            value |= (unsigned long long) (unsigned char) bytes[offset + start + byte]
                     << (8 * byte);
        }

        if (format->kind == OD_NAMED) {
            if (write_named(output, (unsigned char) value) != 0)
                return -1;

            continue;
        }

        if (format->kind == OD_CHAR) {
            if (write_character(output, (unsigned char) value) != 0)
                return -1;

            continue;
        }

        char field[64];
        int  length;

        switch (format->kind) {
        case OD_SIGNED:
            length = snprintf(field, sizeof field, " %*lld", signed_digits(size),
                              signed_value(value, size));

            break;
        case OD_UNSIGNED:
            length = snprintf(field, sizeof field, " %*llu", decimal_digits(size), value);

            break;
        case OD_HEX:
            length = snprintf(field, sizeof field, " %0*llx", (int) (size * 2), value);

            break;
        default:
            length = snprintf(field, sizeof field, " %0*llo", octal_digits(size), value);

            break;
        }

        if (length < 0 || cu_buffer_append(output, field, (size_t) length) != 0)
            return -1;
    }

    return 0;
}

static int dump(const char* data, size_t length) {
    if (skip_bytes > length)
        return cu_error("od", "cannot skip past end of combined input");

    size_t available = length - skip_bytes;
    size_t shown     = available;

    if (limit_given && limit_bytes < shown)
        shown = limit_bytes;

    const char* bytes = data + skip_bytes;

    int width = address_radix == 'n' ? 0 : address_digits(skip_bytes + shown);

    cu_buffer output;

    cu_buffer_init(&output);

    size_t offset    = 0;
    int    duplicate = 0;

    const char* previous = NULL;

    int status = 0;

    while (offset < shown) {
        size_t count = shown - offset < bytes_per_line ? shown - offset : bytes_per_line;

        if (count == bytes_per_line && !show_duplicates && previous != NULL &&
            memcmp(previous, bytes + offset, bytes_per_line) == 0) {
            if (!duplicate && cu_buffer_append(&output, "*\n", 2) != 0) {
                status = -1;

                break;
            }

            duplicate = 1;
        }
        else {
            duplicate = 0;

            if (address_radix != 'n' &&
                write_address(&output, skip_bytes + offset, width) != 0) {
                status = -1;

                break;
            }

            for (size_t format = 0; format < format_count; ++format) {
                if (write_fields(&output, &formats[format], bytes, count, offset) != 0) {
                    status = -1;

                    break;
                }
            }

            if (status != 0 || cu_buffer_push(&output, '\n') != 0) {
                status = -1;

                break;
            }

            previous = bytes + offset;
        }

        offset += count;
    }

    if (status == 0 && address_radix != 'n') {
        if (write_address(&output, skip_bytes + shown, width) != 0 ||
            cu_buffer_push(&output, '\n') != 0)
            status = -1;
    }

    if (status == 0 && cu_buffer_flush(&output, CU_STDOUT) != 0)
        status = -1;

    cu_buffer_free(&output);

    if (status != 0)
        return cu_error("od", "write error");

    return 0;
}

static int print_help(void) {
    static const cu_option options[] = {
        {'A', "address-radix", "RADIX",
         "output address format: d (decimal), o (octal), x (hex),\n"
         "                          or n (none)"},
        {'j', "skip-bytes", "BYTES", "skip BYTES input bytes first"},
        {'N', "read-bytes", "BYTES", "limit dump to BYTES input bytes"},
        {'t', "format", "TYPE", "select output format or formats"},
        {'v', "output-duplicates", NULL, "do not use * to mark line suppression"},
        {'w', "width", "BYTES", "output BYTES bytes per output line"},
        {'a', NULL, NULL, "named characters, ignoring high-order bit"},
        {'b', NULL, NULL, "octal bytes"},
        {'c', NULL, NULL, "print characters, C escapes"},
        {'d', NULL, NULL, "unsigned decimal 2-byte units"},
        {'h', NULL, NULL, "hexadecimal 2-byte units"},
        {'i', NULL, NULL, "decimal 4-byte units"},
        {'l', NULL, NULL, "decimal 8-byte units"},
        {'o', NULL, NULL, "octal 2-byte units"},
        {'s', NULL, NULL, "decimal 2-byte units"},
        {'x', NULL, NULL, "hexadecimal 2-byte units"},
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options(
        "od", "[OPTION]... [FILE]...",
        "Write an unambiguous representation, octal bytes by default, of FILE to\n"
        "standard output.  With more than one FILE argument, concatenate them in\n"
        "the listed order to form the input.  With no FILE, or when FILE is -,\n"
        "read standard input.\n"
        "\n"
        "TYPE is one or more of: a, c, d[SIZE], o[SIZE], u[SIZE], x[SIZE], where\n"
        "SIZE is a number or one of C, S, I, L for 1, 2, 4 or 8 bytes.",
        options, sizeof options / sizeof options[0]);
}

static int usage(void) {
    cu_usage("od", "[OPTION]... [FILE]...");

    return 1;
}

int main(int argc, char** argv) {
    address_radix   = 'o';
    skip_bytes      = 0;
    limit_given     = 0;
    limit_bytes     = 0;
    show_duplicates = 0;
    address_given   = 0;
    bytes_per_line  = 16;
    format_count    = 0;

    static const struct option long_options[] = {
        {"address-radix", required_argument, NULL, 'A'},
        {"skip-bytes", required_argument, NULL, 'j'},
        {"read-bytes", required_argument, NULL, 'N'},
        {"format", required_argument, NULL, 't'},
        {"output-duplicates", no_argument, NULL, 'v'},
        {"width", required_argument, NULL, 'w'},
        {"help", no_argument, NULL, 'H'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "A:j:N:t:vw:abcdhiloxsHV", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "A:j:N:t:vw:abcdhiloxsHV", long_options,
                                 NULL)) != -1) {
        switch (option) {
        case 'A':
            if (optarg[0] == '\0' || optarg[1] != '\0' ||
                strchr("doxn", optarg[0]) == NULL)
                return cu_error("od", "invalid address radix");

            address_radix = optarg[0];
            address_given = 1;

            break;
        case 'j':
            if (parse_number(optarg, &skip_bytes) != 0)
                return cu_error("od", "invalid skip");

            break;
        case 'N':
            if (parse_number(optarg, &limit_bytes) != 0)
                return cu_error("od", "invalid read limit");

            limit_given = 1;

            break;
        case 't':
            if (parse_type(optarg) != 0)
                return cu_error("od", "invalid type string");

            break;
        case 'v':
            show_duplicates = 1;

            break;
        case 'w': {
            size_t value;

            if (parse_number(optarg, &value) != 0 || value == 0)
                return cu_error("od", "invalid width");

            bytes_per_line = value;

            break;
        }
        case 'a':
            add_format(OD_NAMED, 1);

            break;
        case 'b':
            add_format(OD_OCTAL, 1);

            break;
        case 'c':
            add_format(OD_CHAR, 1);

            break;
        case 'd':
            add_format(OD_UNSIGNED, 2);

            break;
        case 'h':
            add_format(OD_HEX, 2);

            break;
        case 'i':
            add_format(OD_SIGNED, 4);

            break;
        case 'l':
            add_format(OD_SIGNED, 8);

            break;
        case 'o':
            add_format(OD_OCTAL, 2);

            break;
        case 's':
            add_format(OD_SIGNED, 2);

            break;
        case 'x':
            add_format(OD_HEX, 2);

            break;
        case 'H':
            return print_help();
        case 'V':
            return cu_tool_version("od");
        default:
            return usage();
        }
    }

    if (format_count == 0)
        add_format(OD_OCTAL, 2);

    cu_buffer input;

    cu_buffer_init(&input);

    int status = 0;

    int inputs = optind == argc ? 1 : argc - optind;

    for (int index = 0; index < inputs; ++index) {
        const char* path = optind == argc ? "-" : argv[optind + index];

        int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

        if (fd < 0) {
            char message[256];

            snprintf(message, sizeof message, "%s: %s", path, strerror(errno));

            status = cu_error("od", message);

            continue;
        }

        char* data = NULL;

        size_t length = 0;

        if (cu_read_all(fd, &data, &length) != 0 ||
            (length != 0 && cu_buffer_append(&input, data, length) != 0)) {
            free(data);

            status = cu_error("od", "out of memory or read error");
        }

        free(data);

        if (fd != CU_STDIN)
            status |= cu_close(fd, "od", path) != 0 ? 1 : 0;
    }

    if (status == 0)
        status = dump(input.data == NULL ? "" : input.data, input.length);

    cu_buffer_free(&input);

    (void) address_given;

    return status;
}
