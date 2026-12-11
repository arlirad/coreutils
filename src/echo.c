#include "common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hex_value(unsigned char value) {
    if (value >= '0' && value <= '9')
        return value - '0';

    if (value >= 'a' && value <= 'f')
        return value - 'a' + 10;

    if (value >= 'A' && value <= 'F')
        return value - 'A' + 10;

    return -1;
}

static int is_octal(unsigned char value) {
    return value >= '0' && value <= '7';
}

static int finish(int display_return) {
    if (display_return)
        putchar('\n');

    return fflush(stdout) == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    int display_return = 1;
    int posix_correct  = getenv("POSIXLY_CORRECT") != NULL;
    int allow_options  = !posix_correct || (argc > 1 && strcmp(argv[1], "-n") == 0);
    int interpret      = 0;

    if (allow_options && argc == 2) {
        if (strcmp(argv[1], "--help") == 0)
            return cu_help("echo", "[-neE] [STRING]...",
                           "Echo the STRING(s) to standard output.\n"
                           "\n"
                           "  -n     do not output the trailing newline\n"
                           "  -e     enable interpretation of backslash escapes\n"
                           "  -E     disable interpretation of backslash escapes "
                           "(default)\n"
                           "\n"
                           "If -e is in effect, the following sequences are recognized:\n"
                           "\n"
                           "  \\\\     backslash\n"
                           "  \\a     alert (bell)\n"
                           "  \\b     backspace\n"
                           "  \\c     produce no further output\n"
                           "  \\e     escape\n"
                           "  \\f     form feed\n"
                           "  \\n     new line\n"
                           "  \\r     carriage return\n"
                           "  \\t     horizontal tab\n"
                           "  \\v     vertical tab\n"
                           "  \\0NNN  byte with octal value NNN (1 to 3 digits)\n"
                           "  \\xHH   byte with hexadecimal value HH (1 to 2 digits)");

        if (strcmp(argv[1], "--version") == 0)
            return cu_tool_version("echo");
    }

    --argc;
    ++argv;

    if (allow_options) {
        while (argc > 0 && argv[0][0] == '-') {
            const char* flags = argv[0] + 1;

            size_t index;

            /* Only a word made of n/e/E is an option; anything else is echoed. */
            for (index = 0; flags[index] != '\0'; ++index) {
                if (flags[index] != 'e' && flags[index] != 'E' && flags[index] != 'n')
                    goto just_echo;
            }

            if (index == 0)
                goto just_echo;

            while (*flags != '\0') {
                switch (*flags++) {
                case 'e':
                    interpret = 1;

                    break;
                case 'E':
                    interpret = 0;

                    break;
                case 'n':
                    display_return = 0;

                    break;
                }
            }

            --argc;
            ++argv;
        }
    }

just_echo:

    if (interpret || posix_correct) {
        while (argc > 0) {
            const char* text = argv[0];

            unsigned char value;

            while ((value = (unsigned char) *text++) != '\0') {
                if (value == '\\' && *text != '\0') {
                    value = (unsigned char) *text++;

                    switch (value) {
                    case 'a':
                        value = '\a';

                        break;
                    case 'b':
                        value = '\b';

                        break;
                    case 'c':
                        return finish(0);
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
                    case 'x': {
                        int digit = hex_value((unsigned char) *text);
                        if (digit < 0)
                            goto not_an_escape;

                        ++text;

                        value = (unsigned char) digit;

                        digit = hex_value((unsigned char) *text);

                        if (digit >= 0) {
                            ++text;

                            value = (unsigned char) (value * 16 + digit);
                        }

                        break;
                    }
                    case '0':
                        value = 0;

                        if (!is_octal((unsigned char) *text))
                            break;

                        value = (unsigned char) (*text++ - '0');

                        /* Fall through to the generic octal digits. */
                    case '1':
                    case '2':
                    case '3':
                    case '4':
                    case '5':
                    case '6':
                    case '7':
                        value = (unsigned char) (value - '0');

                        if (is_octal((unsigned char) *text))
                            value = (unsigned char) (value * 8 + (*text++ - '0'));

                        if (is_octal((unsigned char) *text))
                            value = (unsigned char) (value * 8 + (*text++ - '0'));

                        break;
                    case '\\':
                        break;
                    not_an_escape:
                    default:
                        putchar('\\');
                        break;
                    }
                }

                putchar(value);
            }

            --argc;
            ++argv;

            if (argc > 0)
                putchar(' ');
        }

        return finish(display_return);
    }

    while (argc > 0) {
        fputs(argv[0], stdout);
        --argc;
        ++argv;

        if (argc > 0)
            putchar(' ');
    }

    return finish(display_return);
}
