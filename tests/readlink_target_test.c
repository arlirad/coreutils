#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#define TEST_MAX_CAPACITY (4u * PATH_MAX)
#define CAPTURE_MAX (TEST_MAX_CAPACITY + 2)

static int           failures;
static unsigned long requests[16];
static int           request_count;
static long          target_length;
static int           erange_mode;
static int           first_erange;
static int           always_erange;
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

int cu_readlink_main(int argc, char** argv);

long readlink_test_readlink(const char* path, char* buffer, unsigned long capacity) {
    (void) path;

    if (request_count < (int) (sizeof requests / sizeof requests[0]))
        requests[request_count] = capacity;

    ++request_count;

    if (always_erange || (first_erange && request_count == 1)) {
        errno = ERANGE;

        return -1;
    }

    if ((unsigned long) target_length >= capacity) {
        if (erange_mode) {
            errno = ERANGE;

            return -1;
        }

        memset(buffer, 'a', capacity);

        return (long) capacity;
    }

    memset(buffer, 'a', (size_t) target_length);

    return target_length;
}

static long capture(char* sink, size_t* used, const void* data, unsigned long count) {
    if (*used + count > CAPTURE_MAX)
        return -1;

    memcpy(sink + *used, data, count);

    *used += count;
    sink[*used] = '\0';

    return (long) count;
}

long readlink_test_write(int fd, const void* data, unsigned long count) {
    if (fd == 1)
        return capture(captured_stdout, &captured_stdout_length, data, count);

    if (fd == 2)
        return capture(captured_stderr, &captured_stderr_length, data, count);

    errno = EBADF;

    return -1;
}

static void reset(void) {
    request_count = 0;
    erange_mode   = 0;
    first_erange  = 0;
    always_erange = 0;

    captured_stdout_length = 0;
    captured_stderr_length = 0;
    captured_stdout[0]     = '\0';
    captured_stderr[0]     = '\0';
}

static int run_readlink(void) {
    char* argv[] = {"readlink", "/link", NULL};

    return cu_readlink_main(2, argv);
}

static int output_is_target(long length) {
    if (captured_stdout_length != (size_t) length + 1)
        return 0;

    for (long index = 0; index < length; ++index) {
        if (captured_stdout[index] != 'a')
            return 0;
    }

    return captured_stdout[length] == '\n';
}

static void test_short_target(void) {
    reset();

    target_length = 11;

    CHECK(run_readlink() == 0);
    CHECK(output_is_target(11));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 1 && requests[0] == PATH_MAX);
}

static void test_target_300(void) {
    reset();

    target_length = 300;

    CHECK(run_readlink() == 0);
    CHECK(output_is_target(300));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 1 && requests[0] == PATH_MAX);
}

static void test_target_path_max_minus_one(void) {
    reset();

    target_length = PATH_MAX - 1;

    CHECK(run_readlink() == 0);
    CHECK(output_is_target(PATH_MAX - 1));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 1 && requests[0] == PATH_MAX);
}

static void test_truncating_readlink_grows(void) {
    reset();

    target_length = TEST_MAX_CAPACITY - 1;

    CHECK(run_readlink() == 0);
    CHECK(output_is_target(TEST_MAX_CAPACITY - 1));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 3);
    CHECK(requests[0] == PATH_MAX);
    CHECK(requests[1] == 2 * PATH_MAX);
    CHECK(requests[2] == TEST_MAX_CAPACITY);
}

static void test_erange_readlink_grows(void) {
    reset();

    erange_mode   = 1;
    target_length = TEST_MAX_CAPACITY - 1;

    CHECK(run_readlink() == 0);
    CHECK(output_is_target(TEST_MAX_CAPACITY - 1));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 3);
    CHECK(requests[0] == PATH_MAX);
    CHECK(requests[1] == 2 * PATH_MAX);
    CHECK(requests[2] == TEST_MAX_CAPACITY);
}

static void test_forced_erange_retry(void) {
    reset();

    first_erange  = 1;
    target_length = 10;

    CHECK(run_readlink() == 0);
    CHECK(output_is_target(10));
    CHECK(captured_stderr_length == 0);
    CHECK(request_count == 2);
    CHECK(requests[0] == PATH_MAX);
    CHECK(requests[1] == 2 * PATH_MAX);
}

static void test_beyond_cap(void) {
    reset();

    target_length = TEST_MAX_CAPACITY;

    CHECK(run_readlink() == 1);
    CHECK(captured_stdout_length == 0);
    CHECK(strcmp(captured_stderr, "readlink: /link: File name too long\n") == 0);
    CHECK(request_count == 3);
    CHECK(requests[request_count - 1] == TEST_MAX_CAPACITY);
}

static void test_far_beyond_cap(void) {
    reset();

    erange_mode   = 1;
    target_length = TEST_MAX_CAPACITY + 100;

    CHECK(run_readlink() == 1);
    CHECK(captured_stdout_length == 0);
    CHECK(strcmp(captured_stderr, "readlink: /link: File name too long\n") == 0);
    CHECK(request_count == 3);
    CHECK(requests[request_count - 1] == TEST_MAX_CAPACITY);
}

static void test_always_erange(void) {
    reset();

    always_erange = 1;

    CHECK(run_readlink() == 1);
    CHECK(captured_stdout_length == 0);
    CHECK(strcmp(captured_stderr, "readlink: /link: File name too long\n") == 0);
    CHECK(request_count == 3);
    CHECK(requests[request_count - 1] == TEST_MAX_CAPACITY);
}

int main(void) {
    test_short_target();
    test_target_300();
    test_target_path_max_minus_one();
    test_truncating_readlink_grows();
    test_erange_readlink_grows();
    test_forced_erange_retry();
    test_beyond_cap();
    test_far_beyond_cap();
    test_always_erange();

    if (failures != 0)
        return 1;

    printf("readlink target tests ok\n");

    return 0;
}
