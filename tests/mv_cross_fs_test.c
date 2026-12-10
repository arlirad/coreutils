/* Host regression for atomic cross-filesystem mv replacement.
 *
 * The EXDEV fallback stages a temporary entry next to the destination and
 * renames it into place, so a copy, fsync, close, or rename failure must leave
 * an existing destination and the source untouched.  The test drives
 * cu_mv_main across /tmp and /dev/shm and injects write and rename failures
 * through linker wrappers. */

#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TEST_PATH_CAP 1024

int cu_mv_main(int argc, char** argv);

ssize_t __real_write(int fd, const void* data, size_t length);
int     __real_rename(const char* old_path, const char* new_path);

static ssize_t write_budget        = -1;
static int     rename_fail_ordinal = -1;
static int     rename_calls;

ssize_t __wrap_write(int fd, const void* data, size_t length) {
    if (write_budget >= 0) {
        if (write_budget == 0) {
            errno = ENOSPC;

            return -1;
        }

        if (length > (size_t) write_budget)
            length = (size_t) write_budget;
    }

    ssize_t written = __real_write(fd, data, length);

    if (write_budget >= 0 && written > 0)
        write_budget -= written;

    return written;
}

int __wrap_rename(const char* old_path, const char* new_path) {
    ++rename_calls;

    if (rename_calls == rename_fail_ordinal) {
        errno = EIO;

        return -1;
    }

    return __real_rename(old_path, new_path);
}

static void reset_injection(void) {
    write_budget        = -1;
    rename_fail_ordinal = -1;
    rename_calls        = 0;
}

static int fail(const char* what) {
    fprintf(stderr, "mv cross-fs test failed: %s\n", what);

    return 1;
}

static int fail_case(const char* name, const char* what) {
    fprintf(stderr, "mv cross-fs test failed: %s: %s\n", name, what);

    return 1;
}

static int is_regular_file(const char* path) {
    struct stat info;

    return lstat(path, &info) == 0 && S_ISREG(info.st_mode);
}

static int is_absent(const char* path) {
    struct stat info;

    return lstat(path, &info) != 0 && errno == ENOENT;
}

static int mode_of(const char* path) {
    struct stat info;

    if (lstat(path, &info) != 0)
        return -1;

    return (int) (info.st_mode & 07777);
}

static int write_text(const char* path, const char* text) {
    size_t length = strlen(text);
    size_t offset = 0;

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return 1;

    while (offset < length) {
        ssize_t written = write(fd, text + offset, length - offset);

        if (written < 0 && errno == EINTR)
            continue;

        if (written <= 0) {
            close(fd);

            return 1;
        }

        offset += (size_t) written;
    }

    return close(fd) != 0;
}

static int write_repeated(const char* path, char value, size_t count) {
    char   chunk[4096];
    size_t offset = 0;

    memset(chunk, value, sizeof chunk);

    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return 1;

    while (offset < count) {
        size_t  length = count - offset;
        ssize_t written;

        if (length > sizeof chunk)
            length = sizeof chunk;

        written = write(fd, chunk, length);

        if (written < 0 && errno == EINTR)
            continue;

        if (written <= 0) {
            close(fd);

            return 1;
        }

        offset += (size_t) written;
    }

    return close(fd) != 0;
}

static int file_equals(const char* path, const char* expected) {
    char buffer[32768];

    FILE* file = fopen(path, "r");
    if (file == NULL)
        return 0;

    size_t length = strlen(expected);
    size_t got    = fread(buffer, 1, sizeof buffer - 1, file);

    int equal =
        got == length && memcmp(buffer, expected, length) == 0 && fgetc(file) == EOF;

    fclose(file);

    return equal;
}

static int directory_has_temporary(const char* path) {
    DIR* directory = opendir(path);
    if (directory == NULL)
        return 1;

    int found = 0;

    for (;;) {
        struct dirent* entry = readdir(directory);
        if (entry == 0)
            break;

        if (strncmp(entry->d_name, ".mv-", 4) == 0) {
            found = 1;

            break;
        }
    }

    closedir(directory);

    return found;
}

static int run_mv(char* source, char* destination) {
    char* argv[] = {"mv", source, destination, NULL};

    return cu_mv_main(3, argv);
}

static int cross_fs_success(const char* source_dir, const char* destination_dir) {
    char source[TEST_PATH_CAP];
    char destination[TEST_PATH_CAP];

    snprintf(source, sizeof source, "%s/success", source_dir);
    snprintf(destination, sizeof destination, "%s/success", destination_dir);

    (void) unlink(source);
    (void) unlink(destination);

    if (write_text(source, "new\n") != 0 || write_text(destination, "old\n") != 0 ||
        chmod(source, 0640) != 0)
        return fail_case("success", "fixture setup");

    reset_injection();

    int status = run_mv(source, destination);

    int failed = 0;

    if (status != 0)
        failed = fail_case("success", "move failed");
    else if (!file_equals(destination, "new\n"))
        failed = fail_case("success", "destination content wrong");
    else if (!is_absent(source))
        failed = fail_case("success", "source was not removed");
    else if (mode_of(destination) != 0640)
        failed = fail_case("success", "destination mode changed");
    else if (rename_calls != 2)
        failed = fail_case("success", "expected a staged rename");
    else if (directory_has_temporary(destination_dir))
        failed = fail_case("success", "temporary file left behind");

    (void) unlink(source);
    (void) unlink(destination);

    return failed;
}

static int cross_fs_copy_failure(const char* source_dir, const char* destination_dir) {
    char source[TEST_PATH_CAP];
    char destination[TEST_PATH_CAP];

    snprintf(source, sizeof source, "%s/copy-failure", source_dir);
    snprintf(destination, sizeof destination, "%s/copy-failure", destination_dir);

    (void) unlink(source);
    (void) unlink(destination);

    if (write_repeated(source, 'A', 16384) != 0 || write_text(destination, "keep\n") != 0)
        return fail_case("copy failure", "fixture setup");

    reset_injection();

    write_budget = 4096;

    int status = run_mv(source, destination);

    write_budget = -1;

    int failed = 0;

    if (status == 0)
        failed = fail_case("copy failure", "move unexpectedly succeeded");
    else if (!file_equals(destination, "keep\n"))
        failed = fail_case("copy failure", "destination content changed");
    else if (!is_regular_file(source))
        failed = fail_case("copy failure", "source was removed");
    else if (rename_calls != 1)
        failed = fail_case("copy failure", "staged entry was committed");
    else if (directory_has_temporary(destination_dir))
        failed = fail_case("copy failure", "temporary file left behind");

    (void) unlink(source);
    (void) unlink(destination);

    return failed;
}

static int cross_fs_rename_failure(const char* source_dir, const char* destination_dir) {
    char source[TEST_PATH_CAP];
    char destination[TEST_PATH_CAP];

    snprintf(source, sizeof source, "%s/rename-failure", source_dir);
    snprintf(destination, sizeof destination, "%s/rename-failure", destination_dir);

    (void) unlink(source);
    (void) unlink(destination);

    if (write_text(source, "new\n") != 0 || write_text(destination, "keep\n") != 0)
        return fail_case("rename failure", "fixture setup");

    reset_injection();

    rename_fail_ordinal = 2;

    int status = run_mv(source, destination);

    rename_fail_ordinal = -1;

    int failed = 0;

    if (status == 0)
        failed = fail_case("rename failure", "move unexpectedly succeeded");
    else if (!file_equals(destination, "keep\n"))
        failed = fail_case("rename failure", "destination content changed");
    else if (!is_regular_file(source))
        failed = fail_case("rename failure", "source was removed");
    else if (rename_calls != 2)
        failed = fail_case("rename failure", "expected a staged rename");
    else if (directory_has_temporary(destination_dir))
        failed = fail_case("rename failure", "temporary file left behind");

    (void) unlink(source);
    (void) unlink(destination);

    return failed;
}

static int same_fs_success(const char* source_dir) {
    char source[TEST_PATH_CAP];
    char destination[TEST_PATH_CAP];

    snprintf(source, sizeof source, "%s/same-success", source_dir);
    snprintf(destination, sizeof destination, "%s/same-success-target", source_dir);

    (void) unlink(source);
    (void) unlink(destination);

    if (write_text(source, "same\n") != 0 || write_text(destination, "old\n") != 0)
        return fail_case("same filesystem", "fixture setup");

    reset_injection();

    int status = run_mv(source, destination);

    int failed = 0;

    if (status != 0)
        failed = fail_case("same filesystem", "move failed");
    else if (!file_equals(destination, "same\n"))
        failed = fail_case("same filesystem", "destination content wrong");
    else if (!is_absent(source))
        failed = fail_case("same filesystem", "source was not removed");
    else if (rename_calls != 1)
        failed = fail_case("same filesystem", "fast rename path not used");
    else if (directory_has_temporary(source_dir))
        failed = fail_case("same filesystem", "temporary file left behind");

    (void) unlink(source);
    (void) unlink(destination);

    return failed;
}

static int same_fs_rename_failure(const char* source_dir) {
    char source[TEST_PATH_CAP];
    char destination[TEST_PATH_CAP];

    snprintf(source, sizeof source, "%s/same-failure", source_dir);
    snprintf(destination, sizeof destination, "%s/same-failure-target", source_dir);

    (void) unlink(source);
    (void) unlink(destination);

    if (write_text(source, "new\n") != 0 || write_text(destination, "old\n") != 0)
        return fail_case("same filesystem failure", "fixture setup");

    reset_injection();

    rename_fail_ordinal = 1;

    int status = run_mv(source, destination);

    rename_fail_ordinal = -1;

    int failed = 0;

    if (status == 0)
        failed = fail_case("same filesystem failure", "move unexpectedly succeeded");
    else if (!file_equals(destination, "old\n"))
        failed = fail_case("same filesystem failure", "destination content changed");
    else if (!is_regular_file(source))
        failed = fail_case("same filesystem failure", "source was removed");
    else if (rename_calls != 1)
        failed = fail_case("same filesystem failure", "fast rename path not used");

    (void) unlink(source);
    (void) unlink(destination);

    return failed;
}

static int move_into_directory(const char* source_dir, const char* destination_dir) {
    char source[TEST_PATH_CAP];
    char directory[TEST_PATH_CAP];
    char moved[TEST_PATH_CAP];

    snprintf(source, sizeof source, "%s/into-directory", source_dir);
    snprintf(directory, sizeof directory, "%s/directory-target", destination_dir);
    snprintf(moved, sizeof moved, "%s/into-directory", directory);

    (void) unlink(source);
    (void) unlink(moved);
    (void) rmdir(directory);

    if (mkdir(directory, 0755) != 0 || write_text(source, "inside\n") != 0)
        return fail_case("into directory", "fixture setup");

    reset_injection();

    int status = run_mv(source, directory);

    int failed = 0;

    if (status != 0)
        failed = fail_case("into directory", "move failed");
    else if (!file_equals(moved, "inside\n"))
        failed = fail_case("into directory", "destination content wrong");
    else if (!is_absent(source))
        failed = fail_case("into directory", "source was not removed");
    else if (rename_calls != 2)
        failed = fail_case("into directory", "expected a staged rename");
    else if (directory_has_temporary(destination_dir))
        failed = fail_case("into directory", "temporary file left behind");

    (void) unlink(moved);
    (void) unlink(source);
    (void) rmdir(directory);

    return failed;
}

static int move_onto_itself(const char* source_dir) {
    char path[TEST_PATH_CAP];

    snprintf(path, sizeof path, "%s/onto-itself", source_dir);

    (void) unlink(path);

    if (write_text(path, "self\n") != 0)
        return fail_case("onto itself", "fixture setup");

    reset_injection();

    int status = run_mv(path, path);

    int failed = 0;

    /* The standard tool diagnoses a move onto the same file and leaves it
       alone, before any rename. */
    if (status == 0)
        failed = fail_case("onto itself", "move unexpectedly succeeded");
    else if (!file_equals(path, "self\n"))
        failed = fail_case("onto itself", "file content changed");
    else if (rename_calls != 0)
        failed = fail_case("onto itself", "rename attempted for the same file");

    (void) unlink(path);

    return failed;
}

int main(void) {
    char source_dir[]      = "/tmp/astia-mv-atomic-src-XXXXXX";
    char destination_dir[] = "/dev/shm/astia-mv-atomic-dst-XXXXXX";

    if (mkdtemp(source_dir) == NULL)
        return fail("mkdtemp source");

    if (mkdtemp(destination_dir) == NULL) {
        printf("mv cross-fs test skipped: no /dev/shm\n");
        rmdir(source_dir);

        return 0;
    }

    struct stat source_info;
    struct stat destination_info;

    if (stat(source_dir, &source_info) != 0 ||
        stat(destination_dir, &destination_info) != 0 ||
        source_info.st_dev == destination_info.st_dev) {
        printf("mv cross-fs test skipped: /tmp and /dev/shm share a filesystem\n");
        rmdir(destination_dir);
        rmdir(source_dir);

        return 0;
    }

    int status = 0;

    if (cross_fs_success(source_dir, destination_dir) != 0 ||
        cross_fs_copy_failure(source_dir, destination_dir) != 0 ||
        cross_fs_rename_failure(source_dir, destination_dir) != 0 ||
        same_fs_success(source_dir) != 0 || same_fs_rename_failure(source_dir) != 0 ||
        move_into_directory(source_dir, destination_dir) != 0 ||
        move_onto_itself(source_dir) != 0)
        status = 1;

    if (directory_has_temporary(source_dir) || directory_has_temporary(destination_dir))
        status = fail("temporary file left behind");

    rmdir(destination_dir);
    rmdir(source_dir);

    return status;
}
