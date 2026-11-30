#include <sys/stat.h>

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <unistd.h>

struct swap_rule {
    const char* name;
    const char* victim;
    int         directory;
    int         fired;
};

static struct swap_rule* active_swap;

static void chmod_test_hook(int dirfd, const char* name, int fd);

#define ASTIA_CHMOD_TEST_HOOK chmod_test_hook
#define main chmod_program_main
#include "../src/chmod.c"
#undef main

static int failures;

static char fixture_template[] = "/tmp/chmod-symlink-XXXXXX";

static void chmod_test_hook(int dirfd, const char* name, int fd) {
    struct swap_rule* rule = active_swap;
    struct stat       info;

    if (rule == 0 || rule->fired || strcmp(name, rule->name) != 0)
        return;

    if (fstat(fd, &info) != 0 || (S_ISDIR(info.st_mode) != 0) != rule->directory)
        return;

    rule->fired = 1;

    if (unlinkat(dirfd, name, rule->directory ? AT_REMOVEDIR : 0) != 0)
        return;

    (void) symlinkat(rule->victim, dirfd, name);
}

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

static int run_chmod(const char* option, const char* mode, const char* target) {
    char* argv[5];

    int argc = 0;

    argv[argc++] = "chmod";

    if (option != 0)
        argv[argc++] = (char*) option;

    argv[argc++] = (char*) mode;
    argv[argc++] = (char*) target;
    argv[argc]   = 0;

    return chmod_program_main(argc, argv);
}

static void expect_chmod(const char* what, const char* option, const char* mode,
                         const char* target) {
    int status = run_chmod(option, mode, target);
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

static int join_path(char* out, size_t capacity, const char* base, const char* rest) {
    int written = snprintf(out, capacity, "%s/%s", base, rest);

    return written < 0 || (size_t) written >= capacity ? -1 : 0;
}

static void check_swap_escape(const char* root) {
    char tree[PATH_MAX];
    char leaf[PATH_MAX];
    char outside[PATH_MAX];
    char victim[PATH_MAX];

    if (join_path(tree, sizeof tree, root, "swap-tree") < 0 ||
        join_path(leaf, sizeof leaf, tree, "leaf") < 0 ||
        join_path(outside, sizeof outside, root, "swap-outside") < 0 ||
        join_path(victim, sizeof victim, outside, "victim") < 0) {
        printf("chmod symlink test failed: swap fixture paths\n");
        ++failures;

        return;
    }

    if (mkdir(tree, 0755) != 0 || mkdir(outside, 0755) != 0) {
        printf("chmod symlink test failed: swap fixture directories\n");
        ++failures;

        return;
    }

    make_file(leaf, 0644);
    make_file(victim, 0644);

    struct swap_rule rule = {"leaf", victim, 0, 0};

    active_swap = &rule;

    int status = run_chmod("-R", "0700", tree);

    active_swap = 0;

    if (status != 0 || !rule.fired) {
        printf("chmod symlink test failed: swapped file: status %d fired %d\n", status,
               rule.fired);
        ++failures;
    }

    expect_mode("swapped file target untouched", victim, 0644);
    expect_symlink("swapped file entry is a symlink", leaf);
}

static void check_swap_directory_escape(const char* root) {
    char tree[PATH_MAX];
    char nested[PATH_MAX];
    char file[PATH_MAX];
    char outside[PATH_MAX];
    char keep[PATH_MAX];

    if (join_path(tree, sizeof tree, root, "dswap-tree") < 0 ||
        join_path(nested, sizeof nested, tree, "sub") < 0 ||
        join_path(file, sizeof file, tree, "file") < 0 ||
        join_path(outside, sizeof outside, root, "dswap-outside") < 0 ||
        join_path(keep, sizeof keep, outside, "keep") < 0) {
        printf("chmod symlink test failed: directory swap fixture paths\n");
        ++failures;

        return;
    }

    if (mkdir(tree, 0755) != 0 || mkdir(nested, 0755) != 0 || mkdir(outside, 0755) != 0) {
        printf("chmod symlink test failed: directory swap fixture directories\n");
        ++failures;

        return;
    }

    make_file(file, 0644);
    make_file(keep, 0644);

    struct swap_rule rule = {"sub", outside, 1, 0};

    active_swap = &rule;

    int status = run_chmod("-R", "0700", tree);

    active_swap = 0;

    if (status != 0 || !rule.fired) {
        printf("chmod symlink test failed: swapped directory: status %d fired %d\n",
               status, rule.fired);
        ++failures;
    }

    expect_mode("swapped directory target untouched", outside, 0755);
    expect_mode("swapped directory target file untouched", keep, 0644);
    expect_mode("swapped directory sibling changed", file, 0700);
    expect_symlink("swapped directory entry is a symlink", nested);
}

static void check_permission_error(const char* root) {
    if (geteuid() == 0)
        return;

    char tree[PATH_MAX];
    char locked[PATH_MAX];

    if (join_path(tree, sizeof tree, root, "perm-tree") < 0 ||
        join_path(locked, sizeof locked, tree, "locked") < 0) {
        printf("chmod symlink test failed: permission fixture paths\n");
        ++failures;

        return;
    }

    if (mkdir(tree, 0755) != 0 || mkdir(locked, 0755) != 0 || chmod(locked, 0000) != 0) {
        printf("chmod symlink test failed: permission fixture setup\n");
        ++failures;

        return;
    }

    int status = run_chmod("-R", "0755", tree);

    (void) chmod(locked, 0755);

    if (status != 1) {
        printf("chmod symlink test failed: unreadable entry status %d expected 1\n",
               status);
        ++failures;
    }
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
        check_swap_escape(root);
        check_swap_directory_escape(root);
        check_permission_error(root);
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
