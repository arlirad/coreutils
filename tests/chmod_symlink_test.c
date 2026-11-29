#define main chmod_program_main
#include "../src/chmod.c"
#undef main

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>

static int failures;

static char fixture_template[] = "/tmp/chmod-symlink-XXXXXX";

static const char* under(const char* root, const char* rest) {
    static char         slots[8][PATH_MAX];
    static unsigned int index;

    char* slot = slots[index++ % 8];

    if (snprintf(slot, sizeof slots[0], "%s/%s", root, rest) >= (int) sizeof slots[0]) {
        printf("chmod symlink test failed: path too long: %s/%s\n", root, rest);
        ++failures;

        slot[0] = '\0';
    }

    return slot;
}

static void expect_mode(const char* what, const char* path, mode_t expected) {
    struct stat info = {0};

    if (lstat(path, &info) == 0 && (info.st_mode & 07777) == expected)
        return;

    printf("chmod symlink test failed: %s: %s mode %04o expected %04o\n", what, path,
           (unsigned int) (info.st_mode & 07777), (unsigned int) expected);
    ++failures;
}

static void expect_symlink(const char* what, const char* path) {
    struct stat info;

    if (lstat(path, &info) == 0 && S_ISLNK(info.st_mode))
        return;

    printf("chmod symlink test failed: %s: %s is not a symlink\n", what, path);
    ++failures;
}

static void make_file(const char* path, mode_t mode) {
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0600);

    if (fd < 0 || close(fd) != 0 || chmod(path, mode) != 0) {
        printf("chmod symlink test failed: fixture setup: %s\n", path);
        ++failures;
    }
}

static void expect_chmod(const char* what, const char* option, const char* mode,
                         const char* target) {
    char* argv[5];

    int argc = 0;

    argv[argc++] = "chmod";

    if (option != 0)
        argv[argc++] = (char*) option;

    argv[argc++] = (char*) mode;
    argv[argc++] = (char*) target;
    argv[argc]   = 0;

    int status = chmod_program_main(argc, argv);

    if (status != 0) {
        printf("chmod symlink test failed: %s: status %d\n", what, status);
        ++failures;
    }
}

static void build_fixture(const char* root) {
    if (mkdir(under(root, "tree"), 0755) != 0 ||
        mkdir(under(root, "tree/sub"), 0755) != 0 ||
        mkdir(under(root, "tree/real"), 0755) != 0 ||
        mkdir(under(root, "outside"), 0755) != 0 ||
        mkdir(under(root, "outside/dir"), 0755) != 0) {
        printf("chmod symlink test failed: fixture directories\n");
        ++failures;

        return;
    }

    make_file(under(root, "outside/secret"), 0600);
    make_file(under(root, "outside/plain"), 0600);
    make_file(under(root, "outside/dir/file"), 0604);
    make_file(under(root, "tree/file"), 0644);
    make_file(under(root, "tree/sub/file"), 0644);
    make_file(under(root, "tree/real/file"), 0644);

    if (chmod(under(root, "outside/dir"), 0751) != 0 ||
        symlink(under(root, "outside/secret"), under(root, "tree/sub/secret_link")) !=
            0 ||
        symlink(under(root, "outside/dir"), under(root, "tree/outdir_link")) != 0 ||
        symlink("..", under(root, "tree/sub/up_link")) != 0 ||
        symlink("self_link", under(root, "tree/self_link")) != 0) {
        printf("chmod symlink test failed: fixture symlinks\n");
        ++failures;
    }
}

static void check_recursive_walk(const char* root) {
    expect_chmod("recursive walk", "-R", "0777", under(root, "tree"));

    expect_mode("recursive walk root", under(root, "tree"), 0777);
    expect_mode("recursive walk subdirectory", under(root, "tree/sub"), 0777);
    expect_mode("recursive walk nested directory", under(root, "tree/real"), 0777);
    expect_mode("recursive walk file", under(root, "tree/file"), 0777);
    expect_mode("recursive walk nested file", under(root, "tree/sub/file"), 0777);
    expect_mode("recursive walk real subdirectory file", under(root, "tree/real/file"),
                0777);

    expect_mode("outside file untouched", under(root, "outside/secret"), 0600);
    expect_mode("outside directory untouched", under(root, "outside/dir"), 0751);
    expect_mode("outside directory file untouched", under(root, "outside/dir/file"),
                0604);

    expect_symlink("outside file link kept", under(root, "tree/sub/secret_link"));
    expect_symlink("outside directory link kept", under(root, "tree/outdir_link"));
    expect_symlink("ancestor loop kept", under(root, "tree/sub/up_link"));
    expect_symlink("self loop kept", under(root, "tree/self_link"));
}

static void check_operand_followed(const char* root) {
    make_file(under(root, "outside/operand"), 0600);

    if (symlink(under(root, "outside/operand"), under(root, "operand_link")) != 0) {
        printf("chmod symlink test failed: operand link fixture\n");
        ++failures;

        return;
    }

    expect_chmod("symlink operand", 0, "0640", under(root, "operand_link"));

    expect_mode("symlink operand target changed", under(root, "outside/operand"), 0640);
    expect_symlink("symlink operand kept", under(root, "operand_link"));

    if (mkdir(under(root, "operand_dir"), 0755) != 0 ||
        symlink("operand_dir", under(root, "operand_dir_link")) != 0) {
        printf("chmod symlink test failed: directory operand fixture\n");
        ++failures;

        return;
    }

    make_file(under(root, "operand_dir/file"), 0600);

    expect_chmod("symlink directory operand", "-R", "0750",
                 under(root, "operand_dir_link"));

    expect_mode("symlink directory operand target", under(root, "operand_dir"), 0750);
    expect_mode("symlink directory operand descended", under(root, "operand_dir/file"),
                0750);
    expect_symlink("symlink directory operand kept", under(root, "operand_dir_link"));
}

int main(void) {
    char* root = mkdtemp(fixture_template);
    if (root == 0) {
        printf("chmod symlink test failed: fixture directory\n");

        return 1;
    }

    build_fixture(root);

    if (failures == 0) {
        check_recursive_walk(root);
        check_operand_followed(root);
    }

    char command[PATH_MAX + 32];

    if (snprintf(command, sizeof command, "rm -rf -- '%s'", root) >=
            (int) sizeof command ||
        system(command) != 0) {
        printf("chmod symlink test failed: fixture cleanup\n");
        ++failures;
    }

    if (failures != 0) {
        printf("%d chmod symlink test(s) failed\n", failures);

        return 1;
    }

    printf("chmod symlink tests ok\n");

    return 0;
}
