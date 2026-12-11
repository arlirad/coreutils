#include "common.h"
#include "read_retry.h"
#include "sort_growth.h"

#include <ctype.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FLAG_BLANKS     = 1u << 0, /* -b ignore leading blanks */
    FLAG_DICTIONARY = 1u << 1, /* -d dictionary order */
    FLAG_FOLD       = 1u << 2, /* -f fold case */
    FLAG_GENERAL    = 1u << 3, /* -g general numeric */
    FLAG_HUMAN      = 1u << 4, /* -h human numeric */
    FLAG_NONPRINT   = 1u << 5, /* -i ignore nonprinting */
    FLAG_MONTH      = 1u << 6, /* -M month */
    FLAG_NUMERIC    = 1u << 7, /* -n numeric */
    FLAG_REVERSE    = 1u << 8, /* -r reverse */
    FLAG_VERSION    = 1u << 9, /* -V version */
};

#define ORDERING_FLAGS                                                       \
    (FLAG_BLANKS | FLAG_DICTIONARY | FLAG_FOLD | FLAG_GENERAL | FLAG_HUMAN | \
     FLAG_NONPRINT | FLAG_MONTH | FLAG_NUMERIC | FLAG_REVERSE | FLAG_VERSION)

typedef struct {
    size_t   start_field;
    size_t   start_char; /* 1-based within the field, 0 for the field start */
    size_t   end_field;  /* 0 for the end of the line */
    size_t   end_char;   /* 1-based within the field, 0 for the field end */
    unsigned flags;
} sort_key;

static sort_key* keys;
static size_t    key_count;
static size_t    key_capacity;
static unsigned  global_flags;

static char        separator = '\t';
static int         separator_given;
static int         stable;
static int         unique;
static int         check_order;
static int         check_quiet;
static int         zero_terminated;
static const char* output_path;

static char line_terminator(void) {
    return zero_terminated ? '\0' : '\n';
}

static void error_message(const char* format, ...) {
    char buffer[512];

    va_list arguments;

    va_start(arguments, format);
    vsnprintf(buffer, sizeof buffer, format, arguments);
    va_end(arguments);

    cu_puts_fd(CU_STDERR, "sort: ");
    cu_puts_fd(CU_STDERR, buffer);
    cu_puts_fd(CU_STDERR, "\n");
}

static void try_help(void) {
    cu_puts_fd(CU_STDERR, "Try 'sort --help' for more information.\n");
}

static int is_blank(unsigned char value) {
    return value == ' ' || value == '\t';
}

static int add_key(const sort_key* key) {
    if (key_count == key_capacity) {
        size_t next = key_capacity == 0 ? 4 : key_capacity * 2;

        sort_key* grown = realloc(keys, next * sizeof(sort_key));

        if (grown == NULL)
            return -1;

        keys         = grown;
        key_capacity = next;
    }

    keys[key_count++] = *key;

    return 0;
}

static unsigned key_modifiers(const char** cursor) {
    unsigned flags = 0;

    for (;;) {
        switch (**cursor) {
        case 'b':
            flags |= FLAG_BLANKS;

            break;
        case 'd':
            flags |= FLAG_DICTIONARY;

            break;
        case 'f':
            flags |= FLAG_FOLD;

            break;
        case 'g':
            flags |= FLAG_GENERAL;

            break;
        case 'h':
            flags |= FLAG_HUMAN;

            break;
        case 'i':
            flags |= FLAG_NONPRINT;

            break;
        case 'M':
            flags |= FLAG_MONTH;

            break;
        case 'n':
            flags |= FLAG_NUMERIC;

            break;
        case 'r':
            flags |= FLAG_REVERSE;

            break;
        case 'V':
            flags |= FLAG_VERSION;

            break;
        default:
            return flags;
        }

        ++*cursor;
    }
}

/* One position: FIELD[.CHAR][modifiers]. */
static int parse_position(const char** cursor, size_t* field, size_t* character,
                          unsigned* flags, const char* specification, int initial) {
    const char* text = *cursor;

    if (*text < '0' || *text > '9') {
        error_message("%s: invalid field specification '%s'",
                      initial ? "field number is zero" : "stray character in field spec",
                      specification);

        return -1;
    }

    char* end = NULL;

    unsigned long value = strtoul(text, &end, 10);

    if (value == 0) {
        error_message("field number is zero: invalid field specification '%s'",
                      specification);

        return -1;
    }

    *field     = (size_t) value;
    *character = 0;

    text = end;

    if (*text == '.') {
        ++text;

        if (*text < '0' || *text > '9') {
            error_message("character offset is zero: invalid field specification '%s'",
                          specification);

            return -1;
        }

        value = strtoul(text, &end, 10);
        if (value == 0) {
            error_message("character offset is zero: invalid field specification '%s'",
                          specification);

            return -1;
        }

        *character = (size_t) value;
        text       = end;
    }

    *flags |= key_modifiers(&text);

    *cursor = text;

    return 0;
}

static int parse_key(const char* specification) {
    sort_key    key    = {0};
    const char* cursor = specification;

    if (parse_position(&cursor, &key.start_field, &key.start_char, &key.flags,
                       specification, 1) != 0)
        return -1;

    if (*cursor == ',') {
        ++cursor;

        if (parse_position(&cursor, &key.end_field, &key.end_char, &key.flags,
                           specification, 0) != 0)
            return -1;
    }

    if (*cursor != '\0') {
        error_message("stray character in field spec: invalid field specification '%s'",
                      specification);

        return -1;
    }

    if (add_key(&key) != 0) {
        cu_error("sort", "out of memory");

        return -1;
    }

    return 0;
}

/* Walk to the first byte of field NUMBER (1-based).  With a separator every
 * byte after one belongs to the next field; otherwise fields are the runs of
 * non-blanks. */
static size_t field_start(const char* line, size_t length, size_t number) {
    size_t position = 0;

    if (number <= 1)
        return 0;

    for (size_t field = 1; field < number; ++field) {
        if (separator_given) {
            while (position < length && line[position] != separator) {
                ++position;
            }

            if (position < length)
                ++position;
        }
        else {
            while (position < length && !is_blank((unsigned char) line[position])) {
                ++position;
            }

            while (position < length && is_blank((unsigned char) line[position])) {
                ++position;
            }
        }
    }

    return position;
}

static size_t field_end(const char* line, size_t length, size_t number) {
    size_t position = field_start(line, length, number);

    if (separator_given) {
        while (position < length && line[position] != separator) {
            ++position;
        }

        return position;
    }

    while (position < length && is_blank((unsigned char) line[position])) {
        ++position;
    }

    while (position < length && !is_blank((unsigned char) line[position])) {
        ++position;
    }

    return position;
}

/* [begin, end) of KEY in LINE, newline excluded. */
static void key_bounds(const char* line, size_t length, const sort_key* key,
                       size_t* begin, size_t* end) {
    size_t start = field_start(line, length, key->start_field);

    if (key->flags & FLAG_BLANKS) {
        while (start < length && is_blank((unsigned char) line[start])) {
            ++start;
        }
    }

    if (key->start_char != 0)
        start += key->start_char - 1;

    if (start > length)
        start = length;

    size_t stop;

    if (key->end_field == 0) {
        stop = length;
    }
    else {
        stop = field_start(line, length, key->end_field);

        if (key->flags & FLAG_BLANKS) {
            while (stop < length && is_blank((unsigned char) line[stop])) {
                ++stop;
            }
        }

        if (key->end_char != 0) {
            stop += key->end_char;
            if (stop > length)
                stop = length;
        }
        else {
            stop = field_end(line, length, key->end_field);
        }
    }

    if (stop < start)
        stop = start;

    *begin = start;
    *end   = stop;
}

static unsigned effective_flags(const sort_key* key) {
    return (key->flags & ORDERING_FLAGS) != 0 ? key->flags : global_flags;
}

static int compare_text(const char* left, size_t left_length, const char* right,
                        size_t right_length, unsigned flags) {
    size_t left_index  = 0;
    size_t right_index = 0;

    if (flags & FLAG_BLANKS) {
        while (left_index < left_length && is_blank((unsigned char) left[left_index])) {
            ++left_index;
        }

        while (right_index < right_length &&
               is_blank((unsigned char) right[right_index])) {
            ++right_index;
        }
    }

    for (;;) {
        int left_value  = -1;
        int right_value = -1;

        while (left_index < left_length) {
            unsigned char value = (unsigned char) left[left_index++];

            if ((flags & FLAG_NONPRINT) && !isprint(value))
                continue;

            if ((flags & FLAG_DICTIONARY) && !(isalnum(value) || is_blank(value)))
                continue;

            left_value = (flags & FLAG_FOLD) ? toupper(value) : value;

            break;
        }

        while (right_index < right_length) {
            unsigned char value = (unsigned char) right[right_index++];

            if ((flags & FLAG_NONPRINT) && !isprint(value))
                continue;

            if ((flags & FLAG_DICTIONARY) && !(isalnum(value) || is_blank(value)))
                continue;

            right_value = (flags & FLAG_FOLD) ? toupper(value) : value;

            break;
        }

        if (left_value != right_value)
            return left_value < right_value ? -1 : 1;

        if (left_value == -1)
            return 0;
    }
}

typedef struct {
    int         negative;
    const char* whole;
    size_t      whole_length;
    const char* fraction;
    size_t      fraction_length;
} decimal_number;

static void parse_decimal(const char* text, size_t length, decimal_number* number) {
    size_t position = 0;

    while (position < length && is_blank((unsigned char) text[position])) {
        ++position;
    }

    number->negative = 0;

    if (position < length && (text[position] == '-' || text[position] == '+')) {
        number->negative = text[position] == '-';

        ++position;
    }

    size_t start = position;

    while (position < length && isdigit((unsigned char) text[position])) {
        ++position;
    }

    while (start < position && text[start] == '0') {
        ++start;
    }

    number->whole           = text + start;
    number->whole_length    = position - start;
    number->fraction        = text + position;
    number->fraction_length = 0;

    if (position < length && text[position] == '.') {
        size_t fraction_start = ++position;

        while (position < length && isdigit((unsigned char) text[position])) {
            ++position;
        }

        number->fraction        = text + fraction_start;
        number->fraction_length = position - fraction_start;
    }
}

static int fraction_zero(const decimal_number* number) {
    for (size_t index = 0; index < number->fraction_length; ++index) {
        if (number->fraction[index] != '0')
            return 0;
    }

    return 1;
}

static int compare_magnitude(const decimal_number* left, const decimal_number* right) {
    if (left->whole_length != right->whole_length)
        return left->whole_length < right->whole_length ? -1 : 1;

    int result = left->whole_length == 0
                     ? 0
                     : memcmp(left->whole, right->whole, left->whole_length);
    if (result != 0)
        return result < 0 ? -1 : 1;

    size_t common = left->fraction_length > right->fraction_length
                        ? left->fraction_length
                        : right->fraction_length;

    for (size_t index = 0; index < common; ++index) {
        char left_digit  = index < left->fraction_length ? left->fraction[index] : '0';
        char right_digit = index < right->fraction_length ? right->fraction[index] : '0';

        if (left_digit != right_digit)
            return left_digit < right_digit ? -1 : 1;
    }

    return 0;
}

static int compare_numeric(const char* left, size_t left_length, const char* right,
                           size_t right_length) {
    decimal_number left_number;
    decimal_number right_number;

    parse_decimal(left, left_length, &left_number);
    parse_decimal(right, right_length, &right_number);

    int magnitude = compare_magnitude(&left_number, &right_number);
    if (magnitude == 0)
        return 0;

    int left_zero  = left_number.whole_length == 0 && fraction_zero(&left_number);
    int right_zero = right_number.whole_length == 0 && fraction_zero(&right_number);

    if (left_zero && right_zero)
        return 0;

    if (left_number.negative != right_number.negative)
        return left_number.negative ? -1 : 1;

    return left_number.negative ? -magnitude : magnitude;
}

typedef struct {
    int         negative;
    const char* digits; /* significant digits, no leading zeros */
    size_t      digits_length;
    long        exponent; /* value = 0.DIGITS * 10^exponent */
    int         kind;     /* 0 finite, 1 NaN, 2 infinity */
} general_number;

static void parse_general(const char* text, size_t length, general_number* number) {
    size_t position = 0;

    number->kind = 0;

    while (position < length && is_blank((unsigned char) text[position])) {
        ++position;
    }

    number->negative = 0;

    if (position < length && (text[position] == '-' || text[position] == '+')) {
        number->negative = text[position] == '-';

        ++position;
    }

    if (position + 3 <= length && tolower((unsigned char) text[position]) == 'n' &&
        tolower((unsigned char) text[position + 1]) == 'a' &&
        tolower((unsigned char) text[position + 2]) == 'n') {
        number->kind          = 1;
        number->negative      = 0;
        number->digits        = "0";
        number->digits_length = 1;
        number->exponent      = 0;

        return;
    }

    if (position + 3 <= length && tolower((unsigned char) text[position]) == 'i' &&
        tolower((unsigned char) text[position + 1]) == 'n' &&
        tolower((unsigned char) text[position + 2]) == 'f') {
        number->kind          = 2;
        number->digits        = "0";
        number->digits_length = 1;
        number->exponent      = 0;

        return;
    }

    const char* digits = text + position;

    size_t collected      = 0;
    size_t digit_count    = 0;
    long   integer_digits = 0;
    int    seen_point     = 0;

    size_t first_significant = (size_t) -1;

    for (; position < length; ++position) {
        char value = text[position];

        if (value == '.' && !seen_point) {
            seen_point = 1;

            continue;
        }

        if (!isdigit((unsigned char) value))
            break;

        ++digit_count;

        if (first_significant == (size_t) -1 && value != '0')
            first_significant = collected;

        ++collected;

        if (!seen_point)
            ++integer_digits;
    }

    long explicit_exponent = 0;

    if (position < length && (text[position] == 'e' || text[position] == 'E')) {
        size_t after = position + 1;
        int    sign  = 1;

        if (after < length && (text[after] == '-' || text[after] == '+')) {
            sign = text[after] == '-' ? -1 : 1;

            ++after;
        }

        int  any   = 0;
        long value = 0;

        while (after < length && isdigit((unsigned char) text[after])) {
            value = value * 10 + (text[after] - '0');
            any   = 1;

            ++after;
        }

        if (any)
            explicit_exponent = sign * value;
    }

    (void) digits;

    if (first_significant == (size_t) -1) {
        number->digits        = "0";
        number->digits_length = 1;
        number->exponent      = 0;
        number->kind          = digit_count == 0 ? 1 : 0;
        number->negative      = number->kind == 1 ? 0 : number->negative;

        return;
    }

    number->digits        = text + (size_t) (digits - text) + first_significant;
    number->digits_length = collected - first_significant;
    number->exponent      = integer_digits - (long) first_significant + explicit_exponent;
}

static int general_magnitude(const general_number* left, const general_number* right) {
    if (left->exponent != right->exponent)
        return left->exponent < right->exponent ? -1 : 1;

    size_t common = left->digits_length > right->digits_length ? left->digits_length
                                                               : right->digits_length;

    for (size_t index = 0; index < common; ++index) {
        char left_digit  = index < left->digits_length ? left->digits[index] : '0';
        char right_digit = index < right->digits_length ? right->digits[index] : '0';

        if (left_digit != right_digit)
            return left_digit < right_digit ? -1 : 1;
    }

    return 0;
}

static int general_rank(const general_number* number) {
    if (number->kind == 1)
        return 0;

    if (number->kind == 2)
        return number->negative ? 1 : 3;

    return 2;
}

static int compare_general(const char* left, size_t left_length, const char* right,
                           size_t right_length) {
    general_number left_number;
    general_number right_number;

    parse_general(left, left_length, &left_number);
    parse_general(right, right_length, &right_number);

    int left_rank  = general_rank(&left_number);
    int right_rank = general_rank(&right_number);

    if (left_rank != right_rank)
        return left_rank < right_rank ? -1 : 1;

    if (left_rank != 2)
        return 0;

    int magnitude = general_magnitude(&left_number, &right_number);
    if (magnitude == 0)
        return 0;

    if (left_number.negative != right_number.negative)
        return left_number.negative ? -1 : 1;

    return left_number.negative ? -magnitude : magnitude;
}

static double decimal_value(const char* text, size_t length, size_t* consumed) {
    size_t position = 0;

    while (position < length && is_blank((unsigned char) text[position])) {
        ++position;
    }

    int negative = 0;

    if (position < length && (text[position] == '-' || text[position] == '+')) {
        negative = text[position] == '-';

        ++position;
    }

    double value = 0;

    while (position < length && isdigit((unsigned char) text[position])) {
        value = value * 10 + (text[position++] - '0');
    }

    if (position < length && text[position] == '.') {
        ++position;

        double scale = 0.1;

        while (position < length && isdigit((unsigned char) text[position])) {
            value += (text[position++] - '0') * scale;
            scale /= 10;
        }
    }

    *consumed = position;

    return negative ? -value : value;
}

static int human_rank(char suffix) {
    switch (suffix) {
    case 'k':
    case 'K':
        return 1;
    case 'M':
        return 2;
    case 'G':
        return 3;
    case 'T':
        return 4;
    case 'P':
        return 5;
    case 'E':
        return 6;
    case 'Z':
        return 7;
    case 'Y':
        return 8;
    }

    return 0;
}

static int compare_human(const char* left, size_t left_length, const char* right,
                         size_t right_length) {
    size_t left_used  = 0;
    size_t right_used = 0;

    double left_value  = decimal_value(left, left_length, &left_used);
    double right_value = decimal_value(right, right_length, &right_used);

    if (left_used < left_length) {
        for (int power = 0; power < human_rank(left[left_used]); ++power) {
            left_value *= 1024.0;
        }
    }

    if (right_used < right_length) {
        for (int power = 0; power < human_rank(right[right_used]); ++power) {
            right_value *= 1024.0;
        }
    }

    if (left_value < right_value)
        return -1;

    return left_value > right_value ? 1 : 0;
}

static int month_value(const char* text, size_t length) {
    static const char* const names[] = {"JAN", "FEB", "MAR", "APR", "MAY", "JUN",
                                        "JUL", "AUG", "SEP", "OCT", "NOV", "DEC"};

    size_t position = 0;

    while (position < length && is_blank((unsigned char) text[position])) {
        ++position;
    }

    if (position + 3 > length)
        return 0;

    for (int month = 0; month < 12; ++month) {
        int match = 1;

        for (int letter = 0; letter < 3; ++letter) {
            if (toupper((unsigned char) text[position + letter]) != names[month][letter])
                match = 0;
        }

        if (match)
            return month + 1;
    }

    return 0;
}

static size_t version_prefix_length(const char* text, size_t length) {
    size_t prefix = 0;

    for (size_t index = 0;;) {
        if (index == length)
            return prefix;

        ++index;

        prefix = index;

        while (index + 1 < length && text[index] == '.' &&
               (isalpha((unsigned char) text[index + 1]) || text[index + 1] == '~')) {
            for (index += 2; index < length &&
                             (isalnum((unsigned char) text[index]) || text[index] == '~');
                 ++index) {
                continue;
            }
        }
    }
}

static int version_order(const char* text, size_t position, size_t length) {
    if (position == length)
        return -1;

    unsigned char value = (unsigned char) text[position];

    if (isdigit(value))
        return 0;

    if (isalpha(value))
        return value;

    if (value == '~')
        return -2;

    return value + UCHAR_MAX + 1;
}

/* Debian's version comparison (dpkg verrevcmp): digit runs compare as
 * numbers, letters before other characters and "~" before everything. */
static int version_cmp(const char* first, size_t first_length, const char* second,
                       size_t second_length) {
    size_t first_position  = 0;
    size_t second_position = 0;

    while (first_position < first_length || second_position < second_length) {
        int difference = 0;

        while ((first_position < first_length &&
                !isdigit((unsigned char) first[first_position])) ||
               (second_position < second_length &&
                !isdigit((unsigned char) second[second_position]))) {
            int first_value  = version_order(first, first_position, first_length);
            int second_value = version_order(second, second_position, second_length);

            if (first_value != second_value)
                return first_value - second_value;

            ++first_position;
            ++second_position;
        }

        while (first_position < first_length && first[first_position] == '0') {
            ++first_position;
        }

        while (second_position < second_length && second[second_position] == '0') {
            ++second_position;
        }

        while (first_position < first_length && second_position < second_length &&
               isdigit((unsigned char) first[first_position]) &&
               isdigit((unsigned char) second[second_position])) {
            if (difference == 0)
                difference = first[first_position] - second[second_position];

            ++first_position;
            ++second_position;
        }

        if (first_position < first_length &&
            isdigit((unsigned char) first[first_position]))
            return 1;

        if (second_position < second_length &&
            isdigit((unsigned char) second[second_position]))
            return -1;

        if (difference != 0)
            return difference;
    }

    return 0;
}

static int compare_version(const char* first, size_t first_length, const char* second,
                           size_t second_length) {
    if (first_length == 0)
        return second_length == 0 ? 0 : -1;

    if (second_length == 0)
        return 1;

    if (first[0] == '.') {
        if (second[0] != '.')
            return -1;

        int first_dot  = first_length == 1;
        int second_dot = second_length == 1;

        if (first_dot)
            return second_dot ? 0 : -1;

        if (second_dot)
            return 1;

        int first_dotdot  = first[1] == '.' && first_length == 2;
        int second_dotdot = second[1] == '.' && second_length == 2;

        if (first_dotdot)
            return second_dotdot ? 0 : -1;

        if (second_dotdot)
            return 1;
    }
    else if (second[0] == '.') {
        return 1;
    }

    size_t first_prefix  = version_prefix_length(first, first_length);
    size_t second_prefix = version_prefix_length(second, second_length);

    int one_pass_only = first_prefix == first_length && second_prefix == second_length;
    int result        = version_cmp(first, first_prefix, second, second_prefix);

    return result != 0 || one_pass_only
               ? result
               : version_cmp(first, first_length, second, second_length);
}

static int compare_segment(const char* left, size_t left_length, const char* right,
                           size_t right_length, unsigned flags) {
    int result;

    if (flags & FLAG_MONTH)
        result = month_value(left, left_length) - month_value(right, right_length);
    else if (flags & FLAG_NUMERIC)
        result = compare_numeric(left, left_length, right, right_length);
    else if (flags & FLAG_GENERAL)
        result = compare_general(left, left_length, right, right_length);
    else if (flags & FLAG_HUMAN)
        result = compare_human(left, left_length, right, right_length);
    else if (flags & FLAG_VERSION)
        result = compare_version(left, left_length, right, right_length);
    else
        result = compare_text(left, left_length, right, right_length, flags);

    result = result < 0 ? -1 : result > 0 ? 1 : 0;

    if (flags & FLAG_REVERSE)
        result = -result;

    return result;
}

/* Every stored line includes its terminator; comparisons never see it. */
static size_t content_length(const cu_sort_line* line) {
    return line->length != 0 ? line->length - 1 : 0;
}

static int compare_keys(const cu_sort_line* left, const cu_sort_line* right) {
    if (key_count == 0)
        return compare_segment(left->data, content_length(left), right->data,
                               content_length(right), global_flags);

    for (size_t index = 0; index < key_count; ++index) {
        size_t left_begin;
        size_t left_end;
        size_t right_begin;
        size_t right_end;

        key_bounds(left->data, content_length(left), &keys[index], &left_begin,
                   &left_end);
        key_bounds(right->data, content_length(right), &keys[index], &right_begin,
                   &right_end);

        int result = compare_segment(left->data + left_begin, left_end - left_begin,
                                     right->data + right_begin, right_end - right_begin,
                                     effective_flags(&keys[index]));
        if (result != 0)
            return result;
    }

    return 0;
}

static int compare_lines(const cu_sort_line* left, const cu_sort_line* right) {
    int result = compare_keys(left, right);

    if (result != 0 || stable)
        return result;

    /* Last resort: the whole line, byte by byte, still honouring -r. */
    size_t left_length  = content_length(left);
    size_t right_length = content_length(right);
    size_t common       = left_length < right_length ? left_length : right_length;

    result = common == 0 ? 0 : memcmp(left->data, right->data, common);

    if (result == 0 && left_length != right_length)
        result = left_length < right_length ? -1 : 1;

    if ((global_flags & FLAG_REVERSE) != 0)
        result = -result;

    return result < 0 ? -1 : result > 0 ? 1 : 0;
}

static int store_line(const char* data, size_t length, cu_sort_line** lines,
                      size_t* count, size_t* capacity) {
    if (*count == *capacity) {
        if (cu_sort_grow_lines(lines, capacity, realloc) != 0)
            return -1;
    }

    char* copy = malloc(length);
    if (copy == NULL)
        return -1;

    memcpy(copy, data, length);

    (*lines)[*count].data   = copy;
    (*lines)[*count].length = length;

    ++*count;

    return 0;
}

static int read_fd(int fd, const char* name, cu_sort_line** lines, size_t* count,
                   size_t* capacity) {
    char buffer[4096];

    char* pending = NULL;

    size_t used             = 0;
    size_t pending_capacity = 0;

    const char terminator = line_terminator();

    int status = 0;

    for (;;) {
        long got = cu_read_retry(fd, buffer, sizeof buffer);
        if (got < 0) {
            error_message("cannot read: %s: %s", name, strerror(errno));

            status = -1;

            break;
        }

        if (got == 0)
            break;

        for (long index = 0; index < got; ++index) {
            if (used == pending_capacity) {
                size_t next = pending_capacity == 0 ? 4096 : pending_capacity * 2;

                char* grown = realloc(pending, next);

                if (grown == NULL) {
                    free(pending);

                    return -1;
                }

                pending          = grown;
                pending_capacity = next;
            }

            pending[used++] = buffer[index];

            if (buffer[index] != terminator)
                continue;

            if (store_line(pending, used, lines, count, capacity) != 0) {
                free(pending);

                return -1;
            }

            used = 0;
        }
    }

    if (used != 0) {
        if (used == pending_capacity) {
            char* grown = realloc(pending, pending_capacity + 1);
            if (grown == NULL) {
                free(pending);

                return -1;
            }

            pending = grown;
        }

        /* The standard tool terminates the last unterminated line. */
        pending[used++] = terminator;

        if (store_line(pending, used, lines, count, capacity) != 0) {
            free(pending);

            return -1;
        }
    }

    free(pending);

    return status;
}

static int merge_sort(cu_sort_line* lines, size_t count) {
    if (count < 2)
        return 0;

    cu_sort_line* buffer = malloc(count * sizeof(cu_sort_line));
    if (buffer == NULL)
        return -1;

    cu_sort_line* source = lines;
    cu_sort_line* target = buffer;

    for (size_t width = 1; width < count; width *= 2) {
        for (size_t start = 0; start < count; start += 2 * width) {
            size_t middle = start + width < count ? start + width : count;
            size_t end    = start + 2 * width < count ? start + 2 * width : count;

            size_t left  = start;
            size_t right = middle;
            size_t out   = start;

            while (left < middle && right < end) {
                if (compare_lines(&source[right], &source[left]) < 0)
                    target[out++] = source[right++];
                else
                    target[out++] = source[left++];
            }

            while (left < middle) {
                target[out++] = source[left++];
            }

            while (right < end) {
                target[out++] = source[right++];
            }
        }

        cu_sort_line* swap = source;

        source = target;
        target = swap;
    }

    if (source != lines)
        memcpy(lines, source, count * sizeof(cu_sort_line));

    free(buffer);

    return 0;
}

static void free_lines(cu_sort_line* lines, size_t count) {
    for (size_t index = 0; index < count; ++index) {
        free(lines[index].data);
    }

    free(lines);
}

static int check_input(const cu_sort_line* lines, size_t count, const char* name) {
    for (size_t index = 1; index < count; ++index) {
        int disorder = compare_lines(&lines[index - 1], &lines[index]) > 0;

        if (unique)
            disorder |= compare_keys(&lines[index - 1], &lines[index]) == 0;

        if (!disorder)
            continue;

        if (!check_quiet) {
            size_t length = content_length(&lines[index]);

            error_message("%s:%lu: disorder: %.*s", name, (unsigned long) (index + 1),
                          (int) length, lines[index].data);
        }

        return 1;
    }

    return 0;
}

static int print_help(void) {
    return cu_help(
        "sort", "[OPTION]... [FILE]...",
        "Write sorted concatenation of all FILE(s) to standard output.\n"
        "\n"
        "Ordering options:\n"
        "\n"
        "  -b, --ignore-leading-blanks  ignore leading blanks\n"
        "  -d, --dictionary-order      consider only blanks and alphanumeric "
        "characters\n"
        "  -f, --ignore-case           fold lower case to upper case characters\n"
        "  -g, --general-numeric-sort  compare according to general numerical value\n"
        "  -h, --human-numeric-sort    compare human readable numbers (e.g., 2K 1G)\n"
        "  -i, --ignore-nonprinting    consider only printable characters\n"
        "  -M, --month-sort            compare (unknown) < 'JAN' < ... < 'DEC'\n"
        "  -n, --numeric-sort          compare according to string numerical value\n"
        "  -r, --reverse               reverse the result of comparisons\n"
        "  -V, --version-sort          natural sort of (version) numbers within text\n"
        "\n"
        "Other options:\n"
        "\n"
        "  -c, --check               check for sorted input; do not sort\n"
        "  -C, --check-quiet         like -c, but do not report the first disorder\n"
        "  -k, --key=KEYDEF          sort via a key; KEYDEF gives location and type\n"
        "  -m, --merge               merge already sorted files; do not sort\n"
        "  -o, --output=FILE         write result to FILE instead of standard output\n"
        "  -s, --stable              stabilize sort by disabling last-resort comparison\n"
        "  -t, --field-separator=SEP use SEP instead of non-blank to blank transition\n"
        "  -u, --unique              output only the first of an equal run\n"
        "  -z, --zero-terminated     line delimiter is NUL, not newline\n"
        "      --help                display this help and exit\n"
        "      --version             output version information and exit");
}

static int usage(void) {
    cu_usage("sort", "[OPTION]... [FILE]...");

    /* The standard sort exits 2 for usage errors. */
    return 2;
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"ignore-leading-blanks", no_argument, NULL, 'b'},
        {"dictionary-order", no_argument, NULL, 'd'},
        {"ignore-case", no_argument, NULL, 'f'},
        {"general-numeric-sort", no_argument, NULL, 'g'},
        {"human-numeric-sort", no_argument, NULL, 'h'},
        {"ignore-nonprinting", no_argument, NULL, 'i'},
        {"month-sort", no_argument, NULL, 'M'},
        {"numeric-sort", no_argument, NULL, 'n'},
        {"reverse", no_argument, NULL, 'r'},
        {"version-sort", no_argument, NULL, 'V'},
        {"key", required_argument, NULL, 'k'},
        {"field-separator", required_argument, NULL, 't'},
        {"output", required_argument, NULL, 'o'},
        {"stable", no_argument, NULL, 's'},
        {"unique", no_argument, NULL, 'u'},
        {"merge", no_argument, NULL, 'm'},
        {"check", no_argument, NULL, 'c'},
        {"check-quiet", no_argument, NULL, 'C'},
        {"zero-terminated", no_argument, NULL, 'z'},
        {"sort", required_argument, NULL, 1000},
        {"help", no_argument, NULL, 1001},
        {"version", no_argument, NULL, 1002},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    cu_permute_arguments(argc, argv, "bdfgiMhnRrVt:k:o:sumcCz", long_options);

    int option;

    while ((option = getopt_long(argc, argv, "bdfgiMhnRrVt:k:o:sumcCz", long_options,
                                 NULL)) != -1) {
        switch (option) {
        case 'b':
            global_flags |= FLAG_BLANKS;

            break;
        case 'd':
            global_flags |= FLAG_DICTIONARY;

            break;
        case 'f':
            global_flags |= FLAG_FOLD;

            break;
        case 'g':
            global_flags |= FLAG_GENERAL;

            break;
        case 'h':
            global_flags |= FLAG_HUMAN;

            break;
        case 'i':
            global_flags |= FLAG_NONPRINT;

            break;
        case 'M':
            global_flags |= FLAG_MONTH;

            break;
        case 'n':
            global_flags |= FLAG_NUMERIC;

            break;
        case 'r':
            global_flags |= FLAG_REVERSE;

            break;
        case 'V':
            global_flags |= FLAG_VERSION;

            break;
        case 'k':
            if (parse_key(optarg) != 0)
                return 2;

            break;
        case 't':
            if (optarg[0] == '\0') {
                error_message("empty tab");

                return 2;
            }

            if (optarg[1] != '\0') {
                error_message("multi-character tab '%s'", optarg);

                return 2;
            }

            separator       = optarg[0];
            separator_given = 1;

            break;
        case 'o':
            output_path = optarg;

            break;
        case 's':
            stable = 1;

            break;
        case 'u':
            unique = 1;

            break;
        case 'm':
            break; /* every input is merged by the stable sort below */
        case 'c':
            check_order = 1;

            break;
        case 'C':
            check_order = 1;
            check_quiet = 1;

            break;
        case 'z':
            zero_terminated = 1;

            break;
        case 1000:
            if (strcmp(optarg, "general-numeric") == 0) {
                global_flags |= FLAG_GENERAL;
            }
            else if (strcmp(optarg, "human-numeric") == 0) {
                global_flags |= FLAG_HUMAN;
            }
            else if (strcmp(optarg, "month") == 0) {
                global_flags |= FLAG_MONTH;
            }
            else if (strcmp(optarg, "numeric") == 0) {
                global_flags |= FLAG_NUMERIC;
            }
            else if (strcmp(optarg, "version") == 0) {
                global_flags |= FLAG_VERSION;
            }
            else {
                error_message("random sort is not supported");

                return 2;
            }

            break;
        case 1001:
            return print_help();
        case 1002:
            return cu_tool_version("sort");
        default:
            return usage();
        }
    }

    cu_sort_line* lines = NULL;

    size_t count    = 0;
    size_t capacity = 0;

    int status = 0;

    if (optind == argc) {
        if (read_fd(CU_STDIN, "-", &lines, &count, &capacity) != 0)
            status = 2;
    }
    else {
        for (int index = optind; index < argc; ++index) {
            const char* path = argv[index];

            int fd = strcmp(path, "-") == 0 ? CU_STDIN : open(path, O_RDONLY);

            if (fd < 0) {
                error_message("cannot read: %s: %s", path, strerror(errno));

                status = 2;

                continue;
            }

            if (read_fd(fd, path, &lines, &count, &capacity) != 0)
                status = 2;

            if (fd != CU_STDIN)
                status |= cu_close(fd, "sort", path) != 0 ? 1 : 0;
        }
    }

    if (status != 0) {
        free_lines(lines, count);

        return 2;
    }

    if (check_order) {
        int disorder = check_input(lines, count, optind < argc ? argv[optind] : "-") != 0;

        free_lines(lines, count);

        return disorder ? 1 : 0;
    }

    if (merge_sort(lines, count) != 0) {
        free_lines(lines, count);

        return 2;
    }

    if (unique) {
        size_t kept = 0;

        for (size_t index = 0; index < count; ++index) {
            if (kept != 0 && compare_keys(&lines[index], &lines[kept - 1]) == 0) {
                free(lines[index].data);

                continue;
            }

            lines[kept++] = lines[index];
        }

        count = kept;
    }

    int output = CU_STDOUT;

    if (output_path != NULL) {
        output = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (output < 0) {
            error_message("open failed: %s: %s", output_path, strerror(errno));
            free_lines(lines, count);

            return 2;
        }
    }

    for (size_t index = 0; index < count; ++index) {
        if (cu_write_all(output, lines[index].data, lines[index].length) < 0) {
            status = 2;

            break;
        }
    }

    if (output != CU_STDOUT)
        status |= cu_close(output, "sort", output_path) != 0 ? 1 : 0;

    free_lines(lines, count);

    return status;
}
