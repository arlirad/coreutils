#include "common.h"
#include <sys/stat.h>

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static const char* program = "test";

static int report_missing(const char* after) {
    cu_puts_fd(CU_STDERR, program);
    cu_puts_fd(CU_STDERR, ": missing argument after '");
    cu_puts_fd(CU_STDERR, after);
    cu_puts_fd(CU_STDERR, "'\n");

    return 2;
}

static int unary(const char* op, const char* argument) {
    struct stat info;

    if (strcmp(op, "-z") == 0)
        return argument[0] == '\0';

    if (strcmp(op, "-n") == 0)
        return argument[0] != '\0';

    if (strcmp(op, "-e") == 0)
        return stat(argument, &info) == 0;

    if (strcmp(op, "-f") == 0)
        return stat(argument, &info) == 0 && S_ISREG(info.st_mode);

    if (strcmp(op, "-d") == 0)
        return stat(argument, &info) == 0 && S_ISDIR(info.st_mode);

    if (strcmp(op, "-h") == 0 || strcmp(op, "-L") == 0)
        return lstat(argument, &info) == 0 && S_ISLNK(info.st_mode);

    if (strcmp(op, "-p") == 0)
        return stat(argument, &info) == 0 && S_ISFIFO(info.st_mode);

    if (strcmp(op, "-S") == 0)
        return stat(argument, &info) == 0 && S_ISSOCK(info.st_mode);

    if (strcmp(op, "-b") == 0)
        return stat(argument, &info) == 0 && S_ISBLK(info.st_mode);

    if (strcmp(op, "-c") == 0)
        return stat(argument, &info) == 0 && S_ISCHR(info.st_mode);

    if (strcmp(op, "-s") == 0)
        return stat(argument, &info) == 0 && info.st_size > 0;

    if (strcmp(op, "-r") == 0)
        return access(argument, R_OK) == 0;

    if (strcmp(op, "-w") == 0)
        return access(argument, W_OK) == 0;

    if (strcmp(op, "-x") == 0)
        return access(argument, X_OK) == 0;

    if (strcmp(op, "-g") == 0)
        return stat(argument, &info) == 0 && (info.st_mode & S_ISGID) != 0;

    if (strcmp(op, "-u") == 0)
        return stat(argument, &info) == 0 && (info.st_mode & S_ISUID) != 0;

    if (strcmp(op, "-k") == 0)
        return stat(argument, &info) == 0 && (info.st_mode & S_ISVTX) != 0;

    if (strcmp(op, "-O") == 0)
        return stat(argument, &info) == 0 && info.st_uid == geteuid();

    if (strcmp(op, "-G") == 0)
        return stat(argument, &info) == 0 && info.st_gid == getegid();

    if (strcmp(op, "-N") == 0)
        return stat(argument, &info) == 0 && info.st_mtime > info.st_atime;

    if (strcmp(op, "-t") == 0) {
        char* end = NULL;

        long fd = strtol(argument, &end, 10);

        if (end == argument || *end != '\0' || fd < 0 || fd > 1024)
            return 0;

        return isatty((int) fd);
    }

    cu_puts_fd(CU_STDERR, program);
    cu_puts_fd(CU_STDERR, ": unknown operand '");
    cu_puts_fd(CU_STDERR, op);
    cu_puts_fd(CU_STDERR, "'\n");

    return 2;
}

static int binary(const char* left, const char* op, const char* right) {
    if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0)
        return strcmp(left, right) == 0;

    if (strcmp(op, "!=") == 0)
        return strcmp(left, right) != 0;

    if (strcmp(op, "<") == 0)
        return strcmp(left, right) < 0;

    if (strcmp(op, ">") == 0)
        return strcmp(left, right) > 0;

    if (strcmp(op, "-eq") == 0 || strcmp(op, "-ne") == 0 || strcmp(op, "-lt") == 0 ||
        strcmp(op, "-le") == 0 || strcmp(op, "-gt") == 0 || strcmp(op, "-ge") == 0) {
        char* end_left  = NULL;
        char* end_right = NULL;

        errno = 0;

        long long first  = strtoll(left, &end_left, 10);
        long long second = strtoll(right, &end_right, 10);

        if (end_left == left || *end_left != '\0' || end_right == right ||
            *end_right != '\0' || errno != 0) {
            cu_puts_fd(CU_STDERR, program);
            cu_puts_fd(CU_STDERR, ": integer expression expected\n");

            return 2;
        }

        if (strcmp(op, "-eq") == 0)
            return first == second;

        if (strcmp(op, "-ne") == 0)
            return first != second;

        if (strcmp(op, "-lt") == 0)
            return first < second;

        if (strcmp(op, "-le") == 0)
            return first <= second;

        if (strcmp(op, "-gt") == 0)
            return first > second;

        return first >= second;
    }

    if (strcmp(op, "-nt") == 0 || strcmp(op, "-ot") == 0 || strcmp(op, "-ef") == 0) {
        struct stat first;
        struct stat second;

        const int left_exists  = stat(left, &first) == 0;
        const int right_exists = stat(right, &second) == 0;

        if (strcmp(op, "-ef") == 0)
            return left_exists && right_exists && first.st_dev == second.st_dev &&
                   first.st_ino == second.st_ino;

        if (strcmp(op, "-nt") == 0) {
            if (!left_exists)
                return 0;

            return !right_exists || first.st_mtime > second.st_mtime;
        }

        if (!right_exists)
            return 0;

        return !left_exists || first.st_mtime < second.st_mtime;
    }

    return -1; /* not a binary operator */
}

static int is_unary(const char* op) {
    static const char* const names[] = {"-b", "-c", "-d", "-e", "-f", "-g", "-h", "-k",
                                        "-L", "-N", "-O", "-G", "-p", "-r", "-s", "-S",
                                        "-t", "-u", "-w", "-x", "-z", "-n"};

    for (size_t index = 0; index < sizeof names / sizeof names[0]; ++index) {
        if (strcmp(op, names[index]) == 0)
            return 1;
    }

    return 0;
}

static int is_binary(const char* op) {
    static const char* const names[] = {"=",   "==",  "!=",  "<",   ">",   "-eq", "-ne",
                                        "-lt", "-le", "-gt", "-ge", "-nt", "-ot", "-ef"};

    for (size_t index = 0; index < sizeof names / sizeof names[0]; ++index) {
        if (strcmp(op, names[index]) == 0)
            return 1;
    }

    return 0;
}

/* Recursive descent over the full grammar: ! > -a > -o. */
static int parse_or(char** arguments, int count, int* position);

static int parse_primary(char** arguments, int count, int* position) {
    if (*position >= count)
        return 0;

    const char* token = arguments[*position];

    if (strcmp(token, "(") == 0) {
        ++*position;

        int inner = parse_or(arguments, count, position);

        if (*position < count && strcmp(arguments[*position], ")") == 0)
            ++*position;

        return inner;
    }

    if (*position + 2 < count && is_binary(arguments[*position + 1])) {
        int result = binary(token, arguments[*position + 1], arguments[*position + 2]);

        *position += 3;

        return result;
    }

    if (is_unary(token) && *position + 1 < count) {
        int result = unary(token, arguments[*position + 1]);

        *position += 2;

        return result;
    }

    ++*position;

    return token[0] != '\0';
}

static int parse_not(char** arguments, int count, int* position) {
    if (*position < count && strcmp(arguments[*position], "!") == 0) {
        ++*position;

        return !parse_not(arguments, count, position);
    }

    return parse_primary(arguments, count, position);
}

static int parse_and(char** arguments, int count, int* position) {
    int left = parse_not(arguments, count, position);

    while (*position < count && strcmp(arguments[*position], "-a") == 0) {
        ++*position;

        int right = parse_not(arguments, count, position);

        left = left && right;
    }

    return left;
}

static int parse_or(char** arguments, int count, int* position) {
    int left = parse_and(arguments, count, position);

    while (*position < count && strcmp(arguments[*position], "-o") == 0) {
        ++*position;

        int right = parse_and(arguments, count, position);

        left = left || right;
    }

    return left;
}

/* The POSIX rules for one to four arguments, then the full grammar. */
static int test_expression(char** arguments, int count) {
    if (count == 0)
        return 0;

    if (count == 1)
        return arguments[0][0] != '\0';

    if (count == 2) {
        if (strcmp(arguments[0], "!") == 0)
            return arguments[1][0] == '\0';

        if (is_unary(arguments[0]))
            return unary(arguments[0], arguments[1]);

        if (is_binary(arguments[1]) || strcmp(arguments[1], "-a") == 0 ||
            strcmp(arguments[1], "-o") == 0)
            return report_missing(arguments[1]);

        if (is_binary(arguments[0]) || strcmp(arguments[0], "-a") == 0 ||
            strcmp(arguments[0], "-o") == 0)
            return report_missing(arguments[0]);

        return 0;
    }

    if (count == 3) {
        if (is_binary(arguments[1]))
            return binary(arguments[0], arguments[1], arguments[2]);

        if (strcmp(arguments[0], "!") == 0)
            return test_expression(arguments + 1, 2);

        if (strcmp(arguments[0], "(") == 0 && strcmp(arguments[2], ")") == 0)
            return test_expression(arguments + 1, 1);

        if (strcmp(arguments[1], "-a") == 0)
            return test_expression(arguments, 1) && test_expression(arguments + 2, 1);

        if (strcmp(arguments[1], "-o") == 0)
            return test_expression(arguments, 1) || test_expression(arguments + 2, 1);

        return 0;
    }

    if (count == 4) {
        if (strcmp(arguments[0], "!") == 0)
            return !test_expression(arguments + 1, 3);

        if (strcmp(arguments[0], "(") == 0 && strcmp(arguments[3], ")") == 0)
            return test_expression(arguments + 1, 2);
    }

    int position = 0;

    int result = parse_or(arguments, count, &position);

    if (position != count) {
        cu_puts_fd(CU_STDERR, program);
        cu_puts_fd(CU_STDERR, ": extra argument '");
        cu_puts_fd(CU_STDERR, arguments[position]);
        cu_puts_fd(CU_STDERR, "'\n");

        return 2;
    }

    return result;
}

int main(int argc, char** argv) {
    const char* name  = argc > 0 && argv[0] != NULL ? argv[0] : "test";
    const char* slash = strrchr(name, '/');

    if (slash != NULL)
        name = slash + 1;

    program = name;

    int bracket = strcmp(name, "[") == 0;

    if (bracket) {
        if (argc < 2 || strcmp(argv[argc - 1], "]") != 0) {
            cu_puts_fd(CU_STDERR, "[: missing ']'\\n");

            return 2;
        }

        --argc;
    }

    if (argc == 2 && cu_arg_is(argv[1], 0, "--help"))
        return cu_help(bracket ? "[" : "test", "EXPRESSION",
                       "Evaluate EXPRESSION and exit with its status.\\n"
                       "Unary: -e -f -d -h -L -p -S -b -c -s -r -w -x -g -u -k -O -G "
                       "-N -t -z -n.\\n"
                       "Binary: = == != < > -eq -ne -lt -le -gt -ge -nt -ot -ef.\\n"
                       "Operators: ! EXP, EXP -a EXP, EXP -o EXP, ( EXP ).");

    if (argc == 2 && cu_arg_is(argv[1], 0, "--version"))
        return cu_tool_version(bracket ? "[" : "test");

    int result = test_expression(argv + 1, argc - 1);

    return result == 2 ? 2 : result == 1 ? 0 : 1;
}
