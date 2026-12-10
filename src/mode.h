#pragma once

#include <sys/stat.h>

#include <string.h>
#include <unistd.h>

#define CU_SETUID 04000
#define CU_SETGID 02000
#define CU_STICKY 01000
#define CU_PERMS 07777

static int cu_is_octal(const char* value) {
    if (*value == '\0')
        return 0;

    for (const char* cursor = value; *cursor != '\0'; ++cursor) {
        if (*cursor < '0' || *cursor > '7')
            return 0;
    }

    return 1;
}

static int cu_parse_octal(const char* value, mode_t* result) {
    unsigned int mode = 0;

    for (const char* cursor = value; *cursor != '\0'; ++cursor) {
        mode = (mode << 3) | (unsigned int) (*cursor - '0');
        if (mode > CU_PERMS)
            return -1;
    }

    *result = (mode_t) mode;

    return 0;
}

static unsigned int cu_who_bits(char who) {
    if (who == 'u')
        return 1;

    if (who == 'g')
        return 2;

    if (who == 'o')
        return 4;

    return 7;
}

static unsigned int cu_perm_bits(char perm, unsigned int target, mode_t current,
                                 int directory) {
    unsigned int result = 0;

    if (perm == 'r')
        result = 4;
    else if (perm == 'w')
        result = 2;
    else if (perm == 'x')
        result = 1;
    else if (perm == 'X')
        result = directory || (current & 0111) != 0 ? 1 : 0;
    else if (perm == 's')
        return target == 1 ? CU_SETUID : target == 2 ? CU_SETGID : 0;
    else if (perm == 't')
        return (target & 4) != 0 ? CU_STICKY : 0;
    else if (perm == 'u')
        result = (current >> 6) & 7;
    else if (perm == 'g')
        result = (current >> 3) & 7;
    else if (perm == 'o')
        result = current & 7;

    if (target == 1)
        result <<= 6;
    else if (target == 2)
        result <<= 3;

    return result;
}

static int cu_parse_symbolic(const char* value, mode_t current, int directory,
                             mode_t* result) {
    unsigned int mask = umask(0);

    (void) umask(mask);

    const char* cursor = value;

    while (*cursor != '\0') {
        unsigned int who          = 0;
        int          explicit_who = 0;

        while (*cursor == 'u' || *cursor == 'g' || *cursor == 'o' || *cursor == 'a') {
            explicit_who = 1;
            who |= cu_who_bits(*cursor++);
        }

        unsigned int allowed = explicit_who ? who : 7;

        const char* clause_end = cursor;

        while (*clause_end != '\0' && *clause_end != ',') {
            ++clause_end;
        }

        if (*cursor != '+' && *cursor != '-' && *cursor != '=')
            return -1;

        while (*cursor == '+' || *cursor == '-' || *cursor == '=') {
            char operation = *cursor++;

            mode_t bits = 0;

            while (cursor < clause_end && strchr("rwxXstugo", *cursor) != 0) {
                char perm = *cursor++;

                if (perm == 's' && !explicit_who) {
                    bits |= CU_SETUID | CU_SETGID;

                    continue;
                }

                for (unsigned int target = 1; target <= 4; target <<= 1) {
                    if ((allowed & target) != 0)
                        bits |= cu_perm_bits(perm, target, current, directory);
                }
            }

            if (cursor != clause_end)
                return -1;

            if (!explicit_who)
                bits &= (mode_t) ~(mask & 0777);

            if (operation == '+') {
                current |= bits;
            }
            else if (operation == '-') {
                current &= (mode_t) ~bits;
            }
            else {
                mode_t clear = 0;

                if ((allowed & 1) != 0)
                    clear |= 0700 | CU_SETUID;

                if ((allowed & 2) != 0)
                    clear |= 0070 | CU_SETGID;

                if ((allowed & 4) != 0)
                    clear |= 0007 | CU_STICKY;

                current = (mode_t) ((current & ~clear) | bits);
            }
        }

        if (*clause_end == ',') {
            cursor = clause_end + 1;

            if (*cursor == '\0')
                return -1;
        }
        else {
            cursor = clause_end;
        }

        if (*cursor == '\0')
            break;
    }

    *result = current & CU_PERMS;

    return 0;
}

static int cu_parse_mode(const char* value, mode_t current, int directory,
                         mode_t* result) {
    if (cu_is_octal(value))
        return cu_parse_octal(value, result);

    return cu_parse_symbolic(value, current, directory, result);
}
