#pragma once

#include <sys/stat.h>

/* ANSI color for a directory entry, or NULL when its type has no color. */
static inline const char* cu_ls_color_code(mode_t mode) {
    if (S_ISDIR(mode))
        return "\033[34m";

    if (S_ISLNK(mode))
        return "\033[36m";

    /* Bright yellow: plain 33 reads as brown on most palettes. */
    if (S_ISCHR(mode) || S_ISBLK(mode))
        return "\033[1;33m";

    if (S_ISREG(mode) && (mode & (S_IXUSR | S_IXGRP | S_IXOTH)))
        return "\033[32m";

    return 0;
}
