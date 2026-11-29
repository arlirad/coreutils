#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define CAPTURE_MAX (PATH_MAX * 2)

static int           failures;
static unsigned long requests[32];
static int           request_count;
static int           first_erange;
static int           always_erange;
static char          fake_path[PATH_MAX * 2];
static char          captured_stdout[CAPTURE_MAX + 1];
static char          captured_stderr[CAPTURE_MAX + 1];
static size_t        captured_stdout_length;
static size_t        captured_stderr_length;

#define CHECK(condition)                                                \
    do {                                                                \
        if (!(condition)) {                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                 \
        }                                                               \
    } while (0)

int cu_pwd_main(int argc, char** argv);

char* pwd_test_getcwd(char* buffer, unsigned long length) {
    if (request_count < (int) (sizeof requests / sizeof requests[0]))
        requests[request_count] = length;

    ++request_count;

    if (always_erange || (first_erange && request_count == 1)) {
        errno = ERANGE;

        return NULL;
    }

    size_t needed = strlen(fake_path) + 1;
    if (needed > length) {
        errno = ERANGE;

        return NULL;
    }

    memcpy(buffer, fake_path, needed);

    return buffer;
}

static long capture(char* sink, size_t* used, const void* data, unsigned long count) {
    if (*used + count > CAPTURE_MAX)
        return -1;

    memcpy(sink + *used, data, count);

    *used += count;
    sink[*used] = '\0';

    return (long) count;
}

long pwd_test_write(int fd, const void* data, unsigned long count) {
    if (fd == 1)
        return capture(captured_stdout, &captured_stdout_length, data, count);

    if (fd == 2)
        return capture(captured_stderr, &captured_stderr_length, data, count);

    errno = EBADF;

    return -1;
}

static void reset(void) {
    request_count = 0;
    first_erange  = 0;
    always_erange = 0;

    captured_stdout_length = 0;
    captured_stderr_length = 0;
    captured_stdout[0]     = '\0';
    captured_stderr[0]     = '\0';
}

static void set_path(size_t length) {
    fake_path[0] = '/';

    memset(fake_path + 1, 'a', length - 1);

    fake_path[length] = '\0';
}

static int run_pwd(void) {
    char* argv[] = {"pwd", NULL};

    return cu_pwd_main(1, argv);
}

static int output_is_path(size_t length) {
    return captured_stdout_length == length + 1 &&
           memcmp(captured_stdout, fake_path, length) == 0 &&
           captured_stdout[length] == '\n';
}

static void test_path_300(void) {
    reset();
    set_path(300);

    CHECK(run_pwd() == 0);
    CHECK(output_is_path(300));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 1 && requests[0] == PATH_MAX);
}

static void test_path_max_minus_one(void) {
    reset();
    set_path(PATH_MAX - 1);

    CHECK(run_pwd() == 0);
    CHECK(output_is_path(PATH_MAX - 1));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 1 && requests[0] == PATH_MAX);
}

static void test_erange_retry(void) {
    reset();
    set_path(10);

    first_erange = 1;

    CHECK(run_pwd() == 0);
    CHECK(output_is_path(10));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 2);
    CHECK(requests[0] == PATH_MAX);
    CHECK(requests[1] == 2 * PATH_MAX);
}

static void test_beyond_cap(void) {
    reset();

    always_erange = 1;

    CHECK(run_pwd() == 1);
    CHECK(captured_stdout_length == 0);
    CHECK(strcmp(captured_stderr, "pwd: File name too long\n") == 0);
    CHECK(request_count > 0 && request_count <= 8);
    CHECK(requests[request_count - 1] == 4 * PATH_MAX);
}

int main(void) {
    test_path_300();
    test_path_max_minus_one();
    test_erange_retry();
    test_beyond_cap();

    if (failures != 0)
        return 1;

    printf("pwd cwd tests ok\n");

    return 0;
}
