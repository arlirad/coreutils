#include "common.h"

#include <stdint.h>
#include <stdio.h>

typedef unsigned long long u64;
typedef unsigned __int128  u128;

enum { FACTOR_CAPACITY = 64 };

/* Modular arithmetic for 64-bit factors.  Montgomery multiplication keeps
 * the hot loops free of 128-bit division, which a freestanding link cannot
 * always provide. */
typedef struct {
    u64 modulus;
    u64 negative_inverse;
    u64 one;
} montgomery;

static u64 add_mod(u64 left, u64 right, u64 modulus) {
    if (left >= modulus - right)
        return left - (modulus - right);

    return left + right;
}

static u64 montgomery_multiply(const montgomery* context, u64 left, u64 right) {
    u128 product = (u128) left * right;

    u64 low    = (u64) product;
    u64 high   = (u64) (product >> 64);
    u64 factor = low * context->negative_inverse;

    u128 cross = (u128) factor * context->modulus;

    u64 cross_hi = (u64) (cross >> 64);

    u64 sum   = high + cross_hi;
    int carry = sum < high;

    /* low + (factor * modulus) mod 2^64 is either 0 or 2^64 exactly. */
    if (low != 0) {
        ++sum;

        if (sum == 0)
            carry = 1;
    }

    /* The true value is carry * 2^64 + sum and is below 2 * modulus. */
    if (carry)
        return sum - context->modulus;

    if (sum >= context->modulus)
        return sum - context->modulus;

    return sum;
}

static montgomery make_montgomery(u64 modulus) {
    montgomery context;

    context.modulus = modulus;

    u64 inverse = 1;

    for (int round = 0; round < 6; ++round) {
        inverse *= 2 - modulus * inverse;
    }

    context.negative_inverse = (u64) 0 - inverse;
    context.one              = 1 % modulus;

    for (int round = 0; round < 64; ++round) {
        context.one = add_mod(context.one, context.one, modulus);
    }

    return context;
}

static u64 to_montgomery(const montgomery* context, u64 value) {
    value %= context->modulus;

    for (int round = 0; round < 64; ++round) {
        value = add_mod(value, value, context->modulus);
    }

    return value;
}

static u64 from_montgomery(const montgomery* context, u64 value) {
    return montgomery_multiply(context, value, 1);
}

static u64 power_mod(u64 base, u64 exponent, u64 modulus) {
    if (modulus == 1)
        return 0;

    montgomery context = make_montgomery(modulus);

    u64 result = context.one;
    u64 value  = to_montgomery(&context, base);

    while (exponent != 0) {
        if ((exponent & 1) != 0)
            result = montgomery_multiply(&context, result, value);

        value = montgomery_multiply(&context, value, value);
        exponent >>= 1;
    }

    return from_montgomery(&context, result);
}

/* Deterministic Miller-Rabin: the seven bases below decide every 64-bit
 * input exactly. */
static int is_prime(u64 value) {
    static const u64 small_primes[] = {2, 3, 5, 7, 11, 13, 17, 19, 23, 29, 31, 37, 41};
    static const u64 bases[]        = {2, 325, 9375, 28178, 450775, 9780504, 1795265022};

    if (value < 2)
        return 0;

    for (size_t index = 0; index < sizeof small_primes / sizeof small_primes[0];
         ++index) {
        if (value % small_primes[index] == 0)
            return value == small_primes[index];
    }

    u64 odd_part = value - 1;
    int shifts   = 0;

    while ((odd_part & 1) == 0) {
        odd_part >>= 1;

        ++shifts;
    }

    for (size_t index = 0; index < sizeof bases / sizeof bases[0]; ++index) {
        u64 base = bases[index] % value;
        if (base == 0)
            continue;

        u64 witness = power_mod(base, odd_part, value);

        if (witness == 1 || witness == value - 1)
            continue;

        int composite = 1;

        for (int round = 1; round < shifts; ++round) {
            witness = power_mod(witness, 2, value);

            if (witness == value - 1) {
                composite = 0;

                break;
            }
        }

        if (composite)
            return 0;
    }

    return 1;
}

static u64 greatest_common_divisor(u64 left, u64 right) {
    while (right != 0) {
        u64 remainder = left % right;

        left  = right;
        right = remainder;
    }

    return left;
}

/* Pollard's rho finds a non-trivial divisor of a composite number.  The
 * sequence runs in Montgomery form; R is coprime to the odd modulus, so the
 * gcd of a Montgomery difference is still the gcd of the plain difference. */
static u64 pollard_rho(u64 value) {
    if ((value & 1) == 0)
        return 2;

    montgomery context = make_montgomery(value);

    for (u64 constant = 1;; ++constant) {
        u64 constant_montgomery = to_montgomery(&context, constant);
        u64 slow                = to_montgomery(&context, 2);
        u64 fast                = slow;
        u64 divisor             = 1;

        while (divisor == 1) {
            slow = add_mod(montgomery_multiply(&context, slow, slow), constant_montgomery,
                           value);
            fast = add_mod(montgomery_multiply(&context, fast, fast), constant_montgomery,
                           value);
            fast = add_mod(montgomery_multiply(&context, fast, fast), constant_montgomery,
                           value);

            u64 difference = slow > fast ? slow - fast : fast - slow;

            divisor = greatest_common_divisor(difference, value);
        }

        if (divisor != value)
            return divisor;
    }
}

static int factor_recursive(u64 value, u64* factors, int count) {
    if (value == 1)
        return count;

    if (is_prime(value)) {
        if (count < FACTOR_CAPACITY)
            factors[count++] = value;

        return count;
    }

    u64 divisor = pollard_rho(value);

    count = factor_recursive(divisor, factors, count);

    return factor_recursive(value / divisor, factors, count);
}

static int factor_number(const char* text) {
    errno = 0;

    char* end = NULL;

    u64 value = strtoull(text, &end, 10);

    if (text[0] == '\0' || text[0] == '-' || end == text || *end != '\0' ||
        errno == ERANGE) {
        char message[256];

        snprintf(message, sizeof message, "'%s' is not a valid positive integer", text);

        return cu_error("factor", message);
    }

    u64 factors[FACTOR_CAPACITY];

    int count = value < 2 ? 0 : factor_recursive(value, factors, 0);

    for (int index = 1; index < count; ++index) {
        u64 current  = factors[index];
        int position = index;

        while (position > 0 && factors[position - 1] > current) {
            factors[position] = factors[position - 1];

            --position;
        }

        factors[position] = current;
    }

    char line[1024];
    int  used = snprintf(line, sizeof line, "%llu:", value);

    char* after = line + (used > 0 ? used : 0);

    for (int index = 0; index < count; ++index) {
        int written = snprintf(after, (size_t) (line + sizeof line - after), " %llu",
                               factors[index]);

        if (written < 0 || after + written >= line + sizeof line)
            break;

        after += written;
    }

    if (after + 1 >= line + sizeof line)
        after = line + sizeof line - 2;

    *after++ = '\n';

    return cu_write_all(CU_STDOUT, line, (size_t) (after - line)) < 0;
}

static int factor_line(char* line) {
    int status = 0;

    for (char* cursor = line; *cursor != '\0';) {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n' ||
               *cursor == '\v' || *cursor == '\f') {
            ++cursor;
        }

        if (*cursor == '\0')
            break;

        char* token = cursor;

        while (*cursor != '\0' && *cursor != ' ' && *cursor != '\t' && *cursor != '\r' &&
               *cursor != '\n' && *cursor != '\v' && *cursor != '\f') {
            ++cursor;
        }

        char saved = *cursor;

        *cursor = '\0';
        status |= factor_number(token);
        *cursor = saved;

        if (saved == '\0')
            break;
    }

    return status;
}

static int print_help(void) {
    static const cu_option options[] = {
        {0, "help", NULL, "display this help and exit"},
        {0, "version", NULL, "output version information and exit"},
    };

    return cu_help_options("factor", "[NUMBER]...",
                           "Print the prime factors of each specified integer "
                           "NUMBER.  If none\nare specified on the command line, read "
                           "them from standard input.\nNumbers are limited to "
                           "unsigned 64-bit values.",
                           options, sizeof options / sizeof options[0]);
}

int main(int argc, char** argv) {
    static const struct option long_options[] = {
        {"help", no_argument, NULL, 'h'},
        {"version", no_argument, NULL, 'V'},
        {NULL, 0, NULL, 0},
    };

    optind = 0;

    int option;

    while ((option = getopt_long(argc, argv, "", long_options, NULL)) != -1) {
        switch (option) {
        case 'h':
            return print_help();
        case 'V':
            return cu_tool_version("factor");
        default:
            return cu_usage("factor", "[NUMBER]...");
        }
    }

    if (optind < argc) {
        int status = 0;

        for (int index = optind; index < argc; ++index) {
            status |= factor_number(argv[index]);
        }

        return status;
    }

    cu_line_reader reader;

    cu_line_reader_init(&reader, CU_STDIN);

    int status = 0;
    int result;

    while ((result = cu_read_line(&reader)) > 0) {
        status |= factor_line(reader.line);
    }

    if (result < 0) {
        (void) cu_error("factor", "read error");

        status = 1;
    }

    cu_line_reader_destroy(&reader);

    return status;
}
