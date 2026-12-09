#include "../src/ls_color.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void expect(const char* what, mode_t mode, const char* expected) {
    const char* actual = cu_ls_color_code(mode);

    if ((actual == 0) != (expected == 0) ||
        (actual != 0 && strcmp(actual, expected) != 0)) {
        printf("ls color test failed: %s: got %s expected %s\n", what,
               actual == 0 ? "(none)" : actual, expected == 0 ? "(none)" : expected);
        ++failures;
    }
}

int main(void) {
    expect("directory", S_IFDIR | 0755, "\033[34m");
    expect("symlink", S_IFLNK | 0777, "\033[36m");
    expect("char device", S_IFCHR | 0600, "\033[1;33m");
    expect("block device", S_IFBLK | 0600, "\033[1;33m");
    expect("executable", S_IFREG | 0755, "\033[32m");
    expect("plain file", S_IFREG | 0644, 0);
    expect("fifo", S_IFIFO | 0644, 0);
    expect("socket", S_IFSOCK | 0644, 0);

    if (failures != 0)
        return 1;

    printf("ls color tests ok\n");

    return 0;
}
