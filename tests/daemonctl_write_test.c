#include "../../../libc/include/daemon_protocol.h"
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int cu_daemonctl_main(int argc, char** argv);

enum {
    WRITE_OK,
    WRITE_FAIL_EIO,
    WRITE_FAIL_EPIPE,
    WRITE_FAIL_ZERO,
    WRITE_PARTIAL_THEN_FAIL
};

typedef struct {
    char   data[DAEMON_RESPONSE_MAX];
    size_t length;
} capture_buffer;

static capture_buffer stdout_capture;
static size_t         stdout_calls;
static capture_buffer stderr_capture;
static int            write_mode;

static void capture_append(capture_buffer* capture, const void* data, size_t size) {
    size_t room = sizeof capture->data - 1 - capture->length;

    if (size > room)
        size = room;

    memcpy(capture->data + capture->length, data, size);

    capture->length += size;
    capture->data[capture->length] = '\0';
}

ssize_t daemonctl_test_write(int fd, const void* data, size_t length) {
    if (fd == 2) {
        capture_append(&stderr_capture, data, length);

        return (ssize_t) length;
    }

    if (fd != 1)
        return write(fd, data, length);

    ++stdout_calls;

    switch (write_mode) {
    case WRITE_FAIL_EIO:
        errno = EIO;

        return -1;
    case WRITE_FAIL_EPIPE:
        errno = EPIPE;

        return -1;
    case WRITE_FAIL_ZERO:
        errno = 0;

        return 0;
    case WRITE_PARTIAL_THEN_FAIL:
        if (stdout_calls == 1 && length != 0) {
            size_t partial = length - 1;

            capture_append(&stdout_capture, data, partial);

            return (ssize_t) partial;
        }

        errno = EIO;

        return -1;
    default:
        capture_append(&stdout_capture, data, length);

        return (ssize_t) length;
    }
}

static int listen_at(const char* path) {
    struct sockaddr_un address;

    size_t path_length = strlen(path);

    if (path_length >= sizeof address.sun_path)
        return -1;

    (void) unlink(path);

    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0)
        return -1;

    memset(&address, 0, sizeof address);

    address.sun_family = AF_UNIX;

    memcpy(address.sun_path, path, path_length + 1);

    unsigned int length =
        (unsigned int) (offsetof(struct sockaddr_un, sun_path) + path_length);

    if (bind(listener, (struct sockaddr*) &address, length) != 0 ||
        listen(listener, 1) != 0) {
        close(listener);

        return -1;
    }

    return listener;
}

static int serve_reply(int listener, const char* request) {
    char   buffer[DAEMON_PROTOCOL_MAX];
    size_t length = 0;

    int client = accept(listener, NULL, NULL);
    if (client < 0)
        return 1;

    while (length + 1 < sizeof buffer) {
        ssize_t got = read(client, buffer + length, sizeof buffer - 1 - length);

        if (got < 0 && errno == EINTR)
            continue;

        if (got <= 0)
            break;

        length += (size_t) got;

        if (memchr(buffer, '\n', length) != NULL)
            break;
    }

    int matched = length == strlen(request) && memcmp(buffer, request, length) == 0;

    const char* response = "OK hello\n";

    size_t remaining = strlen(response);

    while (remaining != 0) {
        ssize_t written = write(client, response, remaining);

        if (written < 0 && errno == EINTR)
            continue;

        if (written <= 0)
            break;

        response += written;
        remaining -= (size_t) written;
    }

    close(client);

    return matched ? 0 : 1;
}

typedef struct {
    const char* name;
    int         mode;
    int         expected_status;
    const char* expected_stdout;
    const char* expected_stderr;
    size_t      expected_calls;
} write_case;

static int run_case(int listener, const write_case* test) {
    stdout_capture.length  = 0;
    stdout_capture.data[0] = '\0';
    stdout_calls           = 0;
    stderr_capture.length  = 0;
    stderr_capture.data[0] = '\0';
    write_mode             = test->mode;

    pid_t server = fork();
    if (server < 0) {
        printf("%s: fork failed\n", test->name);

        return 1;
    }

    if (server == 0)
        _Exit(serve_reply(listener, "STATUS\n"));

    char* argv[] = {"daemonctl", "status"};

    int status = cu_daemonctl_main(2, argv);

    write_mode = WRITE_OK;

    int server_status = 0;

    if (waitpid(server, &server_status, 0) != server || !WIFEXITED(server_status) ||
        WEXITSTATUS(server_status) != 0) {
        printf("%s: daemon server failed\n", test->name);

        return 1;
    }

    if (status != test->expected_status) {
        printf("%s: status %d, expected %d\n", test->name, status, test->expected_status);

        return 1;
    }

    if (stdout_capture.length != strlen(test->expected_stdout) ||
        memcmp(stdout_capture.data, test->expected_stdout, stdout_capture.length) != 0) {
        printf("%s: unexpected stdout (%s)\n", test->name, stdout_capture.data);

        return 1;
    }

    if (strstr(stderr_capture.data, test->expected_stderr) == NULL) {
        printf("%s: missing stderr report\n", test->name);

        return 1;
    }

    if (stdout_calls != test->expected_calls) {
        printf("%s: %zu stdout writes, expected %zu\n", test->name, stdout_calls,
               test->expected_calls);

        return 1;
    }

    return 0;
}

int main(void) {
    int listener = listen_at(DAEMON_SOCKET_PATH);
    if (listener < 0) {
        printf("daemonctl write test failed: listen\n");

        return 1;
    }

    write_case cases[] = {
        {"success", WRITE_OK, 0, "hello\n", "", 1},
        {"eio", WRITE_FAIL_EIO, 1, "", "daemonctl: Input/output error", 1},
        {"epipe", WRITE_FAIL_EPIPE, 1, "", "daemonctl: Broken pipe", 1},
        {"zero progress", WRITE_FAIL_ZERO, 1, "", "daemonctl: Broken pipe", 1},
        {"partial then failure", WRITE_PARTIAL_THEN_FAIL, 1, "hello",
         "daemonctl: Input/output error", 2},
    };

    int status = 0;

    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        if (run_case(listener, &cases[i]) != 0) {
            status = 1;

            break;
        }
    }

    close(listener);
    (void) unlink(DAEMON_SOCKET_PATH);

    if (status == 0)
        printf("daemonctl write tests ok\n");

    return status;
}
