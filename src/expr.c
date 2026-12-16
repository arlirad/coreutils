#include "common.h"

#include <ctype.h>
#include <limits.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char* text;
    long long   number;
    int         is_number;
} expr_value;

static char** tokens;
static int    token_count;
static int    token_index;
static int    failed;

static expr_value empty_value(void) {
    expr_value value = {"", 0, 0};

    return value;
}

static const char* peek(void) {
    return token_index < token_count ? tokens[token_index] : NULL;
}

static const char* take(void) {
    return token_index < token_count ? tokens[token_index++] : NULL;
}

static void syntax_error(const char* message) {
    if (!failed) {
        cu_error("expr", message);

        failed = 1;
    }
}

static void missing_argument(const char* after) {
    char message[128];

    if (after == NULL)
        snprintf(message, sizeof message, "missing operand");
    else
        snprintf(message, sizeof message, "missing argument after '%s'", after);

    syntax_error(message);
}

/* A whole token that reads as one decimal integer; overflowed text stays a
 * string, which is a documented small-integer limitation. */
static int integer_text(const char* text, long long* number) {
    if (text == NULL || *text == '\0')
        return 0;

    const char* cursor = text;

    if (*cursor == '+' || *cursor == '-')
        ++cursor;

    if (*cursor == '\0')
        return 0;

    for (; *cursor != '\0'; ++cursor) {
        if (!isdigit((unsigned char) *cursor))
            return 0;
    }

    errno = 0;

    char* end = NULL;

    long long value = strtoll(text, &end, 10);

    if (errno == ERANGE || end == text || *end != '\0')
        return 0;

    *number = value;

    return 1;
}

static expr_value make_operand(const char* text) {
    expr_value value;

    value.text      = text;
    value.is_number = integer_text(text, &value.number);

    return value;
}

static expr_value make_number(long long number) {
    char buffer[32];

    snprintf(buffer, sizeof buffer, "%lld", number);

    char* text = malloc(strlen(buffer) + 1);
    if (text == NULL) {
        syntax_error("out of memory");

        return empty_value();
    }

    strcpy(text, buffer);

    expr_value value = {text, number, 1};

    return value;
}

static expr_value make_text(const char* data, size_t length) {
    char* text = malloc(length + 1);
    if (text == NULL) {
        syntax_error("out of memory");

        return empty_value();
    }

    memcpy(text, data, length);

    text[length] = '\0';

    return make_operand(text);
}

static int true_value(const expr_value* value) {
    if (value->text[0] == '\0')
        return 0;

    if (value->is_number && value->number == 0)
        return 0;

    return 1;
}

static long long integer_of(const expr_value* value, long long fallback) {
    if (!value->is_number) {
        syntax_error("non-integer argument");

        return fallback;
    }

    return value->number;
}

static expr_value eval1(void);
static expr_value eval2(void);
static expr_value eval3(void);
static expr_value eval4(void);
static expr_value eval5(void);
static expr_value eval6(void);
static expr_value eval7(void);

static expr_value eval1(void) {
    expr_value left = eval2();

    while (!failed && peek() != NULL && strcmp(peek(), "|") == 0) {
        take();

        expr_value right = eval2();

        if (!true_value(&left))
            left = right;
    }

    return left;
}

static expr_value eval2(void) {
    expr_value left = eval3();

    while (!failed && peek() != NULL && strcmp(peek(), "&") == 0) {
        take();

        expr_value right = eval3();

        if (!(true_value(&left) && true_value(&right)))
            left = make_number(0);
    }

    return left;
}

static int comparison(const char* operator, const expr_value* left,
                      const expr_value* right) {
    int order;

    if (left->is_number && right->is_number)
        order = left->number < right->number ? -1 : left->number > right->number;
    else
        order = strcmp(left->text, right->text);

    order = order < 0 ? -1 : order > 0 ? 1 : 0;

    switch (operator[0]) {
    case '=':
        return order == 0;
    case '!':
        return order != 0;
    case '<':
        return operator[1] == '=' ? order <= 0 : order<0;
    case '>':
        return operator[1] == '=' ? order >= 0 : order> 0;
    }

    return 0;
}

static expr_value eval3(void) {
    expr_value left = eval4();

    while (!failed && peek() != NULL) {
        const char* operator= peek();

        if (strcmp(operator, "=") != 0 && strcmp(operator, "!=") != 0 &&
            strcmp(operator, "<") != 0 && strcmp(operator, "<=") != 0 &&
            strcmp(operator, ">") != 0 && strcmp(operator, ">=") != 0)
            break;

        take();

        expr_value right = eval4();

        left = make_number(comparison(operator, & left, &right));
    }

    return left;
}

static expr_value eval4(void) {
    expr_value left = eval5();

    while (!failed && peek() != NULL &&
           (strcmp(peek(), "+") == 0 || strcmp(peek(), "-") == 0)) {
        char operation = peek()[0];

        take();

        expr_value right = eval5();

        long long first  = integer_of(&left, 0);
        long long second = integer_of(&right, 0);
        long long result = 0;

        if (failed)
            return empty_value();

        int overflow = operation == '+' ? __builtin_add_overflow(first, second, &result)
                                        : __builtin_sub_overflow(first, second, &result);
        if (overflow) {
            syntax_error("integer overflow");

            return empty_value();
        }

        left = make_number(result);
    }

    return left;
}

static expr_value eval5(void) {
    expr_value left = eval6();

    while (!failed && peek() != NULL &&
           (strcmp(peek(), "*") == 0 || strcmp(peek(), "/") == 0 ||
            strcmp(peek(), "%") == 0)) {
        char operation = peek()[0];

        take();

        expr_value right = eval6();

        long long first  = integer_of(&left, 0);
        long long second = integer_of(&right, 0);

        if (failed)
            return empty_value();

        if (operation != '*' && second == 0) {
            syntax_error("division by zero");

            return empty_value();
        }

        if (operation != '*' && first == LLONG_MIN && second == -1) {
            syntax_error("integer overflow");

            return empty_value();
        }

        long long result = operation == '*'   ? first * second
                           : operation == '/' ? first / second
                                              : first % second;

        if (operation == '*' && second != 0 && result / second != first) {
            syntax_error("integer overflow");

            return empty_value();
        }

        left = make_number(result);
    }

    return left;
}

static expr_value match_value(const expr_value* subject, const expr_value* pattern) {
    regex_t expression;

    int status = regcomp(&expression, pattern->text, 0);

    if (status != 0) {
        char message[256];

        regerror(status, &expression, message, sizeof message);

        syntax_error(message);

        return empty_value();
    }

    size_t groups = expression.re_nsub;

    regmatch_t* matches = malloc((groups + 1) * sizeof *matches);

    if (matches == NULL) {
        regfree(&expression);

        syntax_error("out of memory");

        return empty_value();
    }

    expr_value result;

    if (regexec(&expression, subject->text, groups + 1, matches, 0) != 0 ||
        matches[0].rm_so != 0) {
        result = groups > 0 ? make_text("", 0) : make_number(0);
    }
    else if (groups > 0) {
        if (matches[1].rm_so < 0)
            result = make_text("", 0);
        else
            result = make_text(subject->text + matches[1].rm_so,
                               (size_t) (matches[1].rm_eo - matches[1].rm_so));
    }
    else {
        result = make_number(matches[0].rm_eo - matches[0].rm_so);
    }

    free(matches);
    regfree(&expression);

    return result;
}

static expr_value eval6(void) {
    expr_value left = eval7();

    while (!failed && peek() != NULL && strcmp(peek(), ":") == 0) {
        take();

        expr_value right = eval7();

        left = match_value(&left, &right);
    }

    return left;
}

static expr_value eval7(void) {
    const char* token = peek();
    if (token == NULL) {
        missing_argument(NULL);

        return empty_value();
    }

    if (strcmp(token, "+") == 0) {
        take();

        const char* quoted = peek();
        if (quoted == NULL) {
            missing_argument("+");

            return empty_value();
        }

        take();

        return make_operand(quoted);
    }

    if (strcmp(token, "length") == 0) {
        take();

        expr_value argument = eval7();

        if (failed)
            return empty_value();

        return make_number((long long) strlen(argument.text));
    }

    if (strcmp(token, "match") == 0 || strcmp(token, "index") == 0) {
        char name[8];

        snprintf(name, sizeof name, "%s", token);
        take();

        expr_value subject = eval7();

        if (peek() == NULL) {
            missing_argument(name);

            return empty_value();
        }

        expr_value pattern = eval7();

        if (failed)
            return empty_value();

        if (name[0] == 'm')
            return match_value(&subject, &pattern);

        size_t position = strcspn(subject.text, pattern.text);

        if (subject.text[position] == '\0')
            return make_number(0);

        return make_number((long long) position + 1);
    }

    if (strcmp(token, "substr") == 0) {
        take();

        expr_value string = eval7();

        if (peek() == NULL) {
            missing_argument("substr");

            return empty_value();
        }

        expr_value position = eval7();

        if (peek() == NULL) {
            missing_argument("substr");

            return empty_value();
        }

        expr_value length = eval7();

        if (failed)
            return empty_value();

        long long start = position.is_number ? position.number : 0;
        long long count = length.is_number ? length.number : 0;
        long long size  = (long long) strlen(string.text);

        if (start < 1 || start > size || count <= 0)
            return make_text("", 0);

        long long available = size - start + 1;

        if (count > available)
            count = available;

        return make_text(string.text + start - 1, (size_t) count);
    }

    take();

    return make_operand(token);
}

static int print_help(void) {
    return cu_help(
        "expr", "EXPRESSION",
        "Print the value of EXPRESSION to standard output.\n"
        "\n"
        "EXPRESSION may be a string or an integer, or an expression\n"
        "built from the operators below, in increasing precedence:\n"
        "\n"
        "  |             returns ARG1 if it is neither null nor 0, else ARG2\n"
        "  &             returns ARG1 if neither argument is null or 0, else 0\n"
        "  = >= > != < <=  comparison; numeric if both arguments are integers\n"
        "  + -           arithmetic\n"
        "  * / %         arithmetic\n"
        "  :             match ARG1 against the basic regular expression ARG2\n"
        "\n"
        "  match STR REG  identical to STR : REG\n"
        "  substr STR POS LEN  substring of STR\n"
        "  index STR CHARS     position in STR of the first character of CHARS\n"
        "  length STR          length of STR\n"
        "\n"
        "A keyword or operator can be used as a string operand by\n"
        "prefixing it with '+'.\n"
        "\n"
        "Exit status is 0 if EXPRESSION is neither null nor 0, 1 if it is,\n"
        "and 2 if EXPRESSION is syntactically invalid or an error occurred.");
}

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--help") == 0)
        return print_help();

    if (argc == 2 && strcmp(argv[1], "--version") == 0)
        return cu_tool_version("expr");

    if (argc < 2) {
        missing_argument(NULL);

        return 2;
    }

    tokens      = argv + 1;
    token_count = argc - 1;
    token_index = 0;
    failed      = 0;

    expr_value result = eval1();

    if (!failed && token_index < token_count) {
        char message[256];

        snprintf(message, sizeof message, "syntax error: unexpected argument '%s'",
                 tokens[token_index]);

        syntax_error(message);
    }

    if (failed)
        return 2;

    if (cu_puts(result.text) < 0 || cu_puts_fd(CU_STDOUT, "\n") < 0)
        return 2;

    return true_value(&result) ? 0 : 1;
}
