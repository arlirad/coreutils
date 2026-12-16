#include <astia/api/syscalls.h>
#include <astia/version.h>

#include "../src/ls_mode.h"
#include "ls_mode_cases.h"
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pty.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define UNAME_FIELD_MAX 64

static const char* uname_all_expected(void) {
    static char expected[2 * UNAME_FIELD_MAX + 32];

    char release[UNAME_FIELD_MAX + 1];
    char version[UNAME_FIELD_MAX + 1];

    snprintf(release, sizeof release, "%s", ASTIA_VERSION_STRING);
    snprintf(version, sizeof version, "Astia %s", ASTIA_VERSION_STRING);
    snprintf(expected, sizeof expected, "Astia astia %s %s x86_64 Astia\n", release,
             version);

    return expected;
}

static int fail(const char* what) {
    printf("coreutils test failed: %s\n", what);

    return 1;
}

static int uname_expected_is_current(void) {
    return strcmp(uname_all_expected(), "Astia astia 0.1 Astia kernel x86_64 Astia\n") !=
           0;
}

static int put_file(const char* path, const char* text) {
    FILE* file = fopen(path, "w");
    if (file == NULL)
        return -1;

    if (fwrite(text, 1, strlen(text), file) != strlen(text)) {
        fclose(file);

        return -1;
    }

    return fclose(file);
}

static int same_mtime(const char* left, const char* right) {
    struct stat first;
    struct stat second;

    return stat(left, &first) == 0 && stat(right, &second) == 0 &&
           first.st_mtime == second.st_mtime;
}

static int is_file(const char* path) {
    struct stat info;

    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
}

static int mode_is(const char* path, mode_t mode) {
    struct stat info;

    return stat(path, &info) == 0 && (info.st_mode & 0777) == mode;
}

static int is_directory(const char* path) {
    struct stat info;

    return stat(path, &info) == 0 && S_ISDIR(info.st_mode);
}

static int is_symlink(const char* path) {
    struct stat info;

    return lstat(path, &info) == 0 && S_ISLNK(info.st_mode);
}

static int is_absent(const char* path) {
    struct stat info;

    return lstat(path, &info) != 0 && errno == ENOENT;
}

static int symlink_target_is(const char* path, const char* expected) {
    char buffer[256];

    long count = readlink(path, buffer, sizeof buffer - 1);
    if (count < 0)
        return 0;

    buffer[count] = '\0';

    return strcmp(buffer, expected) == 0;
}

static int same_file(const char* left, const char* right) {
    struct stat left_info;
    struct stat right_info;

    return stat(left, &left_info) == 0 && stat(right, &right_info) == 0 &&
           left_info.st_dev == right_info.st_dev && left_info.st_ino == right_info.st_ino;
}

static int has_mode(const char* path, mode_t mode) {
    struct stat info;

    return stat(path, &info) == 0 && (info.st_mode & 07777) == mode;
}

static int set_timestamps(const char* path, time_t atime, time_t mtime) {
    struct timespec times[2] = {{atime, 0}, {mtime, 0}};

    return utimensat(AT_FDCWD, path, times, 0);
}

static int fork_cow_checks(void) {
    enum { page_count = 1024 };

    const size_t page_bytes = 4096;
    const size_t length     = (size_t) page_count * page_bytes;

    unsigned char* area =
        mmap(NULL, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (area == MAP_FAILED)
        return fail("fork cow mmap");

    for (size_t page = 0; page < page_count; ++page) {
        area[page * page_bytes] = (unsigned char) (page * 31u + 7u);
    }

    pid_t child = fork();
    if (child < 0) {
        (void) munmap(area, length);

        return fail("fork cow fork");
    }

    if (child == 0) {
        for (size_t page = 0; page < page_count; ++page) {
            if (area[page * page_bytes] != (unsigned char) (page * 31u + 7u))
                _Exit(1);
        }

        for (size_t page = 0; page < page_count; ++page) {
            area[page * page_bytes] = (unsigned char) (page * 17u + 3u);
        }

        for (size_t page = 0; page < page_count; ++page) {
            if (area[page * page_bytes] != (unsigned char) (page * 17u + 3u))
                _Exit(2);
        }

        _Exit(0);
    }

    int status = 0;

    if (waitpid(child, &status, 0) != child || !WIFEXITED(status) ||
        WEXITSTATUS(status) != 0) {
        (void) munmap(area, length);

        return fail("fork cow child");
    }

    for (size_t page = 0; page < page_count; ++page) {
        if (area[page * page_bytes] != (unsigned char) (page * 31u + 7u)) {
            (void) munmap(area, length);

            return fail("fork cow parent");
        }
    }

    for (size_t page = 0; page < page_count; ++page) {
        area[page * page_bytes] ^= 0x5a;
    }

    for (size_t page = 0; page < page_count; ++page) {
        if (area[page * page_bytes] !=
            (unsigned char) (((unsigned char) (page * 31u + 7u)) ^ 0x5a)) {
            (void) munmap(area, length);

            return fail("fork cow parent write");
        }
    }

    if (munmap(area, length) != 0)
        return fail("fork cow munmap");

    return 0;
}

static int file_equals(const char* path, const char* expected) {
    FILE* file = fopen(path, "r");

    char   buffer[512];
    size_t length;
    size_t offset = 0;
    int    equal  = 1;

    if (file == NULL)
        return 0;

    length = strlen(expected);

    while (offset < length) {
        size_t chunk = length - offset;

        if (chunk > sizeof buffer)
            chunk = sizeof buffer;

        if (fread(buffer, 1, chunk, file) != chunk ||
            memcmp(buffer, expected + offset, chunk) != 0) {
            equal = 0;

            break;
        }

        offset += chunk;
    }

    if (equal && fgetc(file) != EOF)
        equal = 0;

    fclose(file);

    return equal;
}

static int credential_checks(void) {
    const char* file = "/tmp/coreutils_owner";
    const char* link = "/tmp/coreutils_owner_link";
    struct stat st;
    gid_t       groups[16];

    int count = getgroups(0, NULL);

    if (count < 0 || count > 16 || setgroups(-1, groups) != -1 || errno != EINVAL)
        return fail("groups validation");

    if (count != 0 && getgroups(count, groups) != count)
        return fail("getgroups");

    (void) unlink(file);
    (void) unlink(link);

    int fd = open(file, O_CREAT | O_RDWR, 0640);

    if (fd < 0 || fstat(fd, &st) != 0 || st.st_uid != getuid() || st.st_gid != getgid()) {
        if (fd >= 0)
            close(fd);

        return fail("ownership inheritance");
    }

    if (chown(file, getuid(), getgid()) != 0 || symlink(file, link) != 0 ||
        lchown(link, getuid(), getgid()) != 0 || lstat(link, &st) != 0 ||
        !S_ISLNK(st.st_mode))
        return fail("ownership APIs");

    close(fd);
    unlink(link);
    unlink(file);

    return 0;
}

static int account_checks(void) {
    struct passwd* root   = getpwnam("root");
    struct passwd* by_uid = getpwuid(0);
    struct group*  users  = getgrnam("users");

    char login[32];

    if (root == NULL || by_uid == NULL || users == NULL ||
        strcmp(root->pw_name, "root") != 0 || by_uid->pw_uid != 0 ||
        users->gr_gid != 1000 || getlogin_r(login, sizeof login) != 0 ||
        strcmp(login, "root") != 0)
        return fail("account lookup");

    return 0;
}

/* Run one real utility, collecting stdout and checking its exit status and
 * output.  The test input is a file because it also keeps the runner
 * independent of the terminal and serial-device setup used by QEMU. */
static int run_env(const char* name, char* const argv[], const char* input,
                   int expected_status, const char* expected_output, int exact,
                   char* const envp[]) {
    int saved_stdin = -1;

    if (input != NULL) {
        if (put_file("/tmp/coreutils_stdin", input) != 0)
            return -1;

        int fd = open("/tmp/coreutils_stdin", O_RDONLY);
        if (fd < 0)
            return -1;

        saved_stdin = dup(0);
        if (saved_stdin < 0) {
            close(fd);

            return -1;
        }

        if (dup2(fd, 0) < 0) {
            close(fd);
            close(saved_stdin);

            return -1;
        }

        close(fd);
    }

    char path[64];

    if (strlen(argv[0]) + 6 >= sizeof path) {
        if (saved_stdin >= 0) {
            (void) dup2(saved_stdin, 0);
            close(saved_stdin);
        }

        return -1;
    }

    snprintf(path, sizeof path, "/bin/%s", argv[0]);

    int saved_stdout = -1;
    int output_fd    = -1;

    if (expected_output != NULL) {
        saved_stdout = dup(1);
        output_fd    = open("/tmp/coreutils_stdout", O_WRONLY | O_CREAT | O_TRUNC, 0600);

        if (saved_stdout < 0 || output_fd < 0 || dup2(output_fd, 1) < 0) {
            if (output_fd >= 0)
                close(output_fd);

            if (saved_stdout >= 0) {
                (void) dup2(saved_stdout, 1);
                close(saved_stdout);
            }

            if (saved_stdin >= 0) {
                (void) dup2(saved_stdin, 0);
                close(saved_stdin);
            }

            return -1;
        }

        close(output_fd);
    }

    char* const default_envp[] = {"PATH=/bin", "COREUTILS_TEST=present", NULL};

    int child = spawnve(path, argv, envp == NULL ? default_envp : envp);
    if (child < 0) {
        if (saved_stdout >= 0)
            (void) dup2(saved_stdout, 1);

        if (saved_stdout >= 0)
            close(saved_stdout);

        if (saved_stdin >= 0) {
            (void) dup2(saved_stdin, 0);
            close(saved_stdin);
        }

        return -1;
    }

    int status = 0;
    int ok =
        waitpid(child, &status, 0) == child && ((status >> 8) & 255) == expected_status;

    if (saved_stdout >= 0) {
        if (dup2(saved_stdout, 1) < 0)
            ok = 0;

        close(saved_stdout);
    }

    if (saved_stdin >= 0) {
        if (dup2(saved_stdin, 0) < 0)
            ok = 0;

        close(saved_stdin);
    }

    if (!ok) {
        printf("run %s: status=%d\n", name, status >> 8 & 255);

        return -1;
    }

    if (expected_output != NULL &&
        !file_equals("/tmp/coreutils_stdout", expected_output)) {
        if (exact == 0) {
            FILE* output = fopen("/tmp/coreutils_stdout", "r");

            char actual[512] = {0};

            if (output == NULL || fread(actual, 1, sizeof actual - 1, output) == 0 ||
                strstr(actual, expected_output) == NULL) {
                if (output != NULL)
                    fclose(output);

                return -1;
            }

            fclose(output);
        }
        else {
            return -1;
        }
    }

    return 0;
}

static int run(const char* name, char* const argv[], const char* input,
               int expected_status, const char* expected_output, int exact) {
    return run_env(name, argv, input, expected_status, expected_output, exact, NULL);
}

static int read_all(int fd, char* buffer, size_t capacity) {
    size_t used = 0;

    while (used + 1 < capacity) {
        long count = read(fd, buffer + used, capacity - 1 - used);

        if (count < 0 && errno == EINTR)
            continue;

        if (count <= 0)
            break;

        used += (size_t) count;
    }

    buffer[used] = '\0';

    return 0;
}

/* A colored record spells the level as "\033[32mINFO\033[0m", so drop the
 * escape sequences before looking for the level marker. */
static size_t plain_line(const char* line, size_t length, char* result, size_t capacity) {
    size_t used = 0;

    for (size_t index = 0; index < length && used + 1 < capacity;) {
        if (line[index] == '\033' && index + 1 < length && line[index + 1] == '[') {
            index += 2;

            while (index < length && (line[index] < '@' || line[index] > '~')) {
                ++index;
            }

            if (index < length)
                ++index;

            continue;
        }

        result[used++] = line[index++];
    }

    result[used] = '\0';

    return used;
}

static int is_kernel_log_line(const char* line, size_t length) {
    char plain[512];

    length = plain_line(line, length, plain, sizeof plain);

    if (length == 0 || plain[0] != '[')
        return 0;

    static const char* const markers[] = {" INFO] ", " WARN] ", "ERROR] ", "DEBUG] ",
                                          "PANIC] "};
    const char*              end       = plain + length;

    for (size_t marker = 0; marker < sizeof markers / sizeof markers[0]; ++marker) {
        size_t marker_length = strlen(markers[marker]);

        for (const char* cursor = plain; cursor + marker_length <= end; ++cursor) {
            if (memcmp(cursor, markers[marker], marker_length) == 0)
                return 1;
        }
    }

    return 0;
}

static void strip_kernel_log(char* text) {
    char* read  = text;
    char* write = text;

    while (*read != '\0') {
        char* newline = strchr(read, '\n');

        size_t length = newline != NULL ? (size_t) (newline - read) + 1 : strlen(read);

        if (!is_kernel_log_line(read, length)) {
            memmove(write, read, length);

            write += length;
        }

        read += length;
    }

    *write = '\0';
}

static int run_pty(const char* name, char* const argv[], char* const envp[],
                   unsigned short columns, const char* expected_output) {
    int master = -1;
    int slave  = -1;

    struct winsize window = {24, columns, 0, 0};

    char output[512];
    char path[64];

    if (openpty(&master, &slave, NULL, NULL, &window) != 0)
        return fail(name);

    struct termios settings;

    if (tcgetattr(slave, &settings) == 0) {
        settings.c_oflag &= ~OPOST;
        settings.c_lflag &= ~(ECHO | ICANON);

        (void) tcsetattr(slave, TCSANOW, &settings);
    }

    snprintf(path, sizeof path, "/bin/%s", argv[0]);

    int saved_stdout = dup(1);

    if (saved_stdout < 0 || dup2(slave, 1) < 0) {
        if (saved_stdout >= 0)
            close(saved_stdout);

        close(master);
        close(slave);

        return fail(name);
    }

    close(slave);

    int child = spawnve(path, argv, envp);

    (void) dup2(saved_stdout, 1);
    close(saved_stdout);

    if (child < 0) {
        close(master);

        return fail(name);
    }

    read_all(master, output, sizeof output);
    strip_kernel_log(output);

    int status = 0;
    int ok     = waitpid(child, &status, 0) == child && ((status >> 8) & 255) == 0;

    close(master);

    if (!ok || strcmp(output, expected_output) != 0) {
        printf("run %s: status=%d output=[%s]\n", name, status >> 8 & 255, output);

        return fail(name);
    }

    return 0;
}

static int check(const char* name, char* const argv[], const char* input, int status,
                 const char* output, int exact) {
    return run(name, argv, input, status, output, exact) == 0 ? 0 : fail(name);
}

static int check_env(const char* name, char* const argv[], char* const envp[], int status,
                     const char* output, int exact) {
    return run_env(name, argv, NULL, status, output, exact, envp) == 0 ? 0 : fail(name);
}

static int check_pty(const char* name, char* const argv[], char* const envp[],
                     unsigned short columns, const char* output) {
    return run_pty(name, argv, envp, columns, output) == 0 ? 0 : fail(name);
}

static void restore_descriptor(int target, int saved) {
    if (saved >= 0) {
        (void) dup2(saved, target);
        close(saved);
    }
}

/* login is the only utility here that reads from the controlling terminal.
 * Raw mode makes each write a separate read() instead of one canonical line,
 * so the username must be assembled across read calls. */
static int run_login_pty(const char* name, const char* first, const char* second) {
    int master = -1;
    int slave  = -1;

    struct winsize  window = {24, 80, 0, 0};
    struct timespec pause  = {1, 0};

    char output[1024];

    if (openpty(&master, &slave, NULL, NULL, &window) != 0)
        return fail(name);

    struct termios settings;

    if (tcgetattr(slave, &settings) != 0) {
        close(master);
        close(slave);

        return fail(name);
    }

    settings.c_lflag &= ~(ECHO | ICANON);
    settings.c_cc[VMIN]  = 1;
    settings.c_cc[VTIME] = 0;

    if (tcsetattr(slave, TCSANOW, &settings) != 0) {
        close(master);
        close(slave);

        return fail(name);
    }

    int saved_stdin  = dup(0);
    int saved_stdout = dup(1);
    int saved_stderr = dup(2);

    if (saved_stdin < 0 || saved_stdout < 0 || saved_stderr < 0 || dup2(slave, 0) < 0 ||
        dup2(slave, 1) < 0 || dup2(slave, 2) < 0) {
        restore_descriptor(0, saved_stdin);
        restore_descriptor(1, saved_stdout);
        restore_descriptor(2, saved_stderr);
        close(master);
        close(slave);

        return fail(name);
    }

    close(slave);

    char* login_argv[] = {"login", NULL};
    char* login_envp[] = {"PATH=/bin", NULL};

    int child = spawnve("/bin/login", login_argv, login_envp);

    restore_descriptor(0, saved_stdin);
    restore_descriptor(1, saved_stdout);
    restore_descriptor(2, saved_stderr);

    if (child < 0) {
        close(master);

        return fail(name);
    }

    if (write(master, first, strlen(first)) != (long) strlen(first)) {
        close(master);

        return fail(name);
    }

    (void) nanosleep(&pause, NULL);
    (void) write(master, second, strlen(second));

    read_all(master, output, sizeof output);

    int status = 0;
    int ok     = waitpid(child, &status, 0) == child && ((status >> 8) & 255) == 1;
    int passed = ok && strstr(output, "login: ") != NULL &&
                 strstr(output, "unknown local account") == NULL &&
                 strstr(output, "invalid username") == NULL;

    close(master);

    if (!passed)
        printf("run %s: status=%d output=[%s]\n", name, status >> 8 & 255, output);

    return passed ? 0 : fail(name);
}

static int login_pty_checks(void) {
    return run_login_pty("login split username", "ro", "ot\r");
}

static int check_output_excludes(const char* name, char* const argv[], int status,
                                 const char* present, const char* absent) {
    char buffer[1024] = {0};

    FILE* output;

    if (run(name, argv, NULL, status, present, 0) != 0)
        return fail(name);

    output = fopen("/tmp/coreutils_stdout", "r");
    if (output == NULL)
        return fail(name);

    size_t length = fread(buffer, 1, sizeof buffer - 1, output);

    fclose(output);

    buffer[length] = '\0';

    return strstr(buffer, absent) == NULL ? 0 : fail(name);
}

static void cleanup_mkdir_mode_paths(void) {
    static const char* const paths[] = {
        "/tmp/coreutils_mkdir_mode/a/b/c",     "/tmp/coreutils_mkdir_mode/a/b",
        "/tmp/coreutils_mkdir_mode/a",         "/tmp/coreutils_mkdir_mode",
        "/tmp/coreutils_mkdir_restricted/a/b", "/tmp/coreutils_mkdir_restricted/a",
        "/tmp/coreutils_mkdir_restricted",
    };

    for (size_t i = 0; i < sizeof paths / sizeof paths[0]; ++i) {
        (void) chmod(paths[i], 0700);
        (void) rmdir(paths[i]);
    }
}

static int mkdir_mode_checks(void) {
    char* mkdir_umask[]      = {"mkdir", "-p", "/tmp/coreutils_mkdir_mode/a/b/c", NULL};
    char* mkdir_restricted[] = {"mkdir", "-p", "/tmp/coreutils_mkdir_restricted/a/b",
                                NULL};

    cleanup_mkdir_mode_paths();

    mode_t saved_umask = umask(0077);

    int status = check("mkdir -p umask", mkdir_umask, NULL, 0, NULL, 0);

    (void) umask(saved_umask);

    if (status != 0 || !mode_is("/tmp/coreutils_mkdir_mode/a", 0700) ||
        !mode_is("/tmp/coreutils_mkdir_mode/a/b", 0700) ||
        !mode_is("/tmp/coreutils_mkdir_mode/a/b/c", 0700)) {
        cleanup_mkdir_mode_paths();

        return fail("mkdir -p umask modes");
    }

    saved_umask = umask(0777);
    status      = check("mkdir -p restricted umask", mkdir_restricted, NULL, 0, NULL, 0);

    (void) umask(saved_umask);

    if (status != 0 || !mode_is("/tmp/coreutils_mkdir_restricted/a", 0) ||
        !mode_is("/tmp/coreutils_mkdir_restricted/a/b", 0)) {
        cleanup_mkdir_mode_paths();

        return fail("mkdir -p restricted umask modes");
    }

    cleanup_mkdir_mode_paths();

    if (!is_absent("/tmp/coreutils_mkdir_mode") ||
        !is_absent("/tmp/coreutils_mkdir_restricted"))
        return fail("mkdir mode cleanup");

    return 0;
}

static int mv_directory_checks(void) {
    char* mv_into_directory[]           = {"mv", "/tmp/coreutils_mv_file",
                                           "/tmp/coreutils_mv_target", NULL};
    char* mv_directory_into_directory[] = {"mv", "/tmp/coreutils_mv_tree",
                                           "/tmp/coreutils_mv_target", NULL};

    /* The tmpfs at /tmp has a small fixed entry table, so this suite creates
       and removes its own fixtures instead of holding them for the whole run. */
    (void) unlink("/tmp/coreutils_mv_target/coreutils_mv_file");
    (void) unlink("/tmp/coreutils_mv_target/coreutils_mv_tree/nested/file");
    (void) rmdir("/tmp/coreutils_mv_target/coreutils_mv_tree/nested");
    (void) rmdir("/tmp/coreutils_mv_target/coreutils_mv_tree");
    (void) rmdir("/tmp/coreutils_mv_target");
    (void) unlink("/tmp/coreutils_mv_file");
    (void) unlink("/tmp/coreutils_mv_tree/nested/file");
    (void) rmdir("/tmp/coreutils_mv_tree/nested");
    (void) rmdir("/tmp/coreutils_mv_tree");

    if (put_file("/tmp/coreutils_mv_file", "move me\n") != 0 ||
        mkdir("/tmp/coreutils_mv_target", 0777) != 0 ||
        mkdir("/tmp/coreutils_mv_tree", 0777) != 0 ||
        mkdir("/tmp/coreutils_mv_tree/nested", 0777) != 0 ||
        put_file("/tmp/coreutils_mv_tree/nested/file", "mv tree\n") != 0)
        return fail("mv directory fixture setup");

    int status = 0;

    if (check("mv into directory", mv_into_directory, NULL, 0, NULL, 0) != 0 ||
        !is_file("/tmp/coreutils_mv_target/coreutils_mv_file") ||
        is_file("/tmp/coreutils_mv_file"))
        status = 1;

    if (check("mv directory into directory", mv_directory_into_directory, NULL, 0, NULL,
              0) != 0 ||
        !is_directory("/tmp/coreutils_mv_target/coreutils_mv_tree") ||
        is_directory("/tmp/coreutils_mv_tree") ||
        !file_equals("/tmp/coreutils_mv_target/coreutils_mv_tree/nested/file",
                     "mv tree\n"))
        status = 1;

    if (unlink("/tmp/coreutils_mv_target/coreutils_mv_file") != 0 ||
        unlink("/tmp/coreutils_mv_target/coreutils_mv_tree/nested/file") != 0 ||
        rmdir("/tmp/coreutils_mv_target/coreutils_mv_tree/nested") != 0 ||
        rmdir("/tmp/coreutils_mv_target/coreutils_mv_tree") != 0 ||
        rmdir("/tmp/coreutils_mv_target") != 0)
        status = 1;

    return status;
}

static int mv_cross_device_mode_checks(void) {
    char* mv_across[] = {"mv", "/tmp/coreutils_mv_mode", "/tmp/coreutils_mv_mnt/mode",
                         NULL};

    (void) unlink("/tmp/coreutils_mv_mnt/mode");
    (void) unlink("/tmp/coreutils_mv_mode");
    (void) rmdir("/tmp/coreutils_mv_mnt");

    if (mkdir("/tmp/coreutils_mv_mnt", 0700) != 0)
        return fail("mv cross-device mount point");

    if (mount("tmpfs", "/tmp/coreutils_mv_mnt", NULL) != 0) {
        (void) rmdir("/tmp/coreutils_mv_mnt");

        return fail("mv cross-device mount");
    }

    struct stat source_root;
    struct stat destination_root;

    int status = 0;

    if (stat("/tmp", &source_root) != 0 ||
        stat("/tmp/coreutils_mv_mnt", &destination_root) != 0 ||
        source_root.st_dev == destination_root.st_dev ||
        put_file("/tmp/coreutils_mv_mode", "mode\n") != 0 ||
        chmod("/tmp/coreutils_mv_mode", 0640) != 0) {
        status = 1;
    }
    else {
        /* A permissive umask must neither widen nor narrow the source mode. */
        mode_t saved_umask = umask(0077);

        int moved = check("mv cross-device mode", mv_across, NULL, 0, NULL, 0);

        (void) umask(saved_umask);

        if (moved != 0 || is_file("/tmp/coreutils_mv_mode") ||
            !file_equals("/tmp/coreutils_mv_mnt/mode", "mode\n") ||
            !has_mode("/tmp/coreutils_mv_mnt/mode", 0640))
            status = 1;
    }

    if (unlink("/tmp/coreutils_mv_mnt/mode") != 0 && errno != ENOENT)
        status = 1;

    if (unlink("/tmp/coreutils_mv_mode") != 0 && errno != ENOENT)
        status = 1;

    if (umount("/tmp/coreutils_mv_mnt") != 0 || rmdir("/tmp/coreutils_mv_mnt") != 0)
        status = 1;

    return status == 0 ? 0 : fail("mv cross-device mode");
}

static int mv_cross_device_symlink_checks(void) {
    char* mv_relative[] = {"mv", "/tmp/coreutils_mv_symlink",
                           "/tmp/coreutils_mv_symlink_mnt/link", NULL};
    char* mv_dangling[] = {"mv", "/tmp/coreutils_mv_dangling_symlink",
                           "/tmp/coreutils_mv_symlink_mnt/dangling", NULL};

    (void) unlink("/tmp/coreutils_mv_symlink_mnt/link");
    (void) unlink("/tmp/coreutils_mv_symlink_mnt/dangling");
    (void) unlink("/tmp/coreutils_mv_symlink");
    (void) unlink("/tmp/coreutils_mv_dangling_symlink");
    (void) rmdir("/tmp/coreutils_mv_symlink_mnt");

    if (mkdir("/tmp/coreutils_mv_symlink_mnt", 0700) != 0)
        return fail("mv cross-device symlink mount point");

    if (mount("tmpfs", "/tmp/coreutils_mv_symlink_mnt", NULL) != 0) {
        (void) rmdir("/tmp/coreutils_mv_symlink_mnt");

        return fail("mv cross-device symlink mount");
    }

    struct stat source_root;
    struct stat destination_root;

    int status = 0;

    if (stat("/tmp", &source_root) != 0 ||
        stat("/tmp/coreutils_mv_symlink_mnt", &destination_root) != 0 ||
        source_root.st_dev == destination_root.st_dev ||
        symlink("relative/target", "/tmp/coreutils_mv_symlink") != 0 ||
        symlink("/nonexistent/astia-669", "/tmp/coreutils_mv_dangling_symlink") != 0) {
        status = 1;
    }
    else {
        if (check("mv cross-device relative symlink", mv_relative, NULL, 0, NULL, 0) !=
                0 ||
            !is_symlink("/tmp/coreutils_mv_symlink_mnt/link") ||
            !symlink_target_is("/tmp/coreutils_mv_symlink_mnt/link", "relative/target") ||
            !is_absent("/tmp/coreutils_mv_symlink"))
            status = 1;

        if (check("mv cross-device dangling symlink", mv_dangling, NULL, 0, NULL, 0) !=
                0 ||
            !is_symlink("/tmp/coreutils_mv_symlink_mnt/dangling") ||
            !symlink_target_is("/tmp/coreutils_mv_symlink_mnt/dangling",
                               "/nonexistent/astia-669") ||
            !is_absent("/tmp/coreutils_mv_dangling_symlink"))
            status = 1;
    }

    if (unlink("/tmp/coreutils_mv_symlink_mnt/link") != 0 && errno != ENOENT)
        status = 1;

    if (unlink("/tmp/coreutils_mv_symlink_mnt/dangling") != 0 && errno != ENOENT)
        status = 1;

    if (unlink("/tmp/coreutils_mv_symlink") != 0 && errno != ENOENT)
        status = 1;

    if (unlink("/tmp/coreutils_mv_dangling_symlink") != 0 && errno != ENOENT)
        status = 1;

    if (umount("/tmp/coreutils_mv_symlink_mnt") != 0 ||
        rmdir("/tmp/coreutils_mv_symlink_mnt") != 0)
        status = 1;

    return status == 0 ? 0 : fail("mv cross-device symlink");
}

static int ln_checks(void) {
    char* ln_hard[]       = {"ln", "/tmp/coreutils_a", "/tmp/coreutils_hard", NULL};
    char* ln_force_hard[] = {"ln", "-f", "/tmp/coreutils_b", "/tmp/coreutils_hard", NULL};
    char* ln_symbolic[]   = {"ln", "-s", "coreutils_a", "/tmp/coreutils_link", NULL};
    char* ln_symbolic_long[]  = {"ln", "--symbolic", "/tmp/coreutils_a",
                                 "/tmp/coreutils_symlink_long", NULL};
    char* ln_force_symbolic[] = {"ln", "-sf", "/tmp/coreutils_a", "/tmp/coreutils_link",
                                 NULL};
    char* ln_relative_force[] = {"ln", "-sf", "coreutils_a", "/tmp/coreutils_link", NULL};
    char* ln_missing[]        = {"ln", "/tmp/coreutils_missing",
                                 "/tmp/coreutils_symlink_missing", NULL};
    char* readlink_link[]     = {"readlink", "/tmp/coreutils_link", NULL};
    char* ln_into_dir[]       = {"ln", "/tmp/coreutils_a", "/tmp/coreutils_ln_dir", NULL};
    char* ln_into_dir_slash[] = {"ln", "/tmp/coreutils_b", "/tmp/coreutils_ln_dir/",
                                 NULL};
    char* ln_symbolic_into_dir[]       = {"ln", "-s", "coreutils_a",
                                          "/tmp/coreutils_ln_linkdir", NULL};
    char* ln_force_symbolic_into_dir[] = {"ln", "-sf", "coreutils_a",
                                          "/tmp/coreutils_ln_dir", NULL};
    char* ln_force_into_dir[] = {"ln", "-f", "/tmp/coreutils_a", "/tmp/coreutils_ln_dir",
                                 NULL};
    char* readlink_dir_link[] = {"readlink", "/tmp/coreutils_ln_dir/coreutils_a", NULL};
    char* ln_verbose[]   = {"ln", "-v", "-s", "coreutils_a", "/tmp/coreutils_ln_verbose",
                            NULL};
    char* ln_no_target[] = {"ln", "-T", "/tmp/coreutils_a", "/tmp/coreutils_ln_dir",
                            NULL};
    char* readlink_verbose[]      = {"readlink", "/tmp/coreutils_ln_verbose", NULL};
    char* readlink_dir_symbolic[] = {"readlink", "/tmp/coreutils_ln_linkdir/coreutils_a",
                                     NULL};
    char* readlink_long[]         = {"readlink", "/tmp/coreutils_readlink_long", NULL};

    char readlink_long_target[301];
    char readlink_long_expected[302];

    memset(readlink_long_target, 'r', sizeof readlink_long_target - 1);

    readlink_long_target[sizeof readlink_long_target - 1] = '\0';

    memcpy(readlink_long_expected, readlink_long_target, sizeof readlink_long_target - 1);

    readlink_long_expected[sizeof readlink_long_target - 1] = '\n';
    readlink_long_expected[sizeof readlink_long_target]     = '\0';

    (void) unlink("/tmp/coreutils_hard");
    (void) unlink("/tmp/coreutils_link");
    (void) unlink("/tmp/coreutils_symlink_long");
    (void) unlink("/tmp/coreutils_symlink_missing");
    (void) unlink("/tmp/coreutils_readlink_long");
    (void) unlink("/tmp/coreutils_ln_verbose");
    (void) unlink("/tmp/coreutils_ln_dir/coreutils_a");
    (void) unlink("/tmp/coreutils_ln_dir/coreutils_b");
    (void) unlink("/tmp/coreutils_ln_linkdir/coreutils_a");
    (void) rmdir("/tmp/coreutils_ln_dir");
    (void) rmdir("/tmp/coreutils_ln_linkdir");

    if (mkdir("/tmp/coreutils_ln_dir", 0777) != 0 ||
        mkdir("/tmp/coreutils_ln_linkdir", 0777) != 0 ||
        symlink(readlink_long_target, "/tmp/coreutils_readlink_long") != 0)
        return fail("ln directory fixture setup");

    int status = 0;

    if (check("ln hard link", ln_hard, NULL, 0, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_a", "/tmp/coreutils_hard") ||
        is_symlink("/tmp/coreutils_hard") ||
        check("ln existing target", ln_hard, NULL, 1, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_a", "/tmp/coreutils_hard") ||
        check("ln force hard link", ln_force_hard, NULL, 0, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_b", "/tmp/coreutils_hard") ||
        same_file("/tmp/coreutils_a", "/tmp/coreutils_hard") ||
        check("ln symbolic", ln_symbolic, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_link") ||
        check("readlink", readlink_link, NULL, 0, "coreutils_a\n", 1) != 0 ||
        check("readlink 300 byte target", readlink_long, NULL, 0, readlink_long_expected,
              1) != 0 ||
        check("ln -sf symbolic", ln_force_symbolic, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_link") ||
        check("readlink replaced symlink", readlink_link, NULL, 0, "/tmp/coreutils_a\n",
              1) != 0 ||
        check("ln --symbolic", ln_symbolic_long, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_symlink_long") ||
        check("ln missing target", ln_missing, NULL, 1, NULL, 0) != 0 ||
        is_symlink("/tmp/coreutils_symlink_missing") ||
        check("ln -sf relative", ln_relative_force, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_link") ||
        check("ln -v -s", ln_verbose, NULL, 0,
              "'/tmp/coreutils_ln_verbose' -> 'coreutils_a'\n", 1) != 0 ||
        check("readlink ln -v", readlink_verbose, NULL, 0, "coreutils_a\n", 1) != 0 ||
        check("ln -T directory", ln_no_target, NULL, 1, NULL, 0) != 0 ||
        check("readlink restored symlink", readlink_link, NULL, 0, "coreutils_a\n", 1) !=
            0 ||
        check("ln file dir", ln_into_dir, NULL, 0, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_a", "/tmp/coreutils_ln_dir/coreutils_a") ||
        is_symlink("/tmp/coreutils_ln_dir/coreutils_a") ||
        check("ln file dir existing name", ln_into_dir, NULL, 1, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_a", "/tmp/coreutils_ln_dir/coreutils_a") ||
        check("ln file dir trailing slash", ln_into_dir_slash, NULL, 0, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_b", "/tmp/coreutils_ln_dir/coreutils_b") ||
        check("ln -s relative target dir", ln_symbolic_into_dir, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_ln_linkdir/coreutils_a") ||
        check("readlink into dir", readlink_dir_symbolic, NULL, 0, "coreutils_a\n", 1) !=
            0 ||
        check("ln -sf file dir", ln_force_symbolic_into_dir, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_ln_dir/coreutils_a") ||
        check("readlink forced dir link", readlink_dir_link, NULL, 0, "coreutils_a\n",
              1) != 0 ||
        check("ln -f file dir", ln_force_into_dir, NULL, 0, NULL, 0) != 0 ||
        !same_file("/tmp/coreutils_a", "/tmp/coreutils_ln_dir/coreutils_a") ||
        is_symlink("/tmp/coreutils_ln_dir/coreutils_a") ||
        check("readlink after ln -f", readlink_dir_link, NULL, 1, NULL, 0) != 0)
        status = 1;

    (void) unlink("/tmp/coreutils_hard");
    (void) unlink("/tmp/coreutils_symlink_long");
    (void) unlink("/tmp/coreutils_symlink_missing");
    (void) unlink("/tmp/coreutils_readlink_long");
    (void) unlink("/tmp/coreutils_ln_dir/coreutils_a");
    (void) unlink("/tmp/coreutils_ln_dir/coreutils_b");
    (void) unlink("/tmp/coreutils_ln_linkdir/coreutils_a");
    (void) rmdir("/tmp/coreutils_ln_dir");
    (void) rmdir("/tmp/coreutils_ln_linkdir");

    return status;
}

static int ls_symlink_checks(void) {
    char* ls_symlink_file[]     = {"ls", "/tmp/coreutils_link", NULL};
    char* ls_symlink_dir[]      = {"ls", "/tmp/coreutils_ls_link", NULL};
    char* ls_symlink_dir_long[] = {"ls", "-l", "/tmp/coreutils_ls_link", NULL};
    char* ls_long[]             = {"ls", "-l", "/tmp/coreutils_link", NULL};

    (void) unlink("/tmp/coreutils_ls_link");
    (void) unlink("/tmp/coreutils_ls_target/sample");
    (void) rmdir("/tmp/coreutils_ls_target");

    if (mkdir("/tmp/coreutils_ls_target", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_target/sample", "x\n") != 0 ||
        symlink("/tmp/coreutils_ls_target", "/tmp/coreutils_ls_link") != 0)
        return fail("ls symlink fixture setup");

    int status = 0;

    if (check("ls symlink to file", ls_symlink_file, NULL, 0, "/tmp/coreutils_link\n",
              1) != 0 ||
        check("ls -l symlink", ls_long, NULL, 0, " -> coreutils_a\n", 0) != 0 ||
        check("ls symlink to directory", ls_symlink_dir, NULL, 0, "sample\n", 1) != 0 ||
        check("ls -l symlink to directory", ls_symlink_dir_long, NULL, 0,
              " -> /tmp/coreutils_ls_target\n", 0) != 0)
        status = 1;

    (void) unlink("/tmp/coreutils_ls_link");
    (void) unlink("/tmp/coreutils_ls_target/sample");
    (void) rmdir("/tmp/coreutils_ls_target");

    return status;
}

static int ls_hidden_checks(void) {
    char* ls_hidden_default[]  = {"ls", "/tmp/coreutils_ls_col", NULL};
    char* ls_hidden_all[]      = {"ls", "-a", "/tmp/coreutils_ls_col", NULL};
    char* ls_hidden_almost[]   = {"ls", "-A", "/tmp/coreutils_ls_col", NULL};
    char* ls_hidden_long_all[] = {"ls", "-la", "/tmp/coreutils_ls_col", NULL};

    (void) unlink("/tmp/coreutils_ls_col/.hidden");

    if (put_file("/tmp/coreutils_ls_col/.hidden", "x\n") != 0)
        return fail("ls hidden fixture setup");

    int status = 0;

    if (check("ls hides dotfiles by default", ls_hidden_default, NULL, 0,
              "alpha\nbeta\ndelta\ngamma\n", 1) != 0 ||
        check("ls -a lists dotfiles and dot entries", ls_hidden_all, NULL, 0,
              ".\n..\n.hidden\nalpha\nbeta\ndelta\ngamma\n", 1) != 0 ||
        check("ls -A lists dotfiles without dot entries", ls_hidden_almost, NULL, 0,
              ".hidden\nalpha\nbeta\ndelta\ngamma\n", 1) != 0 ||
        check("ls -la combined flags dot entry", ls_hidden_long_all, NULL, 0, " .\n",
              0) != 0 ||
        check("ls -la combined flags hidden entry", ls_hidden_long_all, NULL, 0,
              " .hidden\n", 0) != 0)
        status = 1;

    (void) unlink("/tmp/coreutils_ls_col/.hidden");

    return status;
}

static int ls_mode_checks(void) {
    int status = 0;

    for (size_t index = 0; index < sizeof ls_mode_cases / sizeof ls_mode_cases[0];
         ++index) {
        char actual[11];

        cu_ls_mode_string(ls_mode_cases[index].mode, actual);

        if (strcmp(actual, ls_mode_cases[index].expected) != 0) {
            printf("ls mode test failed: %s: got %s expected %s\n",
                   ls_mode_cases[index].label, actual, ls_mode_cases[index].expected);

            status = 1;
        }
    }

    char* ls_file[] = {"ls", "-l", "/tmp/coreutils_ls_mode", NULL};
    char* ls_link[] = {"ls", "-l", "/tmp/coreutils_ls_link", NULL};

    (void) unlink("/tmp/coreutils_ls_mode");
    (void) unlink("/tmp/coreutils_ls_link");

    if (put_file("/tmp/coreutils_ls_mode", "x\n") != 0)
        return fail("ls mode fixture setup");

    if (chmod("/tmp/coreutils_ls_mode", 0644) != 0 ||
        check("ls -l regular type", ls_file, NULL, 0, "-rw-r--r--", 0) != 0)
        status = 1;

    const struct {
        mode_t      mode;
        const char* expected;
    } special[] = {
        {04755, "-rwsr-xr-x"}, {04644, "-rwSr--r--"}, {02755, "-rwxr-sr-x"},
        {02644, "-rw-r-Sr--"}, {06755, "-rwsr-sr-x"}, {07777, "-rwsrwsrwt"},
        {07666, "-rwSrwSrwT"},
    };

    for (size_t index = 0; index < sizeof special / sizeof special[0]; ++index) {
        if (chmod("/tmp/coreutils_ls_mode", special[index].mode) != 0 ||
            check("ls -l special bits", ls_file, NULL, 0, special[index].expected, 0) !=
                0)
            status = 1;
    }

    (void) unlink("/tmp/coreutils_ls_mode");

    if (symlink("missing", "/tmp/coreutils_ls_link") != 0 ||
        check("ls -l symlink type", ls_link, NULL, 0, "lrwxrwxrwx", 0) != 0)
        status = 1;

    (void) unlink("/tmp/coreutils_ls_link");

    return status;
}

static int rm_directory_checks(void) {
    char* rm_multi[] = {"rm", "-r", "/tmp/coreutils_rm_multi", NULL};

    (void) unlink("/tmp/coreutils_rm_multi/one");
    (void) unlink("/tmp/coreutils_rm_multi/two");
    (void) unlink("/tmp/coreutils_rm_multi/nested/alpha");
    (void) unlink("/tmp/coreutils_rm_multi/nested/beta");
    (void) rmdir("/tmp/coreutils_rm_multi/nested");
    (void) rmdir("/tmp/coreutils_rm_multi");

    if (mkdir("/tmp/coreutils_rm_multi", 0777) != 0 ||
        put_file("/tmp/coreutils_rm_multi/one", "one\n") != 0 ||
        put_file("/tmp/coreutils_rm_multi/two", "two\n") != 0 ||
        mkdir("/tmp/coreutils_rm_multi/nested", 0777) != 0 ||
        put_file("/tmp/coreutils_rm_multi/nested/alpha", "alpha\n") != 0 ||
        put_file("/tmp/coreutils_rm_multi/nested/beta", "beta\n") != 0)
        return fail("rm multi-child fixture setup");

    if (check("rm -r multiple children", rm_multi, NULL, 0, NULL, 0) != 0 ||
        is_directory("/tmp/coreutils_rm_multi") || is_file("/tmp/coreutils_rm_multi/one"))
        return 1;

    return 0;
}

static int find_symlink_checks(void) {
    char* find_tree[]     = {"find", "/tmp/coreutils_find", NULL};
    char* find_follow[]   = {"find", "-L", "/tmp/coreutils_find", NULL};
    char* find_top_link[] = {"find", "-H", "/tmp/coreutils_find/tree/link", NULL};
    char* find_name[]     = {"find", "/tmp/coreutils_find", "-name", "file", NULL};
    char* find_type[]     = {"find", "/tmp/coreutils_find", "-type", "d", NULL};
    char* find_maxdepth[] = {"find", "/tmp/coreutils_find", "-maxdepth", "0", NULL};
    char* find_or[]       = {
        "find", "/tmp/coreutils_find/tree", "-name", "link", "-o", "-name", "file", NULL};

    (void) unlink("/tmp/coreutils_find/tree/self");
    (void) unlink("/tmp/coreutils_find/tree/link");
    (void) unlink("/tmp/coreutils_find/tree/file");
    (void) rmdir("/tmp/coreutils_find/tree");
    (void) unlink("/tmp/coreutils_find/real/file");
    (void) rmdir("/tmp/coreutils_find/real");
    (void) rmdir("/tmp/coreutils_find");

    if (mkdir("/tmp/coreutils_find", 0777) != 0 ||
        mkdir("/tmp/coreutils_find/real", 0777) != 0 ||
        put_file("/tmp/coreutils_find/real/file", "target\n") != 0 ||
        mkdir("/tmp/coreutils_find/tree", 0777) != 0 ||
        put_file("/tmp/coreutils_find/tree/file", "tree\n") != 0 ||
        symlink("../real", "/tmp/coreutils_find/tree/link") != 0 ||
        symlink(".", "/tmp/coreutils_find/tree/self") != 0)
        return fail("find symlink fixture setup");

    int status = 0;

    if (check("find symlink not followed", find_tree, NULL, 0,
              "/tmp/coreutils_find/tree/link\n", 0) != 0 ||
        check_output_excludes("find symlink not descended", find_tree, 0,
                              "/tmp/coreutils_find/real/file\n",
                              "/tmp/coreutils_find/tree/link/file\n") != 0 ||
        check("find self symlink printed", find_tree, NULL, 0,
              "/tmp/coreutils_find/tree/self\n", 0) != 0 ||
        check("find -L follows and breaks cycles", find_follow, NULL, 1,
              "/tmp/coreutils_find/tree/link/file\n", 0) != 0 ||
        check("find -H follows command-line symlink", find_top_link, NULL, 0,
              "/tmp/coreutils_find/tree/link/file\n", 0) != 0 ||
        check("find -name", find_name, NULL, 0,
              "/tmp/coreutils_find/real/file\n/tmp/coreutils_find/tree/file\n", 1) != 0 ||
        check("find -type d", find_type, NULL, 0,
              "/tmp/coreutils_find\n/tmp/coreutils_find/real\n"
              "/tmp/coreutils_find/tree\n",
              1) != 0 ||
        check("find -maxdepth", find_maxdepth, NULL, 0, "/tmp/coreutils_find\n", 1) !=
            0 ||
        check("find -o", find_or, NULL, 0, "/tmp/coreutils_find/tree/file\n", 0) != 0)
        status = 1;

    (void) unlink("/tmp/coreutils_find/tree/self");
    (void) unlink("/tmp/coreutils_find/tree/link");
    (void) unlink("/tmp/coreutils_find/tree/file");
    (void) rmdir("/tmp/coreutils_find/tree");
    (void) unlink("/tmp/coreutils_find/real/file");
    (void) rmdir("/tmp/coreutils_find/real");
    (void) rmdir("/tmp/coreutils_find");

    return status;
}

static int tree_walk_checks(void) {
    char* find_walk[]  = {"find", "/tmp/coreutils_walk", NULL};
    char* cp_walk[]    = {"cp", "-r", "/tmp/coreutils_walk", "/tmp/coreutils_walk_copy",
                          NULL};
    char* chmod_walk[] = {"chmod", "-R", "640", "/tmp/coreutils_walk", NULL};
    char* rm_walk[]    = {"rm", "-r", "/tmp/coreutils_walk", "/tmp/coreutils_walk_copy",
                          NULL};

    (void) unlink("/tmp/coreutils_b");
    (void) unlink("/tmp/coreutils_lines");
    (void) unlink("/tmp/coreutils_mode");
    (void) unlink("/tmp/coreutils_touch");
    (void) unlink("/tmp/coreutils_stdin");
    (void) unlink("/tmp/coreutils_from_stdin");
    (void) unlink("/tmp/coreutils_tee");
    (void) unlink("/tmp/coreutils_long_sort");
    (void) unlink("/tmp/coreutils_tree/nested/file");
    (void) rmdir("/tmp/coreutils_tree/nested");
    (void) rmdir("/tmp/coreutils_tree");
    (void) unlink("/tmp/coreutils_ls_col/gamma");
    (void) unlink("/tmp/coreutils_ls_col/alpha");
    (void) unlink("/tmp/coreutils_ls_col/delta");
    (void) unlink("/tmp/coreutils_ls_col/beta");
    (void) rmdir("/tmp/coreutils_ls_col");
    (void) rmdir("/tmp/coreutils_ls_color/sub");
    (void) rmdir("/tmp/coreutils_ls_color");
    (void) unlink("/tmp/coreutils_ls_wide/abcdefghijklmnopqrstuvwxyz0123");
    (void) rmdir("/tmp/coreutils_ls_wide");
    (void) rmdir("/tmp/coreutils_ls_empty");
    (void) rmdir("/tmp/coreutils_parent/child");
    (void) rmdir("/tmp/coreutils_parent");

    (void) unlink("/tmp/coreutils_walk/a/b/c/file");
    (void) rmdir("/tmp/coreutils_walk/a/b/c");
    (void) rmdir("/tmp/coreutils_walk/a/b");
    (void) unlink("/tmp/coreutils_walk/a/g");
    (void) rmdir("/tmp/coreutils_walk/a");
    (void) unlink("/tmp/coreutils_walk/h/i");
    (void) rmdir("/tmp/coreutils_walk/h");
    (void) rmdir("/tmp/coreutils_walk");
    (void) unlink("/tmp/coreutils_walk_copy/a/b/c/file");
    (void) rmdir("/tmp/coreutils_walk_copy/a/b/c");
    (void) rmdir("/tmp/coreutils_walk_copy/a/b");
    (void) unlink("/tmp/coreutils_walk_copy/a/g");
    (void) rmdir("/tmp/coreutils_walk_copy/a");
    (void) unlink("/tmp/coreutils_walk_copy/h/i");
    (void) rmdir("/tmp/coreutils_walk_copy/h");
    (void) rmdir("/tmp/coreutils_walk_copy");

    if (mkdir("/tmp/coreutils_walk", 0777) != 0 ||
        mkdir("/tmp/coreutils_walk/a", 0777) != 0 ||
        mkdir("/tmp/coreutils_walk/a/b", 0777) != 0 ||
        mkdir("/tmp/coreutils_walk/a/b/c", 0777) != 0 ||
        put_file("/tmp/coreutils_walk/a/b/c/file", "deep\n") != 0 ||
        put_file("/tmp/coreutils_walk/a/g", "side\n") != 0 ||
        mkdir("/tmp/coreutils_walk/h", 0777) != 0 ||
        put_file("/tmp/coreutils_walk/h/i", "other\n") != 0)
        return fail("tree walk fixture setup");

    int status = 0;

    if (check("find nested order", find_walk, NULL, 0,
              "/tmp/coreutils_walk\n"
              "/tmp/coreutils_walk/a\n"
              "/tmp/coreutils_walk/a/b\n"
              "/tmp/coreutils_walk/a/b/c\n"
              "/tmp/coreutils_walk/a/b/c/file\n"
              "/tmp/coreutils_walk/a/g\n"
              "/tmp/coreutils_walk/h\n"
              "/tmp/coreutils_walk/h/i\n",
              1) != 0 ||
        check("cp -r nested tree", cp_walk, NULL, 0, NULL, 0) != 0 ||
        !file_equals("/tmp/coreutils_walk_copy/a/b/c/file", "deep\n") ||
        !file_equals("/tmp/coreutils_walk_copy/a/g", "side\n") ||
        !file_equals("/tmp/coreutils_walk_copy/h/i", "other\n") ||
        check("chmod -R nested tree", chmod_walk, NULL, 0, NULL, 0) != 0 ||
        !has_mode("/tmp/coreutils_walk/a/b/c", 0640) ||
        !has_mode("/tmp/coreutils_walk/a/b/c/file", 0640) ||
        !has_mode("/tmp/coreutils_walk/h/i", 0640) ||
        check("rm -r nested tree", rm_walk, NULL, 0, NULL, 0) != 0 ||
        is_directory("/tmp/coreutils_walk") || is_directory("/tmp/coreutils_walk_copy"))
        status = 1;

    return status;
}

static void remove_cp_symlink_fixture(void) {
    (void) unlink("/tmp/coreutils_cp_links/out/link");
    (void) unlink("/tmp/coreutils_cp_links/out/sub/up");
    (void) unlink("/tmp/coreutils_cp_links/out/sub/file");
    (void) rmdir("/tmp/coreutils_cp_links/out/sub");
    (void) rmdir("/tmp/coreutils_cp_links/out");
    (void) unlink("/tmp/coreutils_cp_links/tree/link");
    (void) unlink("/tmp/coreutils_cp_links/tree/sub/up");
    (void) unlink("/tmp/coreutils_cp_links/tree/sub/file");
    (void) rmdir("/tmp/coreutils_cp_links/tree/sub");
    (void) rmdir("/tmp/coreutils_cp_links/tree");
    (void) rmdir("/tmp/coreutils_cp_links");
}

static int cp_symlink_checks(void) {
    char* cp_links[] = {"cp", "-r", "/tmp/coreutils_cp_links/tree",
                        "/tmp/coreutils_cp_links/out", NULL};

    remove_cp_symlink_fixture();

    if (mkdir("/tmp/coreutils_cp_links", 0777) != 0 ||
        mkdir("/tmp/coreutils_cp_links/tree", 0777) != 0 ||
        mkdir("/tmp/coreutils_cp_links/tree/sub", 0777) != 0 ||
        put_file("/tmp/coreutils_cp_links/tree/sub/file", "linked\n") != 0 ||
        symlink("sub/file", "/tmp/coreutils_cp_links/tree/link") != 0 ||
        symlink("..", "/tmp/coreutils_cp_links/tree/sub/up") != 0)
        return fail("cp symlink fixture setup");

    int status = 0;

    if (check("cp -r symlinks in tree", cp_links, NULL, 0, NULL, 0) != 0 ||
        !is_symlink("/tmp/coreutils_cp_links/out/link") ||
        !symlink_target_is("/tmp/coreutils_cp_links/out/link", "sub/file") ||
        !is_symlink("/tmp/coreutils_cp_links/out/sub/up") ||
        !symlink_target_is("/tmp/coreutils_cp_links/out/sub/up", "..") ||
        !file_equals("/tmp/coreutils_cp_links/out/sub/file", "linked\n"))
        status = 1;

    remove_cp_symlink_fixture();

    return status;
}

static void remove_chmod_symlink_fixture(void) {
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/sub/secret_link");
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/outdir_link");
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/sub/up_link");
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/self_link");
    (void) unlink("/tmp/coreutils_chmod_symlink/file_link");
    (void) unlink("/tmp/coreutils_chmod_symlink/dir_link");
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/file");
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/sub/file");
    (void) unlink("/tmp/coreutils_chmod_symlink/tree/real/file");
    (void) unlink("/tmp/coreutils_chmod_symlink/outside/secret");
    (void) unlink("/tmp/coreutils_chmod_symlink/outside/operand");
    (void) unlink("/tmp/coreutils_chmod_symlink/outside/dir/file");
    (void) unlink("/tmp/coreutils_chmod_symlink/operand_dir/file");
    (void) rmdir("/tmp/coreutils_chmod_symlink/tree/sub");
    (void) rmdir("/tmp/coreutils_chmod_symlink/tree/real");
    (void) rmdir("/tmp/coreutils_chmod_symlink/tree");
    (void) rmdir("/tmp/coreutils_chmod_symlink/outside/dir");
    (void) rmdir("/tmp/coreutils_chmod_symlink/outside");
    (void) rmdir("/tmp/coreutils_chmod_symlink/operand_dir");
    (void) rmdir("/tmp/coreutils_chmod_symlink");
}

static int chmod_symlink_checks(void) {
    char* recursive[]    = {"chmod", "-R", "0700", "/tmp/coreutils_chmod_symlink/tree",
                            NULL};
    char* file_operand[] = {"chmod", "0640", "/tmp/coreutils_chmod_symlink/file_link",
                            NULL};
    char* dir_operand[] = {"chmod", "-R", "0750", "/tmp/coreutils_chmod_symlink/dir_link",
                           NULL};

    remove_chmod_symlink_fixture();

    if (mkdir("/tmp/coreutils_chmod_symlink", 0777) != 0 ||
        mkdir("/tmp/coreutils_chmod_symlink/tree", 0777) != 0 ||
        mkdir("/tmp/coreutils_chmod_symlink/tree/sub", 0777) != 0 ||
        mkdir("/tmp/coreutils_chmod_symlink/tree/real", 0777) != 0 ||
        mkdir("/tmp/coreutils_chmod_symlink/outside", 0777) != 0 ||
        mkdir("/tmp/coreutils_chmod_symlink/outside/dir", 0777) != 0 ||
        mkdir("/tmp/coreutils_chmod_symlink/operand_dir", 0777) != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/outside/secret", "secret\n") != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/outside/operand", "operand\n") != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/outside/dir/file", "outside\n") != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/operand_dir/file", "inside\n") != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/tree/file", "tree\n") != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/tree/sub/file", "sub\n") != 0 ||
        put_file("/tmp/coreutils_chmod_symlink/tree/real/file", "real\n") != 0 ||
        chmod("/tmp/coreutils_chmod_symlink/outside/secret", 0600) != 0 ||
        chmod("/tmp/coreutils_chmod_symlink/outside/operand", 0600) != 0 ||
        chmod("/tmp/coreutils_chmod_symlink/outside/dir", 0751) != 0 ||
        chmod("/tmp/coreutils_chmod_symlink/outside/dir/file", 0604) != 0 ||
        chmod("/tmp/coreutils_chmod_symlink/operand_dir/file", 0600) != 0 ||
        symlink("/tmp/coreutils_chmod_symlink/outside/secret",
                "/tmp/coreutils_chmod_symlink/tree/sub/secret_link") != 0 ||
        symlink("/tmp/coreutils_chmod_symlink/outside/dir",
                "/tmp/coreutils_chmod_symlink/tree/outdir_link") != 0 ||
        symlink("..", "/tmp/coreutils_chmod_symlink/tree/sub/up_link") != 0 ||
        symlink("self_link", "/tmp/coreutils_chmod_symlink/tree/self_link") != 0 ||
        symlink("/tmp/coreutils_chmod_symlink/outside/operand",
                "/tmp/coreutils_chmod_symlink/file_link") != 0 ||
        symlink("operand_dir", "/tmp/coreutils_chmod_symlink/dir_link") != 0)
        return fail("chmod symlink fixture setup");

    int status = 0;

    if (check("chmod -R ignores tree symlinks", recursive, NULL, 0, NULL, 0) != 0 ||
        !mode_is("/tmp/coreutils_chmod_symlink/tree", 0700) ||
        !mode_is("/tmp/coreutils_chmod_symlink/tree/sub", 0700) ||
        !mode_is("/tmp/coreutils_chmod_symlink/tree/real", 0700) ||
        !mode_is("/tmp/coreutils_chmod_symlink/tree/file", 0700) ||
        !mode_is("/tmp/coreutils_chmod_symlink/tree/sub/file", 0700) ||
        !mode_is("/tmp/coreutils_chmod_symlink/tree/real/file", 0700) ||
        !mode_is("/tmp/coreutils_chmod_symlink/outside/secret", 0600) ||
        !mode_is("/tmp/coreutils_chmod_symlink/outside/dir", 0751) ||
        !mode_is("/tmp/coreutils_chmod_symlink/outside/dir/file", 0604) ||
        !is_symlink("/tmp/coreutils_chmod_symlink/tree/sub/secret_link") ||
        !is_symlink("/tmp/coreutils_chmod_symlink/tree/outdir_link") ||
        !is_symlink("/tmp/coreutils_chmod_symlink/tree/sub/up_link") ||
        !is_symlink("/tmp/coreutils_chmod_symlink/tree/self_link") ||
        check("chmod follows symlink operand", file_operand, NULL, 0, NULL, 0) != 0 ||
        !mode_is("/tmp/coreutils_chmod_symlink/outside/operand", 0640) ||
        !is_symlink("/tmp/coreutils_chmod_symlink/file_link") ||
        check("chmod -R follows directory operand", dir_operand, NULL, 0, NULL, 0) != 0 ||
        !mode_is("/tmp/coreutils_chmod_symlink/operand_dir", 0750) ||
        !mode_is("/tmp/coreutils_chmod_symlink/operand_dir/file", 0750) ||
        !is_symlink("/tmp/coreutils_chmod_symlink/dir_link"))
        status = 1;

    remove_chmod_symlink_fixture();

    return status;
}

static int id_checks(void) {
    char* id[]                 = {"id", NULL};
    char* id_all[]             = {"id", "-a", NULL};
    char* id_user[]            = {"id", "-u", NULL};
    char* id_user_name[]       = {"id", "-un", NULL};
    char* id_group[]           = {"id", "-g", NULL};
    char* id_group_name[]      = {"id", "-gn", NULL};
    char* id_groups[]          = {"id", "-G", NULL};
    char* id_groups_name[]     = {"id", "-Gn", NULL};
    char* id_zero_user[]       = {"id", "-zu", NULL};
    char* id_context[]         = {"id", "-Z", NULL};
    char* id_user_operand[]    = {"id", "user", NULL};
    char* id_numeric_operand[] = {"id", "1000", NULL};
    char* id_missing_user[]    = {"id", "nosuchuser", NULL};
    char* id_two_choices[]     = {"id", "-u", "-g", NULL};
    char* id_name_only[]       = {"id", "-n", NULL};
    char* id_zero_default[]    = {"id", "-z", NULL};
    char* id_help[]            = {"id", "--help", NULL};
    char* id_version[]         = {"id", "--version", NULL};
    gid_t groups[2]            = {1000, 10};

    if (check("id newline", id, NULL, 0, "uid=0(root) gid=0(root) groups=0(root)\n", 1) !=
            0 ||
        check("id -a ignored", id_all, NULL, 0,
              "uid=0(root) gid=0(root) groups=0(root)\n", 1) != 0 ||
        check("id -u", id_user, NULL, 0, "0\n", 1) != 0 ||
        check("id -un", id_user_name, NULL, 0, "root\n", 1) != 0 ||
        check("id -g", id_group, NULL, 0, "0\n", 1) != 0 ||
        check("id -gn", id_group_name, NULL, 0, "root\n", 1) != 0 ||
        check("id -G", id_groups, NULL, 0, "0\n", 1) != 0 ||
        check("id -Gn", id_groups_name, NULL, 0, "root\n", 1) != 0 ||
        check("id user", id_user_operand, NULL, 0,
              "uid=1000(user) gid=1000(users) groups=1000(users)\n", 1) != 0 ||
        check("id 1000", id_numeric_operand, NULL, 0,
              "uid=1000(user) gid=1000(users) groups=1000(users)\n", 1) != 0 ||
        check("id missing user", id_missing_user, NULL, 1, NULL, 0) != 0 ||
        check("id -Z", id_context, NULL, 1, NULL, 0) != 0 ||
        check("id two choices", id_two_choices, NULL, 1, NULL, 0) != 0 ||
        check("id name only", id_name_only, NULL, 1, NULL, 0) != 0 ||
        check("id zero default", id_zero_default, NULL, 1, NULL, 0) != 0)
        return 1;

    if (setgroups(2, groups) != 0)
        return fail("id supplementary setup");

    int rc = check("id groups newline", id, NULL, 0,
                   "uid=0(root) gid=0(root) groups=0(root),1000(users),10\n", 1);
    if (rc == 0)
        rc = check("id -G groups", id_groups, NULL, 0, "0 1000 10\n", 1);

    if (rc == 0)
        rc = check("id -Gn groups", id_groups_name, NULL, 1, "root users 10\n", 1);

    if (setgroups(0, NULL) != 0)
        return fail("id supplementary restore");

    if (rc != 0)
        return 1;

    if (check("id -zu", id_zero_user, NULL, 0, "0", 0) != 0)
        return 1;

    char zero_output[4] = {0};
    int  zero_fd        = open("/tmp/coreutils_stdout", O_RDONLY);
    long zero_count = zero_fd >= 0 ? read(zero_fd, zero_output, sizeof zero_output) : -1;

    if (zero_fd >= 0)
        close(zero_fd);

    if (zero_count != 2 || zero_output[0] != '0' || zero_output[1] != '\0')
        return fail("id -zu NUL delimiter");

    if (check("id help newline", id_help, NULL, 0, "Usage: id [OPTION]... [USER]...",
              0) != 0)
        return 1;

    return check("id version newline", id_version, NULL, 0, "id (Astia coreutils) 0.1\n",
                 1);
}

#define LONG_LINE_PADDING 5000

static int sort_empty_checks(void) {
    char* sort_stdin[]      = {"sort", NULL};
    char* sort_empty_file[] = {"sort", "/tmp/coreutils_empty", NULL};

    (void) unlink("/tmp/coreutils_empty");

    if (put_file("/tmp/coreutils_empty", "") != 0)
        return fail("sort empty fixture setup");

    int status = check("sort empty stdin", sort_stdin, "", 0, "", 1) ||
                 check("sort empty file", sort_empty_file, NULL, 0, "", 1);

    (void) unlink("/tmp/coreutils_empty");

    return status;
}

static int sort_operand_checks(void) {
    char* sort_default[]         = {"sort", NULL};
    char* sort_reverse[]         = {"sort", "-r", NULL};
    char* sort_unique[]          = {"sort", "-u", NULL};
    char* sort_reverse_unique[]  = {"sort", "-r", "-u", NULL};
    char* sort_dash[]            = {"sort", "-", NULL};
    char* sort_separator[]       = {"sort", "--", NULL};
    char* sort_file_and_stdin[]  = {"sort", "/tmp/coreutils_sort_operand", "-", NULL};
    char* sort_option_and_file[] = {"sort", "-r", "/tmp/coreutils_sort_operand", NULL};
    char* sort_numeric[]         = {"sort", "-n", NULL};
    char* sort_key[]             = {"sort", "-t", ":", "-k2,2n", NULL};
    char* sort_fold[]            = {"sort", "-f", NULL};
    char* sort_month[]           = {"sort", "-M", NULL};
    char* sort_human[]           = {"sort", "-h", NULL};
    char* sort_version[]         = {"sort", "-V", NULL};
    char* sort_check_bad[]       = {"sort", "-c", NULL};
    char* sort_check_ok[]        = {"sort", "-c", NULL};
    char* sort_write[]           = {"sort", "-o", "/tmp/coreutils_sort_out", NULL};

    if (put_file("/tmp/coreutils_sort_operand", "mike\n") != 0)
        return fail("sort operand fixture setup");

    int status =
        check("sort stdin default", sort_default, "b\na\n", 0, "a\nb\n", 1) ||
        check("sort -r stdin", sort_reverse, "alpha\nzulu\n", 0, "zulu\nalpha\n", 1) ||
        check("sort -u stdin", sort_unique, "b\na\n", 0, "a\nb\n", 1) ||
        check("sort -u interleaved duplicates", sort_unique, "b\na\nb\n", 0, "a\nb\n",
              1) ||
        check("sort -u scattered duplicates", sort_unique,
              "delta\nalpha\ncharlie\nbravo\nalpha\ndelta\n", 0,
              "alpha\nbravo\ncharlie\ndelta\n", 1) ||
        check("sort -r -u stdin", sort_reverse_unique, "b\na\n", 0, "b\na\n", 1) ||
        check("sort - stdin", sort_dash, "b\na\n", 0, "a\nb\n", 1) ||
        check("sort -- stdin", sort_separator, "b\na\n", 0, "a\nb\n", 1) ||
        check("sort file and stdin", sort_file_and_stdin, "alpha\nzulu\n", 0,
              "alpha\nmike\nzulu\n", 1) ||
        check("sort -r file", sort_option_and_file, NULL, 0, "mike\n", 1) ||
        check("sort -n", sort_numeric, "10\n9\n-2\n", 0, "-2\n9\n10\n", 1) ||
        check("sort -k", sort_key, "x:3\ny:1\nz:2\n", 0, "y:1\nz:2\nx:3\n", 1) ||
        check("sort -f", sort_fold, "apple\nBanana\nApple\n", 0, "Apple\napple\nBanana\n",
              1) ||
        check("sort -M", sort_month, "Feb\nJan\nzzz\n", 0, "zzz\nJan\nFeb\n", 1) ||
        check("sort -h", sort_human, "3K\n2M\n1\n", 0, "1\n3K\n2M\n", 1) ||
        check("sort -V", sort_version, "a10\na9\na1\n", 0, "a1\na9\na10\n", 1) ||
        check("sort -c disorder", sort_check_bad, "b\na\n", 1, NULL, 0) ||
        check("sort -c sorted", sort_check_ok, "a\nb\n", 0, NULL, 0) ||
        check("sort -o", sort_write, "b\na\n", 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_sort_out", "a\nb\n");

    (void) unlink("/tmp/coreutils_sort_operand");
    (void) unlink("/tmp/coreutils_sort_out");

    return status;
}

static int long_line_checks(void) {
    static char grep_line[LONG_LINE_PADDING + 64];
    static char cut_line[LONG_LINE_PADDING + 64];
    static char sort_first[LONG_LINE_PADDING + 16];
    static char sort_second[LONG_LINE_PADDING + 16];
    static char head_line[LONG_LINE_PADDING + 2];
    static char head_fixture[LONG_LINE_PADDING + 8];

    static char sort_expected[2 * (LONG_LINE_PADDING + 16) + 1];
    static char sort_input[2 * (LONG_LINE_PADDING + 16) + 1];

    char* grep_boundary[]  = {"grep", "cross-boundary", NULL};
    char* cut_late_field[] = {"cut", "-d", ":", "-f", "2", NULL};
    char* sort_long[]      = {"sort", NULL};
    char* sort_unique[]    = {"sort", "-u", "/tmp/coreutils_long_sort", NULL};
    char* head_long[]      = {"head", "-n", "1", "/tmp/coreutils_long_head", NULL};

    memset(grep_line, 'x', 4090);
    memcpy(grep_line + 4090, "cross-boundary", 14);
    memset(grep_line + 4104, 'y', LONG_LINE_PADDING - 4104);

    grep_line[LONG_LINE_PADDING]     = '\n';
    grep_line[LONG_LINE_PADDING + 1] = '\0';

    memset(cut_line, 'a', LONG_LINE_PADDING);

    cut_line[LONG_LINE_PADDING] = ':';

    memcpy(cut_line + LONG_LINE_PADDING + 1, "tail-field\n", 12);

    memset(sort_first, 'a', LONG_LINE_PADDING);
    memcpy(sort_first + LONG_LINE_PADDING, "a\n", 3);
    memset(sort_second, 'a', LONG_LINE_PADDING);
    memcpy(sort_second + LONG_LINE_PADDING, "b\n", 3);

    size_t first_length  = strlen(sort_first);
    size_t second_length = strlen(sort_second);

    memcpy(sort_expected, sort_first, first_length);
    memcpy(sort_expected + first_length, sort_second, second_length + 1);
    memcpy(sort_input, sort_second, second_length);
    memcpy(sort_input + second_length, sort_first, first_length + 1);

    if (put_file("/tmp/coreutils_long_sort", sort_expected) != 0)
        return fail("long line sort fixture");

    memset(head_line, 'h', LONG_LINE_PADDING);

    head_line[LONG_LINE_PADDING]     = '\n';
    head_line[LONG_LINE_PADDING + 1] = '\0';

    memset(head_fixture, 'h', LONG_LINE_PADDING);
    memcpy(head_fixture + LONG_LINE_PADDING, "\ntail\n", 7);

    if (put_file("/tmp/coreutils_long_head", head_fixture) != 0)
        return fail("long line head fixture");

    int status =
        check("grep line across 4095", grep_boundary, grep_line, 0, grep_line, 1) ||
        check("cut field after 4095", cut_late_field, cut_line, 0, "tail-field\n", 1) ||
        check("sort long lines", sort_long, sort_input, 0, sort_expected, 1) ||
        check("sort -u long lines", sort_unique, NULL, 0, sort_expected, 1) ||
        check("head long line", head_long, NULL, 0, head_line, 1);

    (void) unlink("/tmp/coreutils_long_head");
    (void) unlink("/tmp/coreutils_long_sort");

    return status;
}

#define SORT_GROWTH_LINES 300

static int sort_growth_checks(void) {
    static char input[SORT_GROWTH_LINES * 12 + 1];
    static char expected[SORT_GROWTH_LINES * 12 + 1];

    char* sort_many[] = {"sort", NULL};

    size_t input_length    = 0;
    size_t expected_length = 0;

    for (int index = SORT_GROWTH_LINES - 1; index >= 0; --index) {
        input_length += (size_t) snprintf(
            input + input_length, sizeof input - input_length, "line-%03d\n", index);
    }

    for (int index = 0; index < SORT_GROWTH_LINES; ++index) {
        expected_length +=
            (size_t) snprintf(expected + expected_length,
                              sizeof expected - expected_length, "line-%03d\n", index);
    }

    return check("sort many lines", sort_many, input, 0, expected, 1);
}

static int head_header_checks(void) {
    char* head_pair[]  = {"head", "/tmp/coreutils_head_a", "/tmp/coreutils_head_b", NULL};
    char* head_quiet[] = {"head", "-q", "/tmp/coreutils_head_a", "/tmp/coreutils_head_b",
                          NULL};
    char* head_verbose[] = {"head", "-v", "/tmp/coreutils_head_a", NULL};
    char* head_stdin[]   = {"head", "-v", NULL};
    char* head_dash[]    = {"head", "-", "/tmp/coreutils_head_a", NULL};
    char* head_single[]  = {"head", "/tmp/coreutils_head_a", NULL};

    if (put_file("/tmp/coreutils_head_a", "a\n") != 0 ||
        put_file("/tmp/coreutils_head_b", "b\n") != 0)
        return fail("head header fixtures");

    int status =
        check("head multiple files", head_pair, NULL, 0,
              "==> /tmp/coreutils_head_a <==\na\n\n"
              "==> /tmp/coreutils_head_b <==\nb\n",
              1) ||
        check("head -q", head_quiet, NULL, 0, "a\nb\n", 1) ||
        check("head -v", head_verbose, NULL, 0, "==> /tmp/coreutils_head_a <==\na\n",
              1) ||
        check("head -v stdin", head_stdin, "x\n", 0, "==> standard input <==\nx\n", 1) ||
        check("head dash operand", head_dash, "x\n", 0,
              "==> standard input <==\nx\n\n==> /tmp/coreutils_head_a <==\na\n", 1) ||
        check("head single file", head_single, NULL, 0, "a\n", 1);

    (void) unlink("/tmp/coreutils_head_a");
    (void) unlink("/tmp/coreutils_head_b");

    return status;
}

/* cp reads "-" from stdin; an existing destination directory must receive a
 * literal "-" entry.  Run after the tree removals so the 32-entry tmpfs has
 * room for these fixtures. */
static int cp_stdin_dir_checks(void) {
    char* cp_stdin_dir[]       = {"cp", "-", "/tmp/coreutils_cp_stdin_dir", NULL};
    char* cp_stdin_dir_slash[] = {"cp", "-", "/tmp/coreutils_cp_stdin_dir/", NULL};
    char* cp_stdin_new_file[]  = {"cp", "-", "/tmp/coreutils_cp_stdin_new", NULL};
    char* cp_file_dir[] = {"cp", "/tmp/coreutils_b", "/tmp/coreutils_cp_stdin_dir", NULL};

    int status = 0;

    (void) unlink("/tmp/coreutils_cp_stdin_new");
    (void) unlink("/tmp/coreutils_cp_stdin_dir/-");
    (void) unlink("/tmp/coreutils_cp_stdin_dir/coreutils_b");
    (void) rmdir("/tmp/coreutils_cp_stdin_dir");

    if (mkdir("/tmp/coreutils_cp_stdin_dir", 0777) != 0)
        return fail("cp stdin directory fixture setup");

    status |=
        check("cp stdin into directory", cp_stdin_dir, "to directory\n", 0, NULL, 0);
    status |= !file_equals("/tmp/coreutils_cp_stdin_dir/-", "to directory\n");
    status |=
        check("cp stdin into directory slash", cp_stdin_dir_slash, "slash\n", 0, NULL, 0);
    status |= !file_equals("/tmp/coreutils_cp_stdin_dir/-", "slash\n");

    (void) unlink("/tmp/coreutils_cp_stdin_dir/-");

    status |= check("cp file into directory", cp_file_dir, NULL, 0, NULL, 0);
    status |= !file_equals("/tmp/coreutils_cp_stdin_dir/coreutils_b", "beta\ngamma\n");

    (void) unlink("/tmp/coreutils_cp_stdin_dir/coreutils_b");

    status |= check("cp stdin new file", cp_stdin_new_file, "new file\n", 0, NULL, 0);
    status |= !file_equals("/tmp/coreutils_cp_stdin_new", "new file\n");

    (void) unlink("/tmp/coreutils_cp_stdin_new");
    (void) rmdir("/tmp/coreutils_cp_stdin_dir");

    return status;
}

static int touch_timestamp_checks(void) {
    char* touch_access[]  = {"touch", "-a", "/tmp/coreutils_touch_times", NULL};
    char* touch_modify[]  = {"touch", "-m", "/tmp/coreutils_touch_times", NULL};
    char* touch_both[]    = {"touch", "-a", "-m", "/tmp/coreutils_touch_times", NULL};
    char* touch_default[] = {"touch", "/tmp/coreutils_touch_times", NULL};
    char* touch_create[]  = {"touch", "-a", "/tmp/coreutils_touch_times_created", NULL};

    struct stat info;
    time_t      access_time;

    (void) unlink("/tmp/coreutils_touch_times");
    (void) unlink("/tmp/coreutils_touch_times_created");

    if (put_file("/tmp/coreutils_touch_times", "times\n") != 0)
        return fail("touch timestamp fixture setup");

    if (set_timestamps("/tmp/coreutils_touch_times", 1000, 2000) != 0)
        return fail("touch timestamp fixture set");

    if (check("touch -a preserves mtime", touch_access, NULL, 0, NULL, 0) != 0 ||
        stat("/tmp/coreutils_touch_times", &info) != 0)
        return 1;

    if (info.st_atime == 1000 || info.st_mtime != 2000)
        return fail("touch -a updated the wrong timestamps");

    access_time = info.st_atime;

    if (check("touch -m preserves atime", touch_modify, NULL, 0, NULL, 0) != 0 ||
        stat("/tmp/coreutils_touch_times", &info) != 0)
        return 1;

    if (info.st_atime != access_time || info.st_mtime == 2000)
        return fail("touch -m updated the wrong timestamps");

    if (set_timestamps("/tmp/coreutils_touch_times", 1000, 2000) != 0)
        return fail("touch timestamp reset");

    if (check("touch -a -m updates both", touch_both, NULL, 0, NULL, 0) != 0 ||
        stat("/tmp/coreutils_touch_times", &info) != 0)
        return 1;

    if (info.st_atime == 1000 || info.st_mtime == 2000)
        return fail("touch -a -m missed a timestamp");

    if (set_timestamps("/tmp/coreutils_touch_times", 1000, 2000) != 0)
        return fail("touch timestamp reset");

    if (check("touch default updates both", touch_default, NULL, 0, NULL, 0) != 0 ||
        stat("/tmp/coreutils_touch_times", &info) != 0)
        return 1;

    if (info.st_atime == 1000 || info.st_mtime == 2000)
        return fail("touch default missed a timestamp");

    if (check("touch -a creates missing file", touch_create, NULL, 0, NULL, 0) != 0 ||
        !is_file("/tmp/coreutils_touch_times_created"))
        return fail("touch -a did not create the file");

    (void) unlink("/tmp/coreutils_touch_times");
    (void) unlink("/tmp/coreutils_touch_times_created");

    return 0;
}

static void strip_last_component(char* path) {
    size_t length = strlen(path);

    while (length > 1 && path[length - 1] != '/') {
        --length;
    }

    if (length > 1)
        --length;

    path[length] = '\0';
}

static void remove_long_tree(char* path, const char* base) {
    while (strlen(path) > strlen(base)) {
        if (rmdir(path) != 0)
            return;

        strip_last_component(path);
    }

    (void) rmdir(base);
}

static int long_path_checks(void) {
    const char* relative_component = "abcdefgh";

    char relative[PATH_MAX];
    char absolute[PATH_MAX];
    char actual[PATH_MAX];
    char file[PATH_MAX];
    char expected_output[PATH_MAX + 2];

    struct stat info;

    int fd;

    snprintf(relative, sizeof relative, "/tmp/coreutils_long_relative");

    if (mkdir(relative, 0777) != 0) {
        printf("long relative mkdir: path=%s errno=%d\n", relative, errno);

        return fail("long relative path root");
    }

    if (chdir(relative) != 0) {
        printf("long relative chdir: path=%s errno=%d\n", relative, errno);

        return fail("long relative path root");
    }

    while (strlen(relative) < 300) {
        if (mkdir(relative_component, 0777) != 0) {
            printf("long relative mkdir at %zu bytes: errno %d\n", strlen(relative) + 1,
                   errno);

            return 1;
        }

        if (chdir(relative_component) != 0) {
            printf("long relative chdir at %zu bytes: errno %d\n", strlen(relative) + 1,
                   errno);

            return 1;
        }

        strcat(relative, "/");
        strcat(relative, relative_component);
    }

    if (getcwd(actual, sizeof actual) == NULL || strcmp(actual, relative) != 0)
        return fail("long relative getcwd");

    fd = open("leaf", O_WRONLY | O_CREAT | O_TRUNC, 0600);

    if (fd < 0 || write(fd, "leaf\n", 5) != 5 || close(fd) != 0)
        return fail("long relative open");

    if (stat("leaf", &info) != 0 || !S_ISREG(info.st_mode) || info.st_size != 5)
        return fail("long relative stat");

    char* pwd[] = {"pwd", NULL};

    snprintf(expected_output, sizeof expected_output, "%s\n", relative);

    if (check("pwd long cwd", pwd, NULL, 0, expected_output, 1) != 0)
        return 1;

    if (unlink("leaf") != 0 || chdir("/") != 0)
        return fail("long relative cleanup");

    remove_long_tree(relative, "/tmp/coreutils_long_relative");

    snprintf(absolute, sizeof absolute, "/tmp/coreutils_long_absolute");

    if (mkdir(absolute, 0777) != 0)
        return fail("long absolute path root");

    while (strlen(absolute) < 300) {
        strcat(absolute, "/");
        strcat(absolute, relative_component);

        if (mkdir(absolute, 0777) != 0) {
            printf("long absolute mkdir at %zu bytes: errno %d\n", strlen(absolute),
                   errno);

            return 1;
        }
    }

    if (chdir(absolute) != 0)
        return fail("long absolute chdir");

    if (getcwd(actual, sizeof actual) == NULL || strcmp(actual, absolute) != 0)
        return fail("long absolute getcwd");

    if (chdir("/") != 0)
        return fail("long absolute chdir restore");

    snprintf(file, sizeof file, "%s/leaf", absolute);

    fd = open(file, O_WRONLY | O_CREAT | O_TRUNC, 0600);

    if (fd < 0 || write(fd, "leaf\n", 5) != 5 || close(fd) != 0)
        return fail("long absolute open");

    if (stat(file, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size != 5)
        return fail("long absolute stat");

    if (unlink(file) != 0)
        return fail("long absolute unlink");

    fd = open(absolute, O_RDONLY | O_DIRECTORY);

    if (fd < 0 || close(fd) != 0)
        return fail("long absolute open directory");

    if (stat(absolute, &info) != 0 || !S_ISDIR(info.st_mode))
        return fail("long absolute stat directory");

    remove_long_tree(absolute, "/tmp/coreutils_long_absolute");

    {
        char argv_path[PATH_MAX];

        snprintf(argv_path, sizeof argv_path, "/tmp/coreutils_long_argv");

        if (mkdir(argv_path, 0777) != 0)
            return fail("long argument path root");

        while (strlen(argv_path) < 300) {
            strcat(argv_path, "/");
            strcat(argv_path, relative_component);
        }

        char* mkdir_long[] = {"mkdir", "-p", argv_path, NULL};

        if (check("mkdir long argument", mkdir_long, NULL, 0, NULL, 0) != 0)
            return 1;

        if (!is_directory(argv_path))
            return fail("long argument mkdir result");

        remove_long_tree(argv_path, "/tmp/coreutils_long_argv");
    }

    {
        char too_long[PATH_MAX + 32];

        memset(too_long, 'x', sizeof too_long - 1);

        too_long[0]                   = '/';
        too_long[sizeof too_long - 1] = '\0';

        errno = 0;

        if (mkdir(too_long, 0777) != -1 || errno != ENAMETOOLONG)
            return fail("overlong mkdir errno");

        errno = 0;

        if (chdir(too_long) != -1 || errno != ENAMETOOLONG)
            return fail("overlong chdir errno");
    }

    if (chdir("/bin") != 0)
        return fail("long path restore cwd");

    return 0;
}

static int put_repeated(const char* path, size_t count, char value) {
    FILE* file = fopen(path, "w");
    if (file == NULL)
        return -1;

    for (size_t index = 0; index < count; ++index) {
        if (fputc(value, file) == EOF) {
            fclose(file);

            return -1;
        }
    }

    return fclose(file);
}

static int file_has_size(const char* path, long expected) {
    struct stat info;

    return stat(path, &info) == 0 && info.st_size == expected;
}

static int five_tools_checks(void) {
    /* A previous QEMU run may have stopped halfway through this section. */
    (void) unlink("/tmp/coreutils_dd_in");
    (void) unlink("/tmp/coreutils_dd_out");
    (void) unlink("/tmp/coreutils_dd_seek");
    (void) unlink("/tmp/coreutils_dd_sync");
    (void) unlink("/tmp/coreutils_nohup_noexec");
    (void) unlink("/tmp/nohup.out");
    (void) unlink("/tmp/coreutils_du_tree/a");
    (void) unlink("/tmp/coreutils_du_tree/hard");
    (void) unlink("/tmp/coreutils_du_tree/sub/b");
    (void) rmdir("/tmp/coreutils_du_tree/sub");
    (void) rmdir("/tmp/coreutils_du_tree");
    (void) unlink("/tmp/coreutils_stat");
    (void) unlink("/tmp/coreutils_stat_link");

    if (mkdir("/tmp/coreutils_du_tree", 0777) != 0 ||
        mkdir("/tmp/coreutils_du_tree/sub", 0777) != 0 ||
        put_file("/tmp/coreutils_du_tree/a", "12345") != 0 ||
        put_file("/tmp/coreutils_du_tree/sub/b", "xyz") != 0 ||
        link("/tmp/coreutils_du_tree/a", "/tmp/coreutils_du_tree/hard") != 0 ||
        put_file("/tmp/coreutils_dd_in", "alpha\n") != 0 ||
        put_repeated("/tmp/coreutils_du_block", 1024, 'z') != 0 ||
        put_file("/tmp/coreutils_nohup_noexec", "not an executable\n") != 0 ||
        chmod("/tmp/coreutils_nohup_noexec", 0644) != 0 ||
        put_file("/tmp/coreutils_stat", "hello\n") != 0 ||
        chmod("/tmp/coreutils_stat", 0640) != 0 ||
        symlink("/tmp/coreutils_stat", "/tmp/coreutils_stat_link") != 0)
        return fail("five tools fixture setup");

    char* dd_copy[]  = {"dd",
                        "if=/tmp/coreutils_dd_in",
                        "of=/tmp/coreutils_dd_out",
                        "bs=6",
                        "count=1",
                        "status=none",
                        NULL};
    char* dd_short[] = {"dd", "if=/tmp/coreutils_dd_in", "bs=4", "count=1", "status=none",
                        NULL};
    char* dd_skip[]  = {"dd", "if=/tmp/coreutils_dd_in", "bs=2", "skip=1", "status=none",
                        NULL};
    char* dd_sync[]  = {"dd",
                        "if=/tmp/coreutils_dd_in",
                        "of=/tmp/coreutils_dd_sync",
                        "bs=8",
                        "conv=sync",
                        "status=none",
                        NULL};
    char* dd_seek[]  = {"dd",
                        "if=/tmp/coreutils_dd_in",
                        "of=/tmp/coreutils_dd_seek",
                        "bs=2",
                        "seek=2",
                        "conv=notrunc",
                        "status=none",
                        NULL};
    char* dd_fsync[] = {"dd",
                        "if=/tmp/coreutils_dd_in",
                        "of=/tmp/coreutils_dd_out",
                        "conv=fsync",
                        "status=none",
                        NULL};
    char* dd_missing[] = {"dd", "if=/tmp/coreutils_missing", "of=/tmp/coreutils_dd_out",
                          "status=none", NULL};
    char* dd_bad[]     = {"dd", "nonsense", NULL};
    char* du_tree[]    = {"du", "-sb", "/tmp/coreutils_du_tree", NULL};
    char* du_file[]    = {"du", "-b", "/tmp/coreutils_du_tree/a", NULL};
    char* du_human[]   = {"du", "-h", "--apparent-size", "/tmp/coreutils_du_block", NULL};
    char* du_total[]   = {"du", "-c", "-bs", "/tmp/coreutils_du_tree", NULL};
    char* du_all[]     = {"du", "-ab", "/tmp/coreutils_du_tree", NULL};
    char* du_default[] = {"du", "/tmp/coreutils_du_tree/a", NULL};
    char* du_missing[] = {"du", "/tmp/coreutils_missing", NULL};
    char* df_posix[]   = {"df", "-P", "/", NULL};
    char* df_human[]   = {"df", "-h", "/", NULL};
    char* df_default[] = {"df", "/", NULL};
    char* df_k[]       = {"df", "-k", "/", NULL};
    char* df_missing[] = {"df", "/tmp/coreutils_missing", NULL};
    char* stat_fields[]   = {"stat", "-c", "%n %s %F %a %A %h", "/tmp/coreutils_stat",
                             NULL};
    char* stat_names[]    = {"stat", "-c", "%U %G", "/tmp/coreutils_stat", NULL};
    char* stat_terse[]    = {"stat", "-t", "/tmp/coreutils_stat", NULL};
    char* stat_verbose[]  = {"stat", "/tmp/coreutils_stat", NULL};
    char* stat_link[]     = {"stat", "-c", "%F", "/tmp/coreutils_stat_link", NULL};
    char* stat_follow[]   = {"stat", "-L", "-c", "%F", "/tmp/coreutils_stat_link", NULL};
    char* stat_printf[]   = {"stat", "--printf", "a\\tb\\n", "/tmp/coreutils_stat", NULL};
    char* stat_missing[]  = {"stat", "/tmp/coreutils_missing", NULL};
    char* nohup_true[]    = {"nohup", "true", NULL};
    char* nohup_echo[]    = {"nohup", "echo", "hi", NULL};
    char* nohup_missing[] = {"nohup", "/no/such/command", NULL};
    char* nohup_noexec[]  = {"nohup", "/tmp/coreutils_nohup_noexec", NULL};
    char* nohup_none[]    = {"nohup", NULL};
    char* nohup_tty[]     = {"nohup", "echo", "tty", NULL};
    char* nohup_env[]     = {"PATH=/bin", NULL};

    if (check("dd copy", dd_copy, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_dd_out", "alpha\n"))
        return fail("dd copy output");

    if (check("dd short block", dd_short, NULL, 0, "alph", 1))
        return 1;

    if (check("dd skip", dd_skip, NULL, 0, "pha\n", 1))
        return 1;

    if (check("dd conv=sync", dd_sync, NULL, 0, NULL, 0) ||
        !file_has_size("/tmp/coreutils_dd_sync", 8))
        return fail("dd conv=sync output");

    if (put_file("/tmp/coreutils_dd_seek", "ABCDEFGH") != 0)
        return fail("dd seek fixture");

    if (check("dd seek notrunc", dd_seek, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_dd_seek", "ABCDalpha\n"))
        return fail("dd seek output");

    if (check("dd conv=fsync", dd_fsync, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_dd_out", "alpha\n"))
        return fail("dd conv=fsync output");

    if (check("dd missing input", dd_missing, NULL, 1, NULL, 0) ||
        check("dd bad operand", dd_bad, NULL, 1, NULL, 0))
        return 1;

    if (check("du apparent summary", du_tree, NULL, 0, "8\t/tmp/coreutils_du_tree\n", 1))
        return 1;

    if (check("du apparent file", du_file, NULL, 0, "5\t/tmp/coreutils_du_tree/a\n", 1))
        return 1;

    if (check("du human", du_human, NULL, 0, "1.0K\t/tmp/coreutils_du_block\n", 1))
        return 1;

    if (check("du grand total", du_total, NULL, 0,
              "8\t/tmp/coreutils_du_tree\n8\ttotal\n", 1))
        return 1;

    if (check("du all", du_all, NULL, 0, "/tmp/coreutils_du_tree/sub/b", 0))
        return 1;

    if (check("du default blocks", du_default, NULL, 0, NULL, 0) ||
        check("du missing", du_missing, NULL, 1, NULL, 0))
        return 1;

    if (check("df POSIX", df_posix, NULL, 0,
              "Filesystem     1024-blocks    Used Available Capacity Mounted on\n"
              "/                  4194304 2097152   2097152      50% /\n",
              1))
        return 1;

    if (check("df human", df_human, NULL, 0,
              "Filesystem      Size  Used Avail Use% Mounted on\n"
              "/               4.0G  2.0G  2.0G  50% /\n",
              1))
        return 1;

    if (check("df default", df_default, NULL, 0,
              "Filesystem     1K-blocks    Used Available Use% Mounted on\n"
              "/                4194304 2097152   2097152  50% /\n",
              1))
        return 1;

    if (check("df -k", df_k, NULL, 0,
              "Filesystem     1K-blocks    Used Available Use% Mounted on\n"
              "/                4194304 2097152   2097152  50% /\n",
              1) ||
        check("df missing", df_missing, NULL, 1, NULL, 0))
        return 1;

    if (check("stat format", stat_fields, NULL, 0,
              "/tmp/coreutils_stat 6 regular file 640 -rw-r----- 1\n", 1))
        return 1;

    if (check("stat names", stat_names, NULL, 0, "root root\n", 1))
        return 1;

    if (check("stat terse", stat_terse, NULL, 0, "/tmp/coreutils_stat 6 ", 0))
        return 1;

    if (check("stat verbose file", stat_verbose, NULL, 0, "  File: /tmp/coreutils_stat\n",
              0) ||
        check("stat verbose type", stat_verbose, NULL, 0, "regular file", 0))
        return 1;

    if (check("stat link", stat_link, NULL, 0, "symbolic link\n", 1) ||
        check("stat follow", stat_follow, NULL, 0, "regular file\n", 1))
        return 1;

    if (check("stat printf", stat_printf, NULL, 0, "a\tb\n", 1) ||
        check("stat missing", stat_missing, NULL, 1, NULL, 0))
        return 1;

    if (check("nohup true", nohup_true, NULL, 0, "", 1) ||
        check("nohup echo", nohup_echo, NULL, 0, "hi\n", 1))
        return 1;

    if (check("nohup missing command", nohup_missing, NULL, 127,
              "nohup: failed to run command '/no/such/command': No such file or "
              "directory\n",
              1) ||
        check("nohup non-executable", nohup_noexec, NULL, 126,
              "nohup: failed to run command '/tmp/coreutils_nohup_noexec': "
              "Permission denied\n",
              1) ||
        check("nohup no operand", nohup_none, NULL, 125, NULL, 0))
        return 1;

    /* With a terminal on standard output, nohup appends to nohup.out instead. */
    if (chdir("/tmp") != 0)
        return fail("nohup chdir");

    if (check_pty("nohup tty", nohup_tty, nohup_env, 80, ""))
        return 1;

    if (chdir("/bin") != 0)
        return fail("nohup chdir back");

    if (!file_equals("/tmp/nohup.out", "tty\n"))
        return fail("nohup tty output");

    (void) unlink("/tmp/nohup.out");
    (void) unlink("/tmp/coreutils_dd_in");
    (void) unlink("/tmp/coreutils_dd_out");
    (void) unlink("/tmp/coreutils_dd_seek");
    (void) unlink("/tmp/coreutils_dd_sync");
    (void) unlink("/tmp/coreutils_nohup_noexec");

    return 0;
}

static int size_is(const char* path, long long expected) {
    struct stat info;

    return stat(path, &info) == 0 && (long long) info.st_size == expected;
}

static int batch_a_checks(void) {
    char* sleep_zero[]       = {"sleep", "0", NULL};
    char* sleep_fraction[]   = {"sleep", "0.01", NULL};
    char* sleep_sum[]        = {"sleep", "0.01", "0.01", NULL};
    char* sleep_invalid[]    = {"sleep", "invalid", NULL};
    char* timeout_true[]     = {"timeout", "5", "true", NULL};
    char* timeout_expire[]   = {"timeout", "1", "sleep", "30", NULL};
    char* timeout_preserve[] = {"timeout", "--preserve-status", "1", "sleep", "30", NULL};
    char* timeout_missing[]  = {"timeout", "5", "/no/such/command", NULL};
    char* timeout_none[]     = {"timeout", NULL};
    char* yes_help[]         = {"yes", "--help", NULL};
    char* yes_bounded[]      = {"timeout", "0.05", "yes", "hello", NULL};
    char* tty_file[]         = {"tty", NULL};
    char* tty_silent[]       = {"tty", "-s", NULL};
    char* mktemp_file[]      = {"mktemp", "/tmp/coreutils_mktemp.XXXXXX", NULL};
    char* mktemp_dir[]       = {"mktemp", "-d", "/tmp/coreutils_mktemp_dir.XXXXXX", NULL};
    char* mktemp_dry[]       = {"mktemp", "-u", "/tmp/coreutils_mktemp_dry.XXXXXX", NULL};
    char* mktemp_bad[]       = {"mktemp", "/tmp/coreutils_mktemp_bad", NULL};
    char* truncate_grow[]    = {"truncate", "-s", "10", "/tmp/coreutils_truncate", NULL};
    char* truncate_shrink[]  = {"truncate", "-s", "-2", "/tmp/coreutils_truncate", NULL};
    char* truncate_more[]    = {"truncate", "-s", "+5", "/tmp/coreutils_truncate", NULL};
    char* truncate_reference[] = {"truncate", "-r", "/tmp/coreutils_truncate",
                                  "/tmp/coreutils_truncate_ref", NULL};
    char* truncate_create[]    = {"truncate", "-s", "3", "/tmp/coreutils_truncate_new",
                                  NULL};
    char* truncate_no_create[] = {
        "truncate", "-c", "-s", "0", "/tmp/coreutils_truncate_missing", NULL};
    char* truncate_no_size[]  = {"truncate", "/tmp/coreutils_truncate", NULL};
    char* truncate_bad_size[] = {"truncate", "-s", "1Q", "/tmp/coreutils_truncate", NULL};
    char* printenv_all[]      = {"printenv", NULL};
    char* printenv_one[]      = {"printenv", "B", NULL};
    char* printenv_missing[]  = {"printenv", "A", "C", "B", NULL};
    char* factor_12[]         = {"factor", "12", NULL};
    char* factor_prime[]      = {"factor", "97", NULL};
    char* factor_one[]        = {"factor", "1", NULL};
    char* factor_stdin[]      = {"factor", NULL};
    char* factor_invalid[]    = {"factor", "abc", NULL};
    char* factor_semiprime[]  = {"factor", "1000036000099", NULL};
    char* who_heading[]       = {"who", "-H", NULL};
    char* who_count[]         = {"who", "-q", NULL};
    char* who_default[]       = {"who", NULL};
    char* who_am_i[]          = {"who", "am", "i", NULL};
    char* who_bad[]           = {"who", "--bad", NULL};
    char* users_default[]     = {"users", NULL};

    char* printenv_environment[] = {"A=1", "B=2", NULL};

    if (put_file("/tmp/coreutils_truncate", "hello") != 0)
        return fail("truncate setup");

    if (check("sleep zero", sleep_zero, NULL, 0, NULL, 0) ||
        check("sleep fraction", sleep_fraction, NULL, 0, NULL, 0) ||
        check("sleep sum", sleep_sum, NULL, 0, NULL, 0) ||
        check("sleep invalid", sleep_invalid, NULL, 1, NULL, 0))
        return 1;

    if (check("timeout true", timeout_true, NULL, 0, NULL, 0) ||
        check("timeout expires", timeout_expire, NULL, 124, NULL, 0) ||
        check("timeout preserve status", timeout_preserve, NULL, 143, NULL, 0) ||
        check("timeout missing command", timeout_missing, NULL, 127, NULL, 0) ||
        check("timeout no operand", timeout_none, NULL, 125, NULL, 0))
        return 1;

    if (check("yes --help", yes_help, NULL, 0, "Usage: yes", 0) ||
        check("yes bounded", yes_bounded, NULL, 124, "", 0))
        return 1;

    if (check("tty not a tty", tty_file, "", 1, "not a tty\n", 1) ||
        check("tty silent", tty_silent, "", 1, NULL, 0))
        return 1;

    if (check("mktemp file", mktemp_file, NULL, 0, "/tmp/coreutils_mktemp.", 0) ||
        check("mktemp directory", mktemp_dir, NULL, 0, "/tmp/coreutils_mktemp_dir.", 0) ||
        check("mktemp dry run", mktemp_dry, NULL, 0, "/tmp/coreutils_mktemp_dry.", 0) ||
        check("mktemp too few X", mktemp_bad, NULL, 1, NULL, 0))
        return 1;

    if (check("truncate grow", truncate_grow, NULL, 0, NULL, 0) ||
        !size_is("/tmp/coreutils_truncate", 10))
        return fail("truncate grow size");

    if (check("truncate shrink", truncate_shrink, NULL, 0, NULL, 0) ||
        !size_is("/tmp/coreutils_truncate", 8))
        return fail("truncate shrink size");

    if (check("truncate grow relative", truncate_more, NULL, 0, NULL, 0) ||
        !size_is("/tmp/coreutils_truncate", 13))
        return fail("truncate relative size");

    if (check("truncate reference", truncate_reference, NULL, 0, NULL, 0) ||
        !size_is("/tmp/coreutils_truncate_ref", 13))
        return fail("truncate reference size");

    if (check("truncate create", truncate_create, NULL, 0, NULL, 0) ||
        !size_is("/tmp/coreutils_truncate_new", 3))
        return fail("truncate create size");

    if (check("truncate no-create", truncate_no_create, NULL, 0, NULL, 0) ||
        !is_absent("/tmp/coreutils_truncate_missing"))
        return fail("truncate no-create");

    if (check("truncate no size", truncate_no_size, NULL, 1, NULL, 0) ||
        check("truncate bad size", truncate_bad_size, NULL, 1, NULL, 0))
        return 1;

    if (check_env("printenv all", printenv_all, printenv_environment, 0, "A=1\nB=2\n",
                  1) ||
        check_env("printenv one", printenv_one, printenv_environment, 0, "2\n", 1) ||
        check_env("printenv missing", printenv_missing, printenv_environment, 1, "1\n2\n",
                  1))
        return 1;

    if (check("factor 12", factor_12, NULL, 0, "12: 2 2 3\n", 1) ||
        check("factor prime", factor_prime, NULL, 0, "97: 97\n", 1) ||
        check("factor one", factor_one, NULL, 0, "1:\n", 1) ||
        check("factor stdin", factor_stdin, "12 15\n", 0, "12: 2 2 3\n15: 3 5\n", 1) ||
        check("factor invalid", factor_invalid, NULL, 1, NULL, 0) ||
        check("factor semiprime", factor_semiprime, NULL, 0,
              "1000036000099: 1000003 1000033\n", 1))
        return 1;

    if (check("who heading", who_heading, NULL, 0, "USER", 0) ||
        check("who count", who_count, NULL, 0, "# users=", 0) ||
        check("who default", who_default, NULL, 0, "", 0) ||
        check("who am i", who_am_i, NULL, 0, "", 0) ||
        check("who bad option", who_bad, NULL, 1, NULL, 0) ||
        check("users", users_default, NULL, 0, "", 0))
        return 1;

    return 0;
}

/* od, split, uniq, tac, nl, paste, comm, join, expand, unexpand, fold, fmt,
 * shuf and expr (the batch-b additions). */
static int batch_b_checks(void) {
    char* od_default[]    = {"od", NULL};
    char* od_chars[]      = {"od", "-c", NULL};
    char* od_hex[]        = {"od", "-An", "-t", "x1", NULL};
    char* od_limit[]      = {"od", "-N", "2", NULL};
    char* tac_default[]   = {"tac", NULL};
    char* tac_separator[] = {"tac", "-s", "X", NULL};
    char* tac_before[]    = {"tac", "-b", NULL};
    char* uniq_default[]  = {"uniq", NULL};
    char* uniq_count[]    = {"uniq", "-c", NULL};
    char* uniq_repeated[] = {"uniq", "-d", NULL};
    char* uniq_unique[]   = {"uniq", "-u", NULL};
    char* uniq_fold[]     = {"uniq", "-i", NULL};
    char* uniq_fields[]   = {"uniq", "-f", "1", NULL};
    char* uniq_chars[]    = {"uniq", "-w", "1", NULL};
    char* nl_default[]    = {"nl", NULL};
    char* nl_all[]        = {"nl", "-ba", NULL};
    char* nl_format[]     = {"nl", "-w", "3", "-n", "rz", "-s", ": ", NULL};
    char* nl_join[]       = {"nl", "-l", "2", "-ba", NULL};
    char* paste_files[]   = {"paste", "/tmp/coreutils_paste_1", "/tmp/coreutils_paste_2",
                             NULL};
    char* paste_serial[]  = {"paste", "-s", "/tmp/coreutils_paste_1",
                             "/tmp/coreutils_paste_2", NULL};
    char* paste_delimiters[] = {
        "paste", "-d", ":-", "/tmp/coreutils_paste_1", "/tmp/coreutils_paste_2", NULL};
    char* paste_stdin[]    = {"paste", NULL};
    char* comm_default[]   = {"comm", "/tmp/coreutils_comm_1", "/tmp/coreutils_comm_2",
                              NULL};
    char* comm_only_both[] = {"comm", "-12", "/tmp/coreutils_comm_1",
                              "/tmp/coreutils_comm_2", NULL};
    char* comm_no_first[]  = {"comm", "-13", "/tmp/coreutils_comm_1",
                              "/tmp/coreutils_comm_2", NULL};
    char* comm_no_second[] = {"comm", "-23", "/tmp/coreutils_comm_1",
                              "/tmp/coreutils_comm_2", NULL};
    char* comm_delimiter[] = {"comm", "--output-delimiter=:", "/tmp/coreutils_comm_1",
                              "/tmp/coreutils_comm_2", NULL};
    char* join_default[]   = {"join", "/tmp/coreutils_join_1", "/tmp/coreutils_join_2",
                              NULL};
    char* join_first[] = {"join", "-a1", "/tmp/coreutils_join_1", "/tmp/coreutils_join_2",
                          NULL};
    char* join_both[]  = {
        "join", "-a1", "-a2", "/tmp/coreutils_join_1", "/tmp/coreutils_join_2", NULL};
    char* join_unpaired[] = {"join", "-v1", "/tmp/coreutils_join_1",
                             "/tmp/coreutils_join_2", NULL};
    char* join_output[]   = {
        "join", "-o", "0,1.2,2.2", "/tmp/coreutils_join_1", "/tmp/coreutils_join_2",
        NULL};
    char* join_colon[]       = {"join", "-t:", "/tmp/coreutils_join_colon_1",
                                "/tmp/coreutils_join_colon_2", NULL};
    char* join_colon_all[]   = {"join",
                                "-t:",
                                "-a1",
                                "-a2",
                                "/tmp/coreutils_join_colon_1",
                                "/tmp/coreutils_join_colon_2",
                                NULL};
    char* expand_default[]   = {"expand", NULL};
    char* expand_tabs[]      = {"expand", "-t", "4", NULL};
    char* expand_initial[]   = {"expand", "-i", NULL};
    char* expand_stops[]     = {"expand", "-t", "1,3", NULL};
    char* unexpand_default[] = {"unexpand", NULL};
    char* unexpand_all[]     = {"unexpand", "-a", NULL};
    char* unexpand_tabs[]    = {"unexpand", "-t", "4", NULL};
    char* fold_width[]       = {"fold", "-w", "4", NULL};
    char* fold_spaces[]      = {"fold", "-s", "-w", "5", NULL};
    char* fold_tab[]         = {"fold", "-w", "3", NULL};
    char* fmt_width[]        = {"fmt", "-w", "12", NULL};
    char* fmt_uniform[]      = {"fmt", "-u", NULL};
    char* fmt_split[]        = {"fmt", "-s", "-w", "10", NULL};
    char* shuf_echo[]        = {"shuf", "-e", "only", NULL};
    char* shuf_range[]       = {"shuf", "-i", "5-5", NULL};
    char* shuf_none[]        = {"shuf", "-n", "0", "-e", "a", "b", NULL};
    char* expr_add[]         = {"expr", "1", "+", "2", NULL};
    char* expr_divide[]      = {"expr", "7", "/", "2", NULL};
    char* expr_match[]       = {"expr", "abc", ":", "a.c", NULL};
    char* expr_group[]       = {"expr", "abc", ":", "a\\(b\\)c", NULL};
    char* expr_length[]      = {"expr", "length", "abcde", NULL};
    char* expr_substr[]      = {"expr", "substr", "abcde", "2", "3", NULL};
    char* expr_index[]       = {"expr", "index", "abcde", "dx", NULL};
    char* expr_numeric[]     = {"expr", "1", "=", "01", NULL};
    char* expr_no_match[]    = {"expr", "abc", ":", "z", NULL};
    char* expr_zero[]        = {"expr", "0", NULL};
    char* expr_non_integer[] = {"expr", "a", "+", "1", NULL};
    char* expr_zero_divide[] = {"expr", "1", "/", "0", NULL};
    char* split_lines[]      = {
        "split", "-l", "1", "/tmp/coreutils_split_input", "/tmp/coreutils_split_l_",
        NULL};
    char* split_bytes[] = {
        "split", "-b", "2", "/tmp/coreutils_split_bytes", "/tmp/coreutils_split_b_",
        NULL};
    char* split_chunks[] = {
        "split", "-n", "3", "/tmp/coreutils_split_input", "/tmp/coreutils_split_n_",
        NULL};
    char* split_numeric[] = {"split",
                             "-d",
                             "-a",
                             "2",
                             "-l",
                             "1",
                             "/tmp/coreutils_split_input",
                             "/tmp/coreutils_split_d_",
                             NULL};
    char* split_suffix[]  = {"split",
                             "-l",
                             "1",
                             "--additional-suffix=.txt",
                             "/tmp/coreutils_split_input",
                             "/tmp/coreutils_split_s_",
                             NULL};
    char* split_default[] = {"split", "/tmp/coreutils_split_input",
                             "/tmp/coreutils_split_a_", NULL};

    if (put_file("/tmp/coreutils_split_input", "a\nb\nc\n") != 0 ||
        put_file("/tmp/coreutils_split_bytes", "abcdef") != 0 ||
        put_file("/tmp/coreutils_paste_1", "1\n2\n3\n") != 0 ||
        put_file("/tmp/coreutils_paste_2", "x\ny\n") != 0 ||
        put_file("/tmp/coreutils_comm_1", "a\nc\ne\n") != 0 ||
        put_file("/tmp/coreutils_comm_2", "b\nc\nd\n") != 0 ||
        put_file("/tmp/coreutils_join_1", "a 1\nb 2\nc 3\n") != 0 ||
        put_file("/tmp/coreutils_join_2", "a x\nc y\nd z\n") != 0 ||
        put_file("/tmp/coreutils_join_colon_1", "a:1\nb:2\n") != 0 ||
        put_file("/tmp/coreutils_join_colon_2", "a:x\nc:y\n") != 0)
        return fail("batch b fixture setup");

    int status =
        check("od default", od_default, "abc\n", 0, "0000000 061141 005143\n0000004\n",
              1) ||
        check("od -c", od_chars, "abc\n", 0, "0000000   a   b   c  \\n\n0000004\n", 1) ||
        check("od -An -t x1", od_hex, "abc\n", 0, " 61 62 63 0a\n", 1) ||
        check("od -N", od_limit, "abc\n", 0, "0000000 061141\n0000002\n", 1) ||
        check("tac", tac_default, "a\nb\nc\n", 0, "c\nb\na\n", 1) ||
        check("tac -s", tac_separator, "aXbXc", 0, "cbXaX", 1) ||
        check("tac -b", tac_before, "a\nb\nc\n", 0, "\n\nc\nba", 1) ||
        check("uniq", uniq_default, "a\na\nb\nc\nc\n", 0, "a\nb\nc\n", 1) ||
        check("uniq -c", uniq_count, "a\na\nb\nc\nc\n", 0,
              "      2 a\n      1 b\n      2 c\n", 1) ||
        check("uniq -d", uniq_repeated, "a\na\nb\nc\nc\n", 0, "a\nc\n", 1) ||
        check("uniq -u", uniq_unique, "a\na\nb\nc\nc\n", 0, "b\n", 1) ||
        check("uniq -i", uniq_fold, "A\na\nb\n", 0, "A\nb\n", 1) ||
        check("uniq -f", uniq_fields, "x a\ny a\nz b\n", 0, "x a\nz b\n", 1) ||
        check("uniq -w", uniq_chars, "ab\nac\n", 0, "ab\n", 1) ||
        check("nl default", nl_default, "a\n\nb\n", 0, "     1\ta\n       \n     2\tb\n",
              1) ||
        check("nl -ba", nl_all, "a\n\nb\n", 0, "     1\ta\n     2\t\n     3\tb\n", 1) ||
        check("nl format", nl_format, "a\nb\n", 0, "001: a\n002: b\n", 1) ||
        check("nl -l", nl_join, "a\n\nb\n", 0, "     1\ta\n       \n     2\tb\n", 1) ||
        check("paste files", paste_files, NULL, 0, "1\tx\n2\ty\n3\t\n", 1) ||
        check("paste -s", paste_serial, NULL, 0, "1\t2\t3\nx\ty\n", 1) ||
        check("paste -d", paste_delimiters, NULL, 0, "1:x\n2:y\n3:\n", 1) ||
        check("paste stdin", paste_stdin, "a\nb\n", 0, "a\nb\n", 1) ||
        check("comm", comm_default, NULL, 0, "a\n\tb\n\t\tc\n\td\ne\n", 1) ||
        check("comm -12", comm_only_both, NULL, 0, "c\n", 1) ||
        check("comm -13", comm_no_first, NULL, 0, "b\nd\n", 1) ||
        check("comm -23", comm_no_second, NULL, 0, "a\ne\n", 1) ||
        check("comm delimiter", comm_delimiter, NULL, 0, "a\n:b\n::c\n:d\ne\n", 1) ||
        check("join", join_default, NULL, 0, "a 1 x\nc 3 y\n", 1) ||
        check("join -a1", join_first, NULL, 0, "a 1 x\nb 2\nc 3 y\n", 1) ||
        check("join -a1 -a2", join_both, NULL, 0, "a 1 x\nb 2\nc 3 y\nd z\n", 1) ||
        check("join -v1", join_unpaired, NULL, 0, "b 2\n", 1) ||
        check("join -o", join_output, NULL, 0, "a 1 x\nc 3 y\n", 1) ||
        check("join -t:", join_colon, NULL, 0, "a:1:x\n", 1) ||
        check("join -t: all", join_colon_all, NULL, 0, "a:1:x\nb:2\nc:y\n", 1) ||
        check("expand", expand_default, "a\tb\n", 0, "a       b\n", 1) ||
        check("expand -t", expand_tabs, "a\tb\n", 0, "a   b\n", 1) ||
        check("expand -i", expand_initial, "a\tb\n", 0, "a\tb\n", 1) ||
        check("expand stops", expand_stops, "ab\tc\n", 0, "ab c\n", 1) ||
        check("unexpand", unexpand_default, "        x\n", 0, "\tx\n", 1) ||
        check("unexpand a", unexpand_all, "a        b\n", 0, "a\t b\n", 1) ||
        check("unexpand -t", unexpand_tabs, "    x\n", 0, "\tx\n", 1) ||
        check("fold -w", fold_width, "abcdefghij\n", 0, "abcd\nefgh\nij\n", 1) ||
        check("fold -s", fold_spaces, "aa bb cc\n", 0, "aa \nbb cc\n", 1) ||
        check("fold tab", fold_tab, "a\tb\n", 0, "a\n\t\nb\n", 1) ||
        check("fmt -w", fmt_width, "aaa bbb ccc ddd eee\n", 0, "aaa bbb ccc\nddd eee\n",
              1) ||
        check("fmt -u", fmt_uniform, "a  b   c\n", 0, "a b c\n", 1) ||
        check("fmt -s", fmt_split, "aaa bbb ccc ddd eee fff ggg hhh\n", 0,
              "aaa bbb\nccc ddd\neee fff\nggg hhh\n", 1) ||
        check("shuf -e", shuf_echo, NULL, 0, "only\n", 1) ||
        check("shuf -i", shuf_range, NULL, 0, "5\n", 1) ||
        check("shuf -n 0", shuf_none, NULL, 0, "", 1) ||
        check("expr +", expr_add, NULL, 0, "3\n", 1) ||
        check("expr /", expr_divide, NULL, 0, "3\n", 1) ||
        check("expr :", expr_match, NULL, 0, "3\n", 1) ||
        check("expr : group", expr_group, NULL, 0, "b\n", 1) ||
        check("expr length", expr_length, NULL, 0, "5\n", 1) ||
        check("expr substr", expr_substr, NULL, 0, "bcd\n", 1) ||
        check("expr index", expr_index, NULL, 0, "4\n", 1) ||
        check("expr numeric =", expr_numeric, NULL, 0, "1\n", 1) ||
        check("expr no match", expr_no_match, NULL, 1, "0\n", 1) ||
        check("expr zero", expr_zero, NULL, 1, "0\n", 1) ||
        check("expr non-integer", expr_non_integer, NULL, 2, NULL, 0) ||
        check("expr zero divide", expr_zero_divide, NULL, 2, NULL, 0) ||
        check("split -l", split_lines, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_split_l_aa", "a\n") ||
        !file_equals("/tmp/coreutils_split_l_ab", "b\n") ||
        !file_equals("/tmp/coreutils_split_l_ac", "c\n") ||
        is_file("/tmp/coreutils_split_l_ad") ||
        check("split -b", split_bytes, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_split_b_aa", "ab") ||
        !file_equals("/tmp/coreutils_split_b_ab", "cd") ||
        !file_equals("/tmp/coreutils_split_b_ac", "ef") ||
        check("split -n", split_chunks, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_split_n_aa", "a\n") ||
        !file_equals("/tmp/coreutils_split_n_ab", "b\n") ||
        !file_equals("/tmp/coreutils_split_n_ac", "c\n") ||
        check("split -d", split_numeric, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_split_d_00", "a\n") ||
        !file_equals("/tmp/coreutils_split_d_01", "b\n") ||
        !file_equals("/tmp/coreutils_split_d_02", "c\n") ||
        check("split suffix", split_suffix, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_split_s_aa.txt", "a\n") ||
        !file_equals("/tmp/coreutils_split_s_ab.txt", "b\n") ||
        !file_equals("/tmp/coreutils_split_s_ac.txt", "c\n") ||
        check("split default", split_default, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_split_a_aa", "a\nb\nc\n") ||
        is_file("/tmp/coreutils_split_a_ab");

    static const char* const scratch[] = {
        "/tmp/coreutils_split_input",    "/tmp/coreutils_split_bytes",
        "/tmp/coreutils_split_l_aa",     "/tmp/coreutils_split_l_ab",
        "/tmp/coreutils_split_l_ac",     "/tmp/coreutils_split_l_ad",
        "/tmp/coreutils_split_b_aa",     "/tmp/coreutils_split_b_ab",
        "/tmp/coreutils_split_b_ac",     "/tmp/coreutils_split_n_aa",
        "/tmp/coreutils_split_n_ab",     "/tmp/coreutils_split_n_ac",
        "/tmp/coreutils_split_d_00",     "/tmp/coreutils_split_d_01",
        "/tmp/coreutils_split_d_02",     "/tmp/coreutils_split_s_aa.txt",
        "/tmp/coreutils_split_s_ab.txt", "/tmp/coreutils_split_s_ac.txt",
        "/tmp/coreutils_split_a_aa",     "/tmp/coreutils_split_a_ab",
        "/tmp/coreutils_paste_1",        "/tmp/coreutils_paste_2",
        "/tmp/coreutils_comm_1",         "/tmp/coreutils_comm_2",
        "/tmp/coreutils_join_1",         "/tmp/coreutils_join_2",
        "/tmp/coreutils_join_colon_1",   "/tmp/coreutils_join_colon_2",
    };

    for (size_t index = 0; index < sizeof scratch / sizeof scratch[0]; ++index) {
        (void) unlink(scratch[index]);
    }

    return status;
}

static int install_realpath_checks(void) {
    char* realpath_existing[] = {"realpath", "/tmp/coreutils_realpath/exist", NULL};
    char* realpath_relative[] = {"realpath", "--relative-to=/tmp",
                                 "/tmp/coreutils_realpath/exist", NULL};
    char* realpath_missing[]  = {"realpath", "/tmp/coreutils_realpath/missing", NULL};
    char* realpath_missing_child[] = {"realpath", "/tmp/coreutils_realpath/missing/child",
                                      NULL};
    char* realpath_strip[]    = {"realpath", "-s", "/tmp/coreutils_realpath/link/../link",
                                 NULL};
    char* install_file[]      = {"install",
                                 "-m",
                                 "0640",
                                 "/tmp/coreutils_realpath/source",
                                 "/tmp/coreutils_realpath/installed",
                                 NULL};
    char* install_directory[] = {
        "install", "-d", "-m", "0700", "/tmp/coreutils_realpath/tree/a/b", NULL};
    char* install_leading[] = {"install", "-D", "/tmp/coreutils_realpath/source",
                               "/tmp/coreutils_realpath/leading/x/y", NULL};

    (void) unlink("/tmp/coreutils_realpath/installed");
    (void) unlink("/tmp/coreutils_realpath/link");
    (void) rmdir("/tmp/coreutils_realpath/exist");

    if ((mkdir("/tmp/coreutils_realpath", 0777) != 0 && errno != EEXIST) ||
        (mkdir("/tmp/coreutils_realpath/exist", 0777) != 0 && errno != EEXIST) ||
        symlink("exist", "/tmp/coreutils_realpath/link") != 0 ||
        put_file("/tmp/coreutils_realpath/source", "payload\n") != 0)
        return fail("install/realpath fixtures");

    int status = 0;

    if (check("realpath existing", realpath_existing, NULL, 0,
              "/tmp/coreutils_realpath/exist\n", 1) != 0 ||
        check("realpath relative", realpath_relative, NULL, 0,
              "coreutils_realpath/exist\n", 1) != 0 ||
        check("realpath missing last", realpath_missing, NULL, 0,
              "/tmp/coreutils_realpath/missing\n", 1) != 0 ||
        check("realpath missing inner", realpath_missing_child, NULL, 1, NULL, 0) != 0 ||
        check("realpath strip", realpath_strip, NULL, 0, "/tmp/coreutils_realpath/link\n",
              1) != 0 ||
        check("install file", install_file, NULL, 0, NULL, 0) != 0 ||
        !has_mode("/tmp/coreutils_realpath/installed", 0640) ||
        !file_equals("/tmp/coreutils_realpath/installed", "payload\n") ||
        check("install -d", install_directory, NULL, 0, NULL, 0) != 0 ||
        !has_mode("/tmp/coreutils_realpath/tree/a/b", 0700) ||
        check("install -D", install_leading, NULL, 0, NULL, 0) != 0 ||
        !file_equals("/tmp/coreutils_realpath/leading/x/y", "payload\n"))
        status = 1;

    return status;
}

int main(void) {
    /* Mount policy belongs to the image, and this test binary is the image's
     * init: bring up /tmp before anything writes there.  An older kernel may
     * have mounted it already, so a failed mount is fine when a probe write
     * succeeds. */
    if (astia_mount("tmpfs", "/tmp", NULL) < 0) {
        int probe = open("/tmp/astia-probe", O_CREAT | O_WRONLY, 0600);
        if (probe < 0)
            return fail("mount /tmp");

        close(probe);
        unlink("/tmp/astia-probe");
    }

    if (!uname_expected_is_current())
        return fail("uname expected output stale");

    if (long_path_checks() != 0)
        return 1;

    if (credential_checks() != 0)
        return 1;

    if (account_checks() != 0)
        return 1;

    if (id_checks() != 0)
        return 1;

    if (install_realpath_checks() != 0)
        return 1;

    if (chdir("/bin") != 0)
        return fail("runner chdir");

    if (batch_b_checks() != 0)
        return 1;

    if (fork_cow_checks() != 0)
        return 1;

    char* cat_stdin[]          = {"cat", NULL};
    char* cat_stdin_dash[]     = {"cat", "-", NULL};
    char* cat_file_stdin[]     = {"cat", "/tmp/coreutils_a", "-", NULL};
    char* cat_files[]          = {"cat", "/tmp/coreutils_a", "/tmp/coreutils_b", NULL};
    char* cat_missing[]        = {"cat", "/tmp/coreutils_missing", NULL};
    char* cat_dash_file[]      = {"cat", "--", "-file", NULL};
    char* cat_dash_dash[]      = {"cat", "--", "--", NULL};
    char* cat_dash_help[]      = {"cat", "--", "--help", NULL};
    char* cat_dash_stdin[]     = {"cat", "--", "-", NULL};
    char* cat_dash_mix[]       = {"cat", "-", "--", "-", NULL};
    char* cat_dash_literal[]   = {"cat", "./-", NULL};
    char* cat_dash_only[]      = {"cat", "--", NULL};
    char* cat_dash_missing[]   = {"cat", "--", "-missing", "--", NULL};
    char* cat_number[]         = {"cat", "-n", "/tmp/coreutils_cat_blanks", NULL};
    char* cat_number_blank[]   = {"cat", "-b", "/tmp/coreutils_cat_blanks", NULL};
    char* cat_squeeze[]        = {"cat", "-s", "/tmp/coreutils_cat_blanks", NULL};
    char* cat_squeeze_number[] = {"cat", "-ns", "/tmp/coreutils_cat_blanks", NULL};
    char* cat_ends[]           = {"cat", "-E", "/tmp/coreutils_b", NULL};
    char* cat_show_all[]       = {"cat", "-A", "/tmp/coreutils_cat_controls", NULL};
    char* cat_tabs[]           = {"cat", "-T", "/tmp/coreutils_cat_controls", NULL};
    char* cat_nonprinting[]    = {"cat", "-v", "/tmp/coreutils_cat_controls", NULL};
    char* cat_number_files[]   = {"cat", "-n", "/tmp/coreutils_a", "/tmp/coreutils_b",
                                  NULL};
    char* head_lines[]         = {"head", "-n", "2", "/tmp/coreutils_lines", NULL};
    char* tail_lines[]         = {"tail", "-n", "1", "/tmp/coreutils_lines", NULL};
    char* tail_from[]          = {"tail", "-n", "+2", "/tmp/coreutils_lines", NULL};
    char* tail_bytes[]         = {"tail", "-c", "5", "/tmp/coreutils_lines", NULL};
    char* tail_files[]         = {
        "tail", "-q", "-n", "1", "/tmp/coreutils_a", "/tmp/coreutils_lines", NULL};
    char* head_bytes[]          = {"head", "-c", "4", "/tmp/coreutils_lines", NULL};
    char* head_elide_lines[]    = {"head", "-n", "-1", "/tmp/coreutils_lines", NULL};
    char* head_elide_bytes[]    = {"head", "-c", "-2", "/tmp/coreutils_lines", NULL};
    char* head_obsolete[]       = {"head", "-2", "/tmp/coreutils_lines", NULL};
    char* head_verbose[]        = {"head", "-v", "/tmp/coreutils_lines", NULL};
    char* head_bad[]            = {"head", "-n", NULL};
    char* head_bad_text[]       = {"head", "-n", "not-a-number", NULL};
    char* wc_files[]            = {"wc", "/tmp/coreutils_a", "/tmp/coreutils_b", NULL};
    char* wc_bad[]              = {"wc", "--bad", NULL};
    char* ls_dir[]              = {"ls", "/bin", NULL};
    char* ls_color_always[]     = {"ls", "--color=always", "/tmp/coreutils_ls_colorforce",
                                   NULL};
    char* ls_color_devices[]    = {"ls", "--color=always", "/dev", NULL};
    char* ls_bare[]             = {"ls", NULL};
    char* ls_reverse[]          = {"ls", "-r", "/tmp/coreutils_ls_col", NULL};
    char* ls_classify[]         = {"ls", "-F", "/tmp/coreutils_ls_classify", NULL};
    char* ls_directory_itself[] = {"ls", "-d", "/tmp/coreutils_ls_col", NULL};
    char* ls_time[]             = {"ls", "-t", "/tmp/coreutils_ls_time", NULL};
    char* ls_size[]             = {"ls", "-S", "/tmp/coreutils_ls_size", NULL};
    char* ls_recursive[]        = {"ls", "-R", "/tmp/coreutils_ls_recursive", NULL};
    char* ls_multi[]            = {"ls", "/bin", "/sbin", NULL};
    char* ls_two_dirs[] = {"ls", "/tmp/coreutils_ls_col", "/tmp/coreutils_ls_color",
                           NULL};
    char* ls_file_dir[] = {"ls", "/tmp/coreutils_a", "/tmp/coreutils_ls_empty", NULL};
    char* ls_bad[]      = {"ls", "--bad", NULL};
    char* pwd[]         = {"pwd", NULL};
    char* pwd_bad[]     = {"pwd", "extra", NULL};
    char* echo[]        = {"echo", "hello", "Astia", NULL};
    char* echo_n[]      = {"echo", "-n", "hello", NULL};
    char* echo_e[]      = {"echo", "-e", "a\\tb", NULL};
    char* echo_e_hex[]  = {"echo", "-e", "\\x41\\102", NULL};
    char* echo_ne[]     = {"echo", "-ne", "x\\ty", NULL};
    char* echo_e_stop[] = {"echo", "-e", "stop\\chere", NULL};
    char* echo_E[]      = {"echo", "-E", "a\\tb", NULL};
    char* echo_dash[]   = {"echo", "-", "x", NULL};
    char* echo_trailing_option[] = {"echo", "hi", "-n", NULL};
    char* env[]                  = {"env", NULL};
    char* env_bad[]              = {"env", "extra", NULL};
    char* env_sorted[]           = {"env", "-s", NULL};
    char* env_sorted_long[]      = {"env", "--sorted", NULL};
    char* env_assign[]           = {"env", "A=1", "B=2", "A=3", NULL};
    char* env_assign_sorted[]    = {"env", "-s", "A=1", "B=2", "A=3", NULL};
    char* env_invalid_name[]     = {"env", "=x", NULL};
    char* env_exec[]             = {"env", "PATH=/bin", "true", NULL};
    char* env_missing[]          = {"env", "/no/such/command", NULL};
    char* env_not_exec[]         = {"env", "/tmp/coreutils_env_noexec", NULL};
    char* env_false[]            = {"env", "PATH=/bin", "false", NULL};
    char* env_bad_option[]       = {"env", "--bad", NULL};
    char* env_empty[]            = {NULL};
    char* env_known[]            = {"Z=1", "A=2", "M=3", NULL};
    char* env_duplicates[]       = {"B=2", "A=1", "B=3", NULL};
    char* uname[]                = {"uname", NULL};
    char* uname_operating[]      = {"uname", "-o", NULL};
    char* uname_all[]            = {"uname", "-a", NULL};
    char* uname_bad[]            = {"uname", "--bad", NULL};

    char* uname_all_machine[]     = {"uname", "-a", "-m", NULL};
    char* uname_machine_all[]     = {"uname", "-m", "-a", NULL};
    char* uname_machine_sysname[] = {"uname", "-m", "-s", NULL};
    char* true_args[]             = {"true", "ignored", NULL};
    char* false_args[]            = {"false", "ignored", NULL};
    char* poweroff_bad[]          = {"poweroff", "--bad", NULL};
    char* reboot_bad[]            = {"reboot", "--bad", NULL};
    char* mkdir_one[]             = {"mkdir", "/tmp/coreutils_dir", NULL};
    char* mkdir_parents[]         = {"mkdir", "-p", "/tmp/coreutils_parent/child", NULL};
    char* mkdir_existing[]        = {"mkdir", "-p", "/tmp/coreutils_parent/child", NULL};
    char* mkdir_bad[]         = {"mkdir", "/tmp/coreutils_parent/missing/child", NULL};
    char* mkdir_file_parent[] = {"mkdir", "-p", "/tmp/coreutils_a/child", NULL};
    char* mkdir_mode[]        = {"mkdir", "-m", "700", "/tmp/coreutils_mkdir_mode", NULL};
    char* mkdir_symbolic[]    = {"mkdir", "-m",
                                 "u=rwx,g=rx,o=", "/tmp/coreutils_mkdir_symbolic", NULL};
    char* mkdir_verbose[]     = {"mkdir", "-pv", "/tmp/coreutils_mkdir_verbose/a", NULL};
    char* mkdir_parent_mode[] = {
        "mkdir", "-p", "-m", "700", "/tmp/coreutils_mkdir_parent/a", NULL};
    char* touch_create[]      = {"touch", "/tmp/coreutils_touch", NULL};
    char* touch_no_create[]   = {"touch", "-c", "/tmp/coreutils_touch_missing", NULL};
    char* touch_access_only[] = {"touch", "-a", "/tmp/coreutils_touch", NULL};
    char* touch_modify[]      = {"touch", "-m", "/tmp/coreutils_touch", NULL};
    char* touch_both[]        = {"touch", "-a", "-m", "/tmp/coreutils_touch", NULL};
    char* touch_date[]        = {"touch", "-d", "2020-01-02 03:04:05",
                                 "/tmp/coreutils_touch_date", NULL};
    char* touch_stamp[] = {"touch", "-t", "202001020304.05", "/tmp/coreutils_touch_stamp",
                           NULL};
    char* touch_reference[] = {"touch", "-r", "/tmp/coreutils_touch_date",
                               "/tmp/coreutils_touch_ref", NULL};
    char* cp_file[]         = {"cp", "/tmp/coreutils_a", "/tmp/coreutils_copy", NULL};
    char* cp_verbose[] = {"cp", "-v", "/tmp/coreutils_a", "/tmp/coreutils_cp_v_verbose",
                          NULL};
    char* cp_hard[] = {"cp", "-l", "/tmp/coreutils_a", "/tmp/coreutils_cp_l_hard", NULL};
    char* cp_symbolic[] = {"cp", "-s", "/tmp/coreutils_a", "/tmp/coreutils_cp_s_sym",
                           NULL};
    char* cp_preserve[] = {"cp", "-p", "/tmp/coreutils_mode_src",
                           "/tmp/coreutils_cp_p_preserve", NULL};
    char* cp_mode[] = {"cp", "/tmp/coreutils_mode_src", "/tmp/coreutils_mode_copy", NULL};
    char* cp_self[] = {"cp", "/tmp/coreutils_a", "/tmp/coreutils_a", NULL};
    char* cp_hardlink[]  = {"cp", "/tmp/coreutils_a", "/tmp/coreutils_cp_hard", NULL};
    char* cp_symlink[]   = {"cp", "/tmp/coreutils_a", "/tmp/coreutils_link", NULL};
    char* cp_directory[] = {"cp", "-r", "/tmp/coreutils_tree", "/tmp/coreutils_tree_copy",
                            NULL};
    char* cp_directory_bad[]  = {"cp", "/tmp/coreutils_tree", "/tmp/coreutils_tree_bad",
                                 NULL};
    char* cp_recursive_self[] = {"cp", "-r", "/tmp/coreutils_tree", "/tmp/coreutils_tree",
                                 NULL};
    char* cp_recursive_inside[] = {"cp", "-r", "/tmp/coreutils_tree",
                                   "/tmp/coreutils_tree/nested_copy", NULL};
    char* cp_stdin[]            = {"cp", "-", "/tmp/coreutils_from_stdin", NULL};
    char* cp_stdin_self[]       = {"cp", "-", "/tmp/coreutils_stdin", NULL};
    char* mv_file[]       = {"mv", "/tmp/coreutils_copy", "/tmp/coreutils_moved", NULL};
    char* mv_no_clobber[] = {"mv", "-n", "/tmp/coreutils_mv_no",
                             "/tmp/coreutils_mv_existing", NULL};
    char* mv_verbose[]    = {"mv", "-v", "/tmp/coreutils_mv_verbose",
                             "/tmp/coreutils_mv_verbose_dst", NULL};
    char* mv_target_dir[] = {"mv", "-t", "/tmp/coreutils_mv_target_dir",
                             "/tmp/coreutils_mv_into", NULL};
    char* mv_replace[]    = {"mv", "/tmp/coreutils_a", "/tmp/coreutils_moved", NULL};
    char* mv_missing[] = {"mv", "/tmp/coreutils_missing", "/tmp/coreutils_moved", NULL};
    char* rm_file[]    = {"rm", "/tmp/coreutils_moved", NULL};
    char* rm_missing[] = {"rm", "/tmp/coreutils_moved", NULL};
    char* rm_force[]   = {"rm", "-f", "/tmp/coreutils_moved", NULL};
    char* rm_force_empty[]       = {"rm", "-f", NULL};
    char* rm_dangling[]          = {"rm", "/tmp/coreutils_dangling", NULL};
    char* rm_recursive[]         = {"rm", "-r", "/tmp/coreutils_dir", NULL};
    char* rm_tree[]              = {"rm", "-r", "/tmp/coreutils_tree_copy", NULL};
    char* rm_tree_bad[]          = {"rm", "-r", "/tmp/coreutils_tree_copy", NULL};
    char* rm_verbose[]           = {"rm", "-v", "/tmp/coreutils_rm_verbose", NULL};
    char* rm_prompt_no[]         = {"rm", "-i", "/tmp/coreutils_rm_prompt", NULL};
    char* rm_prompt_yes[]        = {"rm", "-i", "/tmp/coreutils_rm_prompt", NULL};
    char* rm_empty_dir[]         = {"rm", "-d", "/tmp/coreutils_rm_empty", NULL};
    char* rm_full_dir[]          = {"rm", "-d", "/tmp/coreutils_rm_full", NULL};
    char* rm_once_no[]           = {"rm", "-rI", "/tmp/coreutils_rm_once", NULL};
    char* rm_once_yes[]          = {"rm", "-rI", "/tmp/coreutils_rm_once", NULL};
    char* chmod_octal[]          = {"chmod", "600", "/tmp/coreutils_mode", NULL};
    char* chmod_symbolic[]       = {"chmod", "u+x,g-w,o=rx", "/tmp/coreutils_mode", NULL};
    char* chmod_recursive[]      = {"chmod", "-R", "640", "/tmp/coreutils_tree", NULL};
    char* chmod_bad[]            = {"chmod", "not-a-mode", "/tmp/coreutils_mode", NULL};
    char* basename_path[]        = {"basename", "/usr/local/bin/astia", NULL};
    char* basename_multiple[]    = {"basename", "-a", "/a/b", "c/d", NULL};
    char* basename_suffix[]      = {"basename", "/usr/local/bin/astia.c", ".c", NULL};
    char* basename_root[]        = {"basename", "///", NULL};
    char* basename_same_suffix[] = {"basename", "name", "name", NULL};
    char* dirname_path[]         = {"dirname", "/usr/local/bin/astia", NULL};
    char* dirname_multiple[]     = {"dirname", "/a/b", "c/d", NULL};
    char* dirname_plain[]        = {"dirname", "astia", NULL};
    char* dirname_trailing[]     = {"dirname", "/usr/local/bin///", NULL};
    char* dirname_root[]         = {"dirname", "///", NULL};
    char* find_tree[]            = {"find", "/tmp/coreutils_tree", NULL};
    char* ls_tree[]              = {"ls", "/tmp/coreutils_tree", NULL};
    char* ls_col_dir[]           = {"ls", "/tmp/coreutils_ls_col", NULL};
    char* ls_color_dir[]         = {"ls", "/tmp/coreutils_ls_color", NULL};
    char* ls_wide_dir[]          = {"ls", "/tmp/coreutils_ls_wide", NULL};
    char* ls_empty_dir[]         = {"ls", "/tmp/coreutils_ls_empty", NULL};
    char* ls_plain_env[]         = {"PATH=/bin", NULL};
    char* ls_no_color_env[]      = {"PATH=/bin", "NO_COLOR=1", NULL};
    char* grep_match[]           = {"grep", "beta", NULL};
    char* grep_count[]           = {"grep", "-c", "beta", NULL};
    char* grep_files_with[]      = {"grep", "-l", "beta", "/tmp/coreutils_b", NULL};
    char* grep_files_without[]   = {"grep", "-L", "beta", "/tmp/coreutils_b", NULL};
    char* grep_fixed[]           = {"grep", "-F", "a.c", NULL};
    char* grep_multiple[] = {"grep", "-e", "one", "-e", "two", "/tmp/coreutils_lines",
                             NULL};
    char* grep_limited[]  = {"grep", "-m", "1", "-c", "e", NULL};
    char* grep_quiet[]    = {"grep", "-q", "beta", NULL};
    char* grep_silent[]   = {"grep", "-s", "pattern", "/tmp/coreutils_missing", NULL};
    char* grep_numbered[] = {"grep", "-n", "beta", NULL};
    char* grep_numbered_files[] = {
        "grep", "-n", "e", "/tmp/coreutils_b", "/tmp/coreutils_lines", NULL};
    char* grep_numbered_one[] = {"grep", "-n", "two", "/tmp/coreutils_lines", NULL};
    char* grep_forced_names[] = {"grep", "-Hn", "two", "/tmp/coreutils_lines", NULL};
    char* grep_hidden_names[] = {
        "grep", "-hn", "e", "/tmp/coreutils_b", "/tmp/coreutils_lines", NULL};
    char* grep_insensitive[]        = {"grep", "-i", "BETA", NULL};
    char* grep_empty_insensitive[]  = {"grep", "-i", "", NULL};
    char* grep_inverted[]           = {"grep", "-v", "beta", NULL};
    char* grep_none[]               = {"grep", "missing", NULL};
    char* grep_missing[]            = {"grep", "pattern", "/tmp/coreutils_missing", NULL};
    char* grep_missing_then_match[] = {"grep", "beta", "/tmp/coreutils_missing",
                                       "/tmp/coreutils_b", NULL};
    char* grep_match_then_missing[] = {"grep", "beta", "/tmp/coreutils_b",
                                       "/tmp/coreutils_missing", NULL};
    char* grep_files_match[]        = {"grep", "beta", "/tmp/coreutils_lines",
                                       "/tmp/coreutils_b", NULL};
    char* grep_files_no_match[]     = {"grep", "missing", "/tmp/coreutils_lines",
                                       "/tmp/coreutils_b", NULL};
    char* grep_dot[]                = {"grep", "a.c", NULL};
    char* grep_escaped_dot[]        = {"grep", "a\\.c", NULL};
    char* grep_star[]               = {"grep", "ab*c", NULL};
    char* grep_anchor_start[]       = {"grep", "^root", NULL};
    char* grep_anchor_end[]         = {"grep", "root$", NULL};
    char* grep_bracket[]            = {"grep", "[0-9]", NULL};
    char* grep_interval[]           = {"grep", "a\\{2\\}", NULL};
    char* grep_backref[]            = {"grep", "\\(ab\\)\\1", NULL};
    char* grep_empty_line[]         = {"grep", "^$", NULL};
    char* grep_invalid[]            = {"grep", "a\\", NULL};
    char* grep_insensitive_dot[]    = {"grep", "-i", "A.C", NULL};
    char* grep_help[]               = {"grep", "--help", NULL};
    char* sort_stdin[]              = {"sort", NULL};
    char* cut_fields[]              = {"cut", "-d", ":", "-f", "2", NULL};
    char* cut_open_end[]            = {"cut", "-d", ":", "-f", "2-", NULL};
    char* cut_open_start[]          = {"cut", "-d", ":", "-f", "-3", NULL};
    char* cut_closed_range[]        = {"cut", "-d", ":", "-f", "2-4", NULL};
    char* cut_combined_list[]       = {"cut", "-d", ":", "-f", "1,3-", NULL};
    char* cut_reversed_range[]      = {"cut", "-d", ":", "-f", "4-2", NULL};
    char* cut_dash_only[]           = {"cut", "-d", ":", "-f", "-", NULL};
    char* cut_trailing_comma[]      = {"cut", "-d", ":", "-f", "2,", NULL};
    char* cut_first_field[]         = {"cut", "-d", ":", "-f", "1", NULL};
    char* cut_comma[]               = {"cut", "-d", ",", "-f", "2", NULL};
    char* cut_tab_escape[]          = {"cut", "-d", "\\t", "-f", "2", NULL};
    char* cut_newline_escape[]      = {"cut", "-d", "\\n", "-f", "1", NULL};
    char* cut_tab_literal[]         = {"cut", "-d", "\t", "-f", "2", NULL};
    char* cut_single_byte[]         = {"cut", "-d", "\xa9", "-f", "2", NULL};
    char* cut_multichar[]           = {"cut", "-d", "::", "-f", "1", NULL};
    char* cut_empty_delimiter[]     = {"cut", "-d", "", "-f", "1", NULL};
    char* cut_multibyte[]           = {"cut", "-d", "\xc3\xa9", "-f", "1", NULL};
    char* cut_only_delimited[]      = {"cut", "-d", ":", "-f", "2", "-s", NULL};
    char* cut_complement[]          = {"cut", "-d", ":", "-f", "1", "--complement", NULL};
    char* cut_output_delim[] = {"cut", "-d", ":", "-f", "1,3", "--output-delimiter=-",
                                NULL};
    char* cut_bytes[]        = {"cut", "-b", "2-3", NULL};
    char* cut_chars[]        = {"cut", "-c", "1,3", NULL};
    char* tee_file[]         = {"tee", "/tmp/coreutils_tee", NULL};
    char* printf_simple[]    = {"printf", "%s-%d\n", "x", "7", NULL};
    char* printf_reuse[]     = {"printf", "<%s>", "a", "b", NULL};
    char* printf_escape[]    = {"printf", "a\tb\n", NULL};
    char* test_file[]        = {"test", "-f", "/tmp/coreutils_b", NULL};
    char* test_false[]       = {"test", "1", "-eq", "2", NULL};
    char* bracket_dir[]      = {"[", "-d", "/tmp", "]", NULL};
    char* seq_simple[]       = {"seq", "3", NULL};
    char* seq_step[]         = {"seq", "1", "2", "5", NULL};
    char* tr_translate[]     = {"tr", "a-z", "A-Z", NULL};
    char* tr_delete[]        = {"tr", "-d", "0-9", NULL};
    char* tr_squeeze[]       = {"tr", "-s", " ", NULL};
    char* xargs_default[]    = {"xargs", NULL};
    char* whoami[]           = {"whoami", NULL};
    char* login[]            = {"login", NULL};

    char* wc_lines_one[]   = {"wc", "-l", "/tmp/coreutils_a", NULL};
    char* wc_lines_files[] = {"wc", "-l", "/tmp/coreutils_a", "/tmp/coreutils_b", NULL};
    char* wc_lines_stdin[] = {"wc", "-l", NULL};
    char* wc_words_file[]  = {"wc", "-w", "/tmp/coreutils_a", NULL};
    char* wc_words_stdin[] = {"wc", "-w", NULL};
    char* wc_lines_bytes[] = {"wc", "-lc", "/tmp/coreutils_a", "/tmp/coreutils_b", NULL};
    char* wc_chars[]       = {"wc", "-m", "/tmp/coreutils_b", NULL};
    char* wc_longest[]     = {"wc", "-L", "/tmp/coreutils_b", NULL};
    char* wc_bytes_long[]  = {"wc", "--bytes", "/tmp/coreutils_a", NULL};
    char* wc_one_char[]    = {"wc", "a", NULL};
    char* wc_dash[]        = {"wc", "-", NULL};
    char* wc_stdin_bare[]  = {"wc", NULL};

    /* Keep reruns deterministic when a previous QEMU run stopped midway. */
    (void) unlink("/tmp/coreutils_copy");
    (void) unlink("/tmp/coreutils_mode_copy");
    (void) unlink("/tmp/coreutils_mode_src");
    (void) unlink("/tmp/coreutils_cp_hard");
    (void) unlink("/tmp/coreutils_from_stdin");
    (void) unlink("/tmp/coreutils_moved");
    (void) unlink("/tmp/-file");
    (void) unlink("/tmp/--");
    (void) unlink("/tmp/--help");
    (void) unlink("/tmp/-");
    (void) unlink("/tmp/coreutils_tee");
    (void) unlink("/tmp/coreutils_touch");
    (void) unlink("/tmp/coreutils_touch_missing");
    (void) unlink("/tmp/coreutils_link");
    (void) unlink("/tmp/coreutils_hard");
    (void) unlink("/tmp/coreutils_symlink_long");
    (void) unlink("/tmp/coreutils_symlink_missing");
    (void) unlink("/tmp/coreutils_dangling");
    (void) rmdir("/tmp/coreutils_parent/child");
    (void) rmdir("/tmp/coreutils_parent");
    (void) rmdir("/tmp/coreutils_dir");
    (void) unlink("/tmp/coreutils_tree_copy/nested/file");
    (void) rmdir("/tmp/coreutils_tree_copy/nested");
    (void) rmdir("/tmp/coreutils_tree_copy");
    (void) unlink("/tmp/coreutils_tree/nested/file");
    (void) rmdir("/tmp/coreutils_tree/nested");
    (void) rmdir("/tmp/coreutils_tree/nested_copy");
    (void) rmdir("/tmp/coreutils_tree/coreutils_tree");
    (void) rmdir("/tmp/coreutils_tree");
    (void) rmdir("/tmp/coreutils_tree_bad");
    /* The minimal initrd need not ship a /tmp directory. */
    (void) mkdir("/tmp", 0777);

    if (put_file("/tmp/coreutils_a", "alpha\n") != 0 ||
        put_file("/tmp/coreutils_b", "beta\ngamma\n") != 0 ||
        put_file("/tmp/coreutils_lines", "one\ntwo\nthree\n") != 0 ||
        put_file("/tmp/coreutils_cat_blanks", "a\n\n\nb\n") != 0 ||
        put_file("/tmp/coreutils_cat_controls", "x\ty\r\n\001z\n") != 0 ||
        put_file("/tmp/coreutils_mode", "mode\n") != 0 ||
        put_file("/tmp/-file", "dash file\n") != 0 ||
        put_file("/tmp/--", "dashdash file\n") != 0 ||
        put_file("/tmp/--help", "help file\n") != 0 ||
        put_file("/tmp/-", "dash name\n") != 0 ||
        mkdir("/tmp/coreutils_ls_colorforce", 0777) != 0 ||
        mkdir("/tmp/coreutils_ls_colorforce/sub", 0777) != 0 ||
        mkdir("/tmp/coreutils_ls_classify", 0777) != 0 ||
        mkdir("/tmp/coreutils_ls_classify/sub", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_classify/file", "f\n") != 0 ||
        mkdir("/tmp/coreutils_ls_time", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_time/older", "o\n") != 0 ||
        put_file("/tmp/coreutils_ls_time/newer", "n\n") != 0 ||
        mkdir("/tmp/coreutils_ls_size", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_size/smaller", "s\n") != 0 ||
        put_file("/tmp/coreutils_ls_size/bigger", "0123456789\n") != 0 ||
        mkdir("/tmp/coreutils_ls_recursive", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_recursive/file", "f\n") != 0 ||
        mkdir("/tmp/coreutils_ls_recursive/sub", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_recursive/sub/nested", "n\n") != 0 ||
        put_file("/tmp/coreutils_mv_no", "no\n") != 0 ||
        put_file("/tmp/coreutils_mv_existing", "keep\n") != 0 ||
        put_file("/tmp/coreutils_mv_verbose", "v\n") != 0 ||
        put_file("/tmp/coreutils_mv_into", "i\n") != 0 ||
        mkdir("/tmp/coreutils_mv_target_dir", 0777) != 0 ||
        put_file("/tmp/coreutils_rm_verbose", "verbose\n") != 0 ||
        put_file("/tmp/coreutils_rm_prompt", "prompt\n") != 0 ||
        mkdir("/tmp/coreutils_rm_empty", 0777) != 0 ||
        mkdir("/tmp/coreutils_rm_full", 0777) != 0 ||
        put_file("/tmp/coreutils_rm_full/child", "child\n") != 0 ||
        mkdir("/tmp/coreutils_rm_once", 0777) != 0 ||
        put_file("/tmp/coreutils_rm_once/child", "child\n") != 0)
        return fail("fixture setup");

    if (put_file("/tmp/coreutils_mode_src", "mode\n") != 0 ||
        chmod("/tmp/coreutils_mode_src", 0640) != 0)
        return fail("cp mode fixture setup");

    if (put_file("/tmp/coreutils_env_noexec", "not an executable\n") != 0 ||
        chmod("/tmp/coreutils_env_noexec", 0644) != 0)
        return fail("env non-executable fixture setup");

    struct stat dangling_stat;

    if (mkdir("/tmp/coreutils_tree", 0777) != 0 ||
        mkdir("/tmp/coreutils_tree/nested", 0777) != 0 ||
        put_file("/tmp/coreutils_tree/nested/file", "tree\n") != 0 ||
        chmod("/tmp/coreutils_tree/nested/file", 0640) != 0)
        return fail("recursive fixture setup");

    if (mkdir("/tmp/coreutils_ls_col", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_col/gamma", "x\n") != 0 ||
        put_file("/tmp/coreutils_ls_col/alpha", "x\n") != 0 ||
        put_file("/tmp/coreutils_ls_col/delta", "x\n") != 0 ||
        put_file("/tmp/coreutils_ls_col/beta", "x\n") != 0 ||
        mkdir("/tmp/coreutils_ls_color", 0777) != 0 ||
        mkdir("/tmp/coreutils_ls_color/sub", 0777) != 0 ||
        mkdir("/tmp/coreutils_ls_wide", 0777) != 0 ||
        put_file("/tmp/coreutils_ls_wide/abcdefghijklmnopqrstuvwxyz0123", "x\n") != 0 ||
        mkdir("/tmp/coreutils_ls_empty", 0777) != 0)
        return fail("ls fixture setup");

    if (chdir("/tmp") != 0 || put_file("/tmp/a", "one\n") != 0)
        return fail("wc one-character fixture");

    int wc_operand_status =
        check("wc one-character file", wc_one_char, NULL, 0, "1 1 4 a\n", 1) ||
        check("wc dash stdin", wc_dash, "dash\n", 0, "1 1 5 -\n", 1) ||
        check("wc stdin", wc_stdin_bare, "bare\n", 0, "1 1 5\n", 1);

    (void) unlink("/tmp/a");

    int cat_dash_status =
        check("cat -- dash file", cat_dash_file, NULL, 0, "dash file\n", 1) ||
        check("cat -- dashdash", cat_dash_dash, NULL, 0, "dashdash file\n", 1) ||
        check("cat -- help name", cat_dash_help, NULL, 0, "help file\n", 1) ||
        check("cat -- dash stdin", cat_dash_stdin, "stdin\n", 0, "stdin\n", 1) ||
        check("cat dash dashdash dash", cat_dash_mix, "stdin\n", 0, "stdin\n", 1) ||
        check("cat dot slash dash", cat_dash_literal, NULL, 0, "dash name\n", 1) ||
        check("cat bare dashdash", cat_dash_only, "bare\n", 0, "bare\n", 1) ||
        check("cat missing after dashdash", cat_dash_missing, NULL, 1, "dashdash file\n",
              1);
    if (cat_dash_status != 0)
        return 1;

    if (chdir("/bin") != 0)
        return fail("wc fixture chdir");

    if (wc_operand_status != 0)
        return 1;

    if (check("cat stdin", cat_stdin, "plain\n", 0, "plain\n", 1) ||
        check("cat stdin dash", cat_stdin_dash, "dashed\n", 0, "dashed\n", 1) ||
        check("cat file and stdin", cat_file_stdin, "tail\n", 0, "alpha\ntail\n", 1) ||
        check("cat files", cat_files, NULL, 0, "alpha\nbeta\ngamma\n", 1) ||
        check("cat -n", cat_number, NULL, 0, "     1\ta\n     2\t\n     3\t\n     4\tb\n",
              1) ||
        check("cat -b", cat_number_blank, NULL, 0, "     1\ta\n\n\n     2\tb\n", 1) ||
        check("cat -s", cat_squeeze, NULL, 0, "a\n\nb\n", 1) ||
        check("cat -ns", cat_squeeze_number, NULL, 0, "     1\ta\n     2\t\n     3\tb\n",
              1) ||
        check("cat -E", cat_ends, NULL, 0, "beta$\ngamma$\n", 1) ||
        check("cat -A", cat_show_all, NULL, 0, "x^Iy^M$\n^Az$\n", 1) ||
        check("cat -T", cat_tabs, NULL, 0, "x^Iy\r\n\001z\n", 1) ||
        check("cat -v", cat_nonprinting, NULL, 0, "x\ty^M\n^Az\n", 1) ||
        check("cat -n files", cat_number_files, NULL, 0,
              "     1\talpha\n     2\tbeta\n     3\tgamma\n", 1) ||
        check("cat missing", cat_missing, NULL, 1, NULL, 0) ||
        check("head -n", head_lines, NULL, 0, "one\ntwo\n", 1) ||
        check("tail -n", tail_lines, NULL, 0, "three\n", 1) ||
        check("tail -n +2", tail_from, NULL, 0, "two\nthree\n", 1) ||
        check("tail -c", tail_bytes, NULL, 0, "hree\n", 1) ||
        check("tail -q files", tail_files, NULL, 0, "alpha\nthree\n", 1) ||
        check("head -c", head_bytes, NULL, 0, "one\n", 1) ||
        check("head -n negative", head_elide_lines, NULL, 0, "one\ntwo\n", 1) ||
        check("head -c negative", head_elide_bytes, NULL, 0, "one\ntwo\nthre", 1) ||
        check("head obsolete", head_obsolete, NULL, 0, "one\ntwo\n", 1) ||
        check("head -v", head_verbose, NULL, 0,
              "==> /tmp/coreutils_lines <==\none\ntwo\nthree\n", 1) ||
        check("head invalid", head_bad, NULL, 1, NULL, 0) ||
        check("head invalid number", head_bad_text, NULL, 1, NULL, 0) ||
        check("wc default files", wc_files, NULL, 0,
              " 1  1  6 /tmp/coreutils_a\n 2  2 11 /tmp/coreutils_b\n 3  3 17 total\n",
              1) ||
        check("wc -l file", wc_lines_one, NULL, 0, "1 /tmp/coreutils_a\n", 1) ||
        check("wc -l files", wc_lines_files, NULL, 0,
              " 1 /tmp/coreutils_a\n 2 /tmp/coreutils_b\n 3 total\n", 1) ||
        check("wc -l stdin", wc_lines_stdin, "alpha\nbeta\n", 0, "2\n", 1) ||
        check("wc -w file", wc_words_file, NULL, 0, "1 /tmp/coreutils_a\n", 1) ||
        check("wc -w vertical tab", wc_words_stdin, "a\vb\n", 0, "2\n", 1) ||
        check("wc -w form feed", wc_words_stdin, "a\fb\n", 0, "2\n", 1) ||
        check("wc -w carriage return", wc_words_stdin, "a\rb\n", 0, "2\n", 1) ||
        check("wc -w issue separators", wc_words_stdin, "a\vb\f c\n", 0, "3\n", 1) ||
        check("wc -w all separators", wc_stdin_bare, "a\vb\fc\rd e\tf\ng\n", 0,
              " 2  7 14\n", 1) ||
        check("wc -lc files", wc_lines_bytes, NULL, 0,
              " 1  6 /tmp/coreutils_a\n 2 11 /tmp/coreutils_b\n 3 17 total\n", 1) ||
        check("wc -m chars", wc_chars, NULL, 0, "11 /tmp/coreutils_b\n", 1) ||
        check("wc -L longest", wc_longest, NULL, 0, "5 /tmp/coreutils_b\n", 1) ||
        check("wc --bytes", wc_bytes_long, NULL, 0, "6 /tmp/coreutils_a\n", 1) ||
        check("wc invalid", wc_bad, NULL, 1, NULL, 0) ||
        check("ls no arguments", ls_bare, NULL, 0, NULL, 0) ||
        check("ls --color=always", ls_color_always, NULL, 0, "\033[34msub\033[0m\n", 1) ||
        check("ls --color devices", ls_color_devices, NULL, 0, "\033[93m", 0) ||
        check("ls directory", ls_dir, NULL, 0, "cat\n", 0) ||
        check("ls multiple", ls_multi, NULL, 0, "/bin:\n", 0) ||
        check("ls two directories", ls_two_dirs, NULL, 0,
              "/tmp/coreutils_ls_col:\nalpha\nbeta\ndelta\ngamma\n\n"
              "/tmp/coreutils_ls_color:\nsub\n",
              1) ||
        check("ls file and directory", ls_file_dir, NULL, 0,
              "/tmp/coreutils_a\n\n/tmp/coreutils_ls_empty:\n", 1) ||
        check("ls -r", ls_reverse, NULL, 0, "gamma\ndelta\nbeta\nalpha\n", 1) ||
        check("ls -F", ls_classify, NULL, 0, "file\nsub/\n", 1) ||
        check("ls -d", ls_directory_itself, NULL, 0, "/tmp/coreutils_ls_col\n", 1) ||
        check("ls -t", ls_time, NULL, 0, "newer\nolder\n", 1) ||
        check("ls -S", ls_size, NULL, 0, "bigger\nsmaller\n", 1) ||
        check("ls -R", ls_recursive, NULL, 0,
              "/tmp/coreutils_ls_recursive:\nfile\nsub\n\n"
              "/tmp/coreutils_ls_recursive/sub:\nnested\n",
              1) ||
        check("ls invalid", ls_bad, NULL, 1, NULL, 0) || ln_checks() != 0 ||
        ls_symlink_checks() != 0 || ls_hidden_checks() != 0 || ls_mode_checks() != 0 ||
        symlink("missing", "/tmp/coreutils_dangling") != 0 ||
        lstat("/tmp/coreutils_dangling", &dangling_stat) != 0 ||
        !S_ISLNK(dangling_stat.st_mode) ||
        stat("/tmp/coreutils_dangling", &dangling_stat) == 0 ||
        check("pwd", pwd, NULL, 0, "/bin\n", 1) ||
        check("whoami", whoami, NULL, 0, "root\n", 1) ||
        check("login without controlling tty", login, "missing\n", 1, NULL, 0) ||
        login_pty_checks() != 0 || check("pwd invalid", pwd_bad, NULL, 1, NULL, 0) ||
        check("echo", echo, NULL, 0, "hello Astia\n", 1) ||
        check("echo -n", echo_n, NULL, 0, "hello", 1) ||
        check("echo -e", echo_e, NULL, 0, "a\tb\n", 1) ||
        check("echo -e hex", echo_e_hex, NULL, 0, "AB\n", 1) ||
        check("echo -ne", echo_ne, NULL, 0, "x\ty", 1) ||
        check("echo -e stop", echo_e_stop, NULL, 0, "stop", 1) ||
        check("echo -E", echo_E, NULL, 0, "a\\tb\n", 1) ||
        check("echo dash", echo_dash, NULL, 0, "- x\n", 1) ||
        check("echo trailing option", echo_trailing_option, NULL, 0, "hi -n\n", 1) ||
        check("env", env, NULL, 0, "COREUTILS_TEST=present\n", 0) ||
        check_env("env sorted", env_sorted, env_known, 0, "A=2\nM=3\nZ=1\n", 1) ||
        check_env("env sorted long", env_sorted_long, env_known, 0, "A=2\nM=3\nZ=1\n",
                  1) ||
        check_env("env assignment order", env_assign, env_empty, 0, "B=2\nA=3\n", 1) ||
        check_env("env sorted assignments", env_assign_sorted, env_empty, 0, "A=3\nB=2\n",
                  1) ||
        check_env("env sorted duplicates", env_sorted, env_duplicates, 0,
                  "A=1\nB=2\nB=3\n", 1) ||
        check("env invalid name", env_invalid_name, NULL, 125, NULL, 0) ||
        check("env command", env_exec, NULL, 0, NULL, 0) ||
        check("env missing command", env_missing, NULL, 127, NULL, 0) ||
        check("env non-executable command", env_not_exec, NULL, 126, NULL, 0) ||
        check("env child status", env_false, NULL, 1, NULL, 0) ||
        check("env invalid option", env_bad_option, NULL, 125, NULL, 0) ||
        check("env missing path command", env_bad, NULL, 127, NULL, 0) ||
        check("uname", uname, NULL, 0, "Astia\n", 1) ||
        check("uname -o", uname_operating, NULL, 0, "Astia\n", 1) ||
        check("uname -a", uname_all, NULL, 0, uname_all_expected(), 1) ||
        check("uname -a -m", uname_all_machine, NULL, 0, uname_all_expected(), 1) ||
        check("uname -m -a", uname_machine_all, NULL, 0, uname_all_expected(), 1) ||
        check("uname -m -s", uname_machine_sysname, NULL, 0, "Astia x86_64\n", 1) ||
        check("uname invalid", uname_bad, NULL, 1, NULL, 0) ||
        check("true", true_args, NULL, 0, NULL, 0) ||
        check("false", false_args, NULL, 1, NULL, 0) ||
        check("poweroff invalid", poweroff_bad, NULL, 1, NULL, 0) ||
        check("reboot invalid", reboot_bad, NULL, 1, NULL, 0) ||
        check("mkdir", mkdir_one, NULL, 0, NULL, 0) ||
        !is_directory("/tmp/coreutils_dir") ||
        check("mkdir -p", mkdir_parents, NULL, 0, NULL, 0) ||
        !is_directory("/tmp/coreutils_parent/child") ||
        check("mkdir -p existing", mkdir_existing, NULL, 0, NULL, 0) ||
        check("mkdir missing parent", mkdir_bad, NULL, 1, NULL, 0) ||
        check("mkdir file parent", mkdir_file_parent, NULL, 1, NULL, 0) ||
        check("mkdir -m", mkdir_mode, NULL, 0, NULL, 0) ||
        !has_mode("/tmp/coreutils_mkdir_mode", 0700) ||
        check("mkdir -m symbolic", mkdir_symbolic, NULL, 0, NULL, 0) ||
        !has_mode("/tmp/coreutils_mkdir_symbolic", 0750) ||
        check("mkdir -pv", mkdir_verbose, NULL, 0,
              "mkdir: created directory '/tmp/coreutils_mkdir_verbose'\n"
              "mkdir: created directory '/tmp/coreutils_mkdir_verbose/a'\n",
              1) ||
        check("mkdir -p -m", mkdir_parent_mode, NULL, 0, NULL, 0) ||
        !is_directory("/tmp/coreutils_mkdir_parent") ||
        !has_mode("/tmp/coreutils_mkdir_parent/a", 0700) || mkdir_mode_checks() != 0 ||
        check("touch create", touch_create, NULL, 0, NULL, 0) ||
        !is_file("/tmp/coreutils_touch") ||
        check("touch -c missing", touch_no_create, NULL, 0, NULL, 0) ||
        is_file("/tmp/coreutils_touch_missing") ||
        check("touch access", touch_access_only, NULL, 0, NULL, 0) ||
        check("touch modify", touch_modify, NULL, 0, NULL, 0) ||
        check("touch access and modify", touch_both, NULL, 0, NULL, 0) ||
        check("touch -d", touch_date, NULL, 0, NULL, 0) ||
        !is_file("/tmp/coreutils_touch_date") ||
        check("touch -t", touch_stamp, NULL, 0, NULL, 0) ||
        !same_mtime("/tmp/coreutils_touch_date", "/tmp/coreutils_touch_stamp") ||
        check("touch -r", touch_reference, NULL, 0, NULL, 0) ||
        !same_mtime("/tmp/coreutils_touch_date", "/tmp/coreutils_touch_ref") ||
        link("/tmp/coreutils_a", "/tmp/coreutils_cp_hard") != 0 ||
        check("cp same file", cp_self, NULL, 1, NULL, 0) ||
        !file_equals("/tmp/coreutils_a", "alpha\n") ||
        check("cp hard link", cp_hardlink, NULL, 1, NULL, 0) ||
        !file_equals("/tmp/coreutils_cp_hard", "alpha\n") ||
        unlink("/tmp/coreutils_cp_hard") != 0 ||
        check("cp -v", cp_verbose, NULL, 0,
              "'/tmp/coreutils_a' -> '/tmp/coreutils_cp_v_verbose'\n", 1) ||
        check("cp -l", cp_hard, NULL, 0, NULL, 0) ||
        !same_file("/tmp/coreutils_a", "/tmp/coreutils_cp_l_hard") ||
        check("cp -s", cp_symbolic, NULL, 0, NULL, 0) ||
        !is_symlink("/tmp/coreutils_cp_s_sym") ||
        check("cp -p", cp_preserve, NULL, 0, NULL, 0) ||
        !has_mode("/tmp/coreutils_cp_p_preserve", 0640) ||
        check("cp symlink alias", cp_symlink, NULL, 1, NULL, 0) ||
        !file_equals("/tmp/coreutils_a", "alpha\n") ||
        check("cp -r same directory", cp_recursive_self, NULL, 1, NULL, 0) ||
        check("cp -r inside directory", cp_recursive_inside, NULL, 1, NULL, 0) ||
        is_directory("/tmp/coreutils_tree/coreutils_tree") ||
        is_directory("/tmp/coreutils_tree/nested_copy") ||
        check("cp", cp_file, NULL, 0, NULL, 0) || !is_file("/tmp/coreutils_copy") ||
        check("cp mode", cp_mode, NULL, 0, NULL, 0) ||
        (!mode_is("/tmp/coreutils_mode_copy", 0640) && fail("cp preserves file mode")) ||
        check("cp directory without -r", cp_directory_bad, NULL, 1, NULL, 0) ||
        check("ls recursive fixture", ls_tree, NULL, 0, "nested\n", 0) ||
        check("ls sorted pipe", ls_col_dir, NULL, 0, "alpha\nbeta\ndelta\ngamma\n", 1) ||
        check_pty("ls tty columns", ls_col_dir, ls_plain_env, 16,
                  "alpha  delta\nbeta   gamma\n") ||
        check_pty("ls tty zero width fallback", ls_col_dir, ls_plain_env, 0,
                  "alpha\nbeta\ndelta\ngamma\n") ||
        check_pty("ls tty long name", ls_wide_dir, ls_plain_env, 20,
                  "abcdefghijklmnopqrstuvwxyz0123\n") ||
        check_pty("ls tty color", ls_color_dir, ls_plain_env, 80,
                  "\033[34msub\033[0m\n") ||
        check_pty("ls tty no_color", ls_color_dir, ls_no_color_env, 80, "sub\n") ||
        check_env("ls pipe no color", ls_color_dir, ls_plain_env, 0, "sub\n", 1) ||
        check_output_excludes("ls empty directory", ls_empty_dir, 0, "",
                              "/tmp/coreutils_ls_empty:") ||
        check("cp -r directory", cp_directory, NULL, 0, NULL, 0) ||
        (!is_directory("/tmp/coreutils_tree_copy/nested") &&
         fail("cp -r nested directory")) ||
        (!file_equals("/tmp/coreutils_tree_copy/nested/file", "tree\n") &&
         fail("cp -r nested file")) ||
        (!mode_is("/tmp/coreutils_tree_copy/nested/file", 0640) &&
         fail("cp -r preserves file mode")) ||
        check("find directory", find_tree, NULL, 0, "/tmp/coreutils_tree/nested/file\n",
              0) ||
        check("cp stdin", cp_stdin, "from stdin\n", 0, NULL, 0) ||
        !is_file("/tmp/coreutils_from_stdin") ||
        check("cp stdin same file", cp_stdin_self, "alpha\n", 1, NULL, 0) ||
        !file_equals("/tmp/coreutils_stdin", "alpha\n") ||
        check("mv -n", mv_no_clobber, NULL, 0, NULL, 0) ||
        !file_equals("/tmp/coreutils_mv_existing", "keep\n") ||
        !is_file("/tmp/coreutils_mv_no") ||
        check("mv -v", mv_verbose, NULL, 0,
              "renamed '/tmp/coreutils_mv_verbose' -> '/tmp/coreutils_mv_verbose_dst'\n",
              1) ||
        check("mv -t", mv_target_dir, NULL, 0, NULL, 0) ||
        !is_file("/tmp/coreutils_mv_target_dir/coreutils_mv_into") ||
        check("mv", mv_file, NULL, 0, NULL, 0) || !is_file("/tmp/coreutils_moved") ||
        check("mv replacement", mv_replace, NULL, 0, NULL, 0) ||
        is_file("/tmp/coreutils_a") || !is_file("/tmp/coreutils_moved") ||
        check("mv missing", mv_missing, NULL, 1, NULL, 0) ||
        check("rm", rm_file, NULL, 0, NULL, 0) || is_file("/tmp/coreutils_moved") ||
        check("rm missing", rm_missing, NULL, 1, NULL, 0) ||
        check("rm -f", rm_force, NULL, 0, NULL, 0) ||
        check("rm -f no operands", rm_force_empty, NULL, 0, NULL, 0) ||
        check("rm dangling symlink", rm_dangling, NULL, 0, NULL, 0) ||
        check("rm recursive", rm_recursive, NULL, 0, NULL, 0) ||
        check("rm -v", rm_verbose, NULL, 0, "removed '/tmp/coreutils_rm_verbose'\n", 1) ||
        is_file("/tmp/coreutils_rm_verbose") ||
        check("rm -i decline", rm_prompt_no, "n\n", 0, NULL, 0) ||
        !is_file("/tmp/coreutils_rm_prompt") ||
        check("rm -i accept", rm_prompt_yes, "y\n", 0, NULL, 0) ||
        is_file("/tmp/coreutils_rm_prompt") ||
        check("rm -d empty", rm_empty_dir, NULL, 0, NULL, 0) ||
        is_directory("/tmp/coreutils_rm_empty") ||
        check("rm -d nonempty", rm_full_dir, NULL, 1, NULL, 0) ||
        !is_directory("/tmp/coreutils_rm_full") ||
        check("rm -rI decline", rm_once_no, "n\n", 0, NULL, 0) ||
        !is_directory("/tmp/coreutils_rm_once") ||
        check("rm -rI accept", rm_once_yes, "y\n", 0, NULL, 0) ||
        is_directory("/tmp/coreutils_rm_once") ||
        check("chmod octal", chmod_octal, NULL, 0, NULL, 0) ||
        !has_mode("/tmp/coreutils_mode", 0600) ||
        check("chmod symbolic", chmod_symbolic, NULL, 0, NULL, 0) ||
        !has_mode("/tmp/coreutils_mode", 0705) ||
        check("chmod invalid", chmod_bad, NULL, 1, NULL, 0) ||
        check("chmod recursive", chmod_recursive, NULL, 0, NULL, 0) ||
        !has_mode("/tmp/coreutils_tree", 0640) ||
        !has_mode("/tmp/coreutils_tree/nested/file", 0640) ||
        check("rm -r tree", rm_tree, NULL, 0, NULL, 0) || cp_stdin_dir_checks() != 0 ||
        check("rm -r missing", rm_tree_bad, NULL, 1, NULL, 0) ||
        check("basename", basename_path, NULL, 0, "astia\n", 1) ||
        check("basename -a", basename_multiple, NULL, 0, "b\nd\n", 1) ||
        check("basename suffix", basename_suffix, NULL, 0, "astia\n", 1) ||
        check("basename root", basename_root, NULL, 0, "/\n", 1) ||
        check("basename identical suffix", basename_same_suffix, NULL, 0, "name\n", 1) ||
        check("dirname", dirname_path, NULL, 0, "/usr/local/bin\n", 1) ||
        check("dirname multiple", dirname_multiple, NULL, 0, "/a\nc\n", 1) ||
        check("dirname plain", dirname_plain, NULL, 0, ".\n", 1) ||
        check("dirname trailing", dirname_trailing, NULL, 0, "/usr/local\n", 1) ||
        check("dirname root", dirname_root, NULL, 0, "/\n", 1) ||
        check("grep match", grep_match, "alpha\nbeta\ngamma\n", 0, NULL, 0) ||
        check("grep -c", grep_count, "alpha\nbeta\nbeta\n", 0, "2\n", 1) ||
        check("grep -l", grep_files_with, NULL, 0, "/tmp/coreutils_b\n", 1) ||
        check("grep -L", grep_files_without, NULL, 0, NULL, 0) ||
        check("grep -F", grep_fixed, "abc\na.c\n", 0, "a.c\n", 1) ||
        check("grep -e", grep_multiple, NULL, 0, "one\ntwo\n", 1) ||
        check("grep -m -c", grep_limited, "one\ntwo\nthree\n", 0, "1\n", 1) ||
        check("grep -q", grep_quiet, "alpha\nbeta\n", 0, NULL, 0) ||
        check("grep -s", grep_silent, NULL, 2, NULL, 0) ||
        check("grep -n", grep_numbered, "alpha\nbeta\n", 0, "2:beta\n", 1) ||
        check("grep -n files", grep_numbered_files, NULL, 0,
              "/tmp/coreutils_b:1:beta\n/tmp/coreutils_lines:1:one\n"
              "/tmp/coreutils_lines:3:three\n",
              1) ||
        check("grep -n one file", grep_numbered_one, NULL, 0, "2:two\n", 1) ||
        check("grep -Hn one file", grep_forced_names, NULL, 0,
              "/tmp/coreutils_lines:2:two\n", 1) ||
        check("grep -hn files", grep_hidden_names, NULL, 0, "1:beta\n1:one\n3:three\n",
              1) ||
        check("grep -i", grep_insensitive, "alpha\nBeta\ngamma\n", 0, NULL, 0) ||
        check("grep -i empty", grep_empty_insensitive, "\n", 0, "\n", 1) ||
        check("grep -v", grep_inverted, "alpha\nbeta\n", 0, NULL, 0) ||
        check("grep no match", grep_none, "alpha\nbeta\n", 1, NULL, 0) ||
        check("grep missing file", grep_missing, NULL, 2, NULL, 0) ||
        check("grep missing then match", grep_missing_then_match, NULL, 2,
              "/tmp/coreutils_b:beta\n", 1) ||
        check("grep match then missing", grep_match_then_missing, NULL, 2,
              "/tmp/coreutils_b:beta\n", 1) ||
        check("grep files match", grep_files_match, NULL, 0, "/tmp/coreutils_b:beta\n",
              1) ||
        check("grep files no match", grep_files_no_match, NULL, 1, NULL, 0) ||
        check("grep dot", grep_dot, "abc\na.c\nxyz\n", 0, "abc\na.c\n", 1) ||
        check("grep escaped dot", grep_escaped_dot, "abc\na.c\nxyz\n", 0, "a.c\n", 1) ||
        check("grep star", grep_star, "ac\nabc\nabbbc\nadc\n", 0, "ac\nabc\nabbbc\n",
              1) ||
        check("grep anchor start", grep_anchor_start, "root:x\nxroot\n", 0, "root:x\n",
              1) ||
        check("grep anchor end", grep_anchor_end, "xroot\nrootx\n", 0, "xroot\n", 1) ||
        check("grep bracket", grep_bracket, "abc\na1b\n", 0, "a1b\n", 1) ||
        check("grep interval", grep_interval, "a\naa\naaa\n", 0, "aa\naaa\n", 1) ||
        check("grep backref", grep_backref, "ab\nabab\n", 0, "abab\n", 1) ||
        check("grep empty line", grep_empty_line, "a\n\nb\n", 0, "\n", 1) ||
        check("grep invalid regex", grep_invalid, NULL, 2, NULL, 0) ||
        check("grep -i dot", grep_insensitive_dot, "abc\n", 0, "abc\n", 1) ||
        check("grep help", grep_help, NULL, 0,
              "Usage: grep [OPTION]... PATTERNS [FILE]...\n\nSearch for PATTERNS in "
              "each FILE; - means standard input.\nPatterns are POSIX basic regular "
              "expressions unless -F is given.\n\n  -c, --count                print "
              "only a count of selected lines per FILE\n  -e, --regexp=PATTERNS      "
              "use PATTERNS for matching\n  -f, --file=FILE            take PATTERNS "
              "from FILE\n  -F, --fixed-strings        PATTERNS are strings\n  -h, "
              "--no-filename          suppress the file name prefix on output\n  -H, "
              "--with-filename        print the file name for each match\n  -i, "
              "--ignore-case          ignore case distinctions\n  -l, "
              "--files-with-matches   print only names of FILEs with matches\n  -L, "
              "--files-without-match  print only names of FILEs with no match\n  -m, "
              "--max-count=NUM        stop after NUM selected lines\n  -n, "
              "--line-number          print line number with output lines\n  -q, "
              "--quiet                suppress all normal output\n  -s, "
              "--no-messages          suppress error messages\n  -v, --invert-match  "
              "       select non-matching lines\n  -h, --help                 "
              "display this help and exit\n      --version              output "
              "version information and exit\n",
              1) ||
        check("sort stdin", sort_stdin, "zulu\nalpha\n", 0, NULL, 0) ||
        check("cut fields", cut_fields, "one:two:three\n", 0, NULL, 0) ||
        check("cut open-ended range", cut_open_end, "one:two:three\n", 0, "two:three\n",
              1) ||
        check("cut leading open range", cut_open_start, "one:two:three\n", 0,
              "one:two:three\n", 1) ||
        check("cut closed range", cut_closed_range, "one:two:three\n", 0, "two:three\n",
              1) ||
        check("cut combined list", cut_combined_list, "one:two:three\n", 0, "one:three\n",
              1) ||
        check("cut reversed range", cut_reversed_range, "one:two:three\n", 1, NULL, 0) ||
        check("cut dash-only range", cut_dash_only, "one:two:three\n", 1, NULL, 0) ||
        check("cut trailing comma", cut_trailing_comma, "one:two:three\n", 1, NULL, 0) ||
        check("cut first field", cut_first_field, "one:two:three\n", 0, "one\n", 1) ||
        check("cut only delimited", cut_only_delimited, "one:two:three\n", 0, "two\n",
              1) ||
        check("cut complement", cut_complement, "one:two:three\n", 0, "two:three\n", 1) ||
        check("cut output delimiter", cut_output_delim, "one:two:three\n", 0,
              "one-three\n", 1) ||
        check("cut bytes", cut_bytes, "one:two:three\n", 0, "ne\n", 1) ||
        check("cut chars", cut_chars, "one:two:three\n", 0, "oe\n", 1) ||
        check("cut comma delimiter", cut_comma, "one,two,three\n", 0, "two\n", 1) ||
        check("cut tab escape", cut_tab_escape, "one\ttwo\n", 1, NULL, 0) ||
        check("cut newline escape", cut_newline_escape, "one\ntwo\n", 1, NULL, 0) ||
        check("cut literal tab", cut_tab_literal, "one\ttwo\n", 0, "two\n", 1) ||
        check("cut single-byte delimiter", cut_single_byte, "one\xa9two\n", 0, "two\n",
              1) ||
        check("cut multi-character delimiter", cut_multichar, "one::two\n", 1, NULL, 0) ||
        check("cut empty delimiter", cut_empty_delimiter, "one:two\n", 0, "one:two\n",
              1) ||
        check("cut multibyte delimiter", cut_multibyte, "one\xc3\xa9two\n", 1, NULL, 0) ||
        check("tee", tee_file, "tee input\n", 0, NULL, 0) ||
        check("printf", printf_simple, NULL, 0, "x-7\n", 1) ||
        check("printf reuse", printf_reuse, NULL, 0, "<a><b>", 1) ||
        check("printf escape", printf_escape, NULL, 0, "a\tb\n", 1) ||
        check("test file", test_file, NULL, 0, NULL, 0) ||
        check("test false", test_false, NULL, 1, NULL, 0) ||
        check("[ dir", bracket_dir, NULL, 0, NULL, 0) ||
        check("seq", seq_simple, NULL, 0, "1\n2\n3\n", 1) ||
        check("seq step", seq_step, NULL, 0, "1\n3\n5\n", 1) ||
        check("tr", tr_translate, "abc\n", 0, "ABC\n", 1) ||
        check("tr -d", tr_delete, "a1b2\n", 0, "ab\n", 1) ||
        check("tr -s", tr_squeeze, "a  b\n", 0, "a b\n", 1) ||
        check("xargs", xargs_default, "a b\n", 0, "a b\n", 1) ||
        !file_equals("/tmp/coreutils_tee", "tee input\n") || 0)
        return 1;

    if (sort_empty_checks() != 0)
        return 1;

    if (sort_operand_checks() != 0)
        return 1;

    if (long_line_checks() != 0)
        return 1;

    if (head_header_checks() != 0)
        return 1;

    if (sort_growth_checks() != 0)
        return 1;

    if (touch_timestamp_checks() != 0)
        return 1;

    if (mv_directory_checks() != 0)
        return 1;

    if (mv_cross_device_mode_checks() != 0)
        return 1;

    if (mv_cross_device_symlink_checks() != 0)
        return 1;

    if (rm_directory_checks() != 0)
        return 1;

    (void) unlink("/tmp/coreutils_mode_src");
    (void) unlink("/tmp/coreutils_mode_copy");

    if (find_symlink_checks() != 0)
        return 1;

    if (tree_walk_checks() != 0)
        return 1;

    if (cp_symlink_checks() != 0)
        return 1;

    if (chmod_symlink_checks() != 0)
        return 1;

    if (five_tools_checks() != 0)
        return 1;

    if (batch_a_checks() != 0)
        return 1;

    const char* help[] = {
        "cat",      "head",     "wc",       "ls",     "find",    "pwd",   "uname",
        "echo",     "env",      "true",     "false",  "mkdir",   "rm",    "cp",
        "mv",       "grep",     "sort",     "cut",    "tee",     "touch", "chmod",
        "basename", "dirname",  "poweroff", "reboot", "clear",   "dd",    "du",
        "df",       "stat",     "nohup",    "sleep",  "timeout", "yes",   "tty",
        "mktemp",   "truncate", "printenv", "factor", "who",     "users", NULL};

    for (int i = 0; help[i] != NULL; ++i) {
        char* args[] = {(char*) help[i], "--help", NULL};

        if (check("--help", args, NULL, 0, "Usage: ", 0))
            return 1;

        args[1] = "--version";

        if (check(help[i], args, NULL, 0, "(Astia coreutils) 0.1\n", 0))
            return 1;
    }

    {
        char* clear_args[] = {"clear", NULL};

        if (check("clear", clear_args, NULL, 0, "\x1b[H\x1b[2J", 1))
            return 1;
    }

    printf("coreutils tests ok\n");

    return 0;
}
