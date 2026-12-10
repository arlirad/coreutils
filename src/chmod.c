#include "common.h"
#include "mode.h"
#include <sys/stat.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>

#ifndef ASTIA_CHMOD_TEST_HOOK
#define ASTIA_CHMOD_TEST_HOOK(dirfd, name, fd) \
    ((void) (dirfd), (void) (name), (void) (fd))
#endif

/* Read permission is the price of a descriptor that fchmod() accepts: the
 * libc has no O_PATH, and Linux rejects fchmod() on an O_PATH descriptor.
 * O_NONBLOCK keeps opening a FIFO from blocking the walk. */
#define CU_OPEN_FLAGS (O_RDONLY | O_CLOEXEC | O_NONBLOCK)

typedef struct {
    DIR* directory;
    int  fd;
} chmod_frame;

static int close_with_error(int fd, int saved_errno) {
    close(fd);

    errno = saved_errno;

    return cu_error("chmod", strerror(errno));
}

/* Change the node the descriptor is bound to, never a pathname that may have
 * been replaced since the walk classified it.  The descriptor is always
 * consumed: a directory adopts it through fdopendir(), everything else is
 * closed before returning. */
static int change_descriptor(int fd, const char* mode_text, int recursive,
                             cu_stack* frames) {
    struct stat info;

    if (fstat(fd, &info) < 0)
        return close_with_error(fd, errno);

    if (S_ISLNK(info.st_mode)) {
        close(fd);

        return 0;
    }

    mode_t mode;

    if (cu_parse_mode(mode_text, info.st_mode & CU_PERMS, S_ISDIR(info.st_mode), &mode) !=
        0) {
        close(fd);

        return cu_error("chmod", "invalid mode");
    }

    int status = 0;

    if (fchmod(fd, mode) < 0)
        status = cu_error("chmod", strerror(errno));

    if (!recursive || !S_ISDIR(info.st_mode)) {
        close(fd);

        return status;
    }

    DIR* directory = fdopendir(fd);
    if (directory == 0)
        return status | close_with_error(fd, errno);

    chmod_frame frame = {directory, fd};

    if (cu_stack_push(frames, &frame) < 0) {
        closedir(directory);

        return status | cu_error("chmod", "out of memory");
    }

    return status;
}

static int open_operand(const char* path) {
    int fd = open(path, CU_OPEN_FLAGS);

    /* The Astia VFS requires O_DIRECTORY for a directory, but the operand
     * type is not known before opening. */
    if (fd < 0 && errno == EISDIR)
        fd = open(path, CU_OPEN_FLAGS | O_DIRECTORY);

    return fd;
}

static int change_tree(const char* path, const char* mode_text, int recursive) {
    cu_stack frames;

    cu_stack_init(&frames, sizeof(chmod_frame));

    int status = 0;

    int root = open_operand(path);

    if (root < 0)
        status = cu_error("chmod", strerror(errno));
    else
        status = change_descriptor(root, mode_text, recursive, &frames);

    while (frames.count != 0) {
        chmod_frame* frame = (chmod_frame*) cu_stack_top(&frames);

        errno = 0;

        struct dirent* entry = readdir(frame->directory);

        if (entry == 0) {
            if (errno != 0)
                status |= cu_error("chmod", strerror(errno));

            closedir(frame->directory);
            cu_stack_pop(&frames);

            continue;
        }

        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;

        struct stat pending;

        if (fstatat(frame->fd, entry->d_name, &pending, AT_SYMLINK_NOFOLLOW) < 0) {
            status |= cu_error("chmod", strerror(errno));

            continue;
        }

        /* The documented policy is to leave symbolic links alone.  The
         * classification only picks the open flags; the descriptor that
         * follows decides what is actually changed. */
        if (S_ISLNK(pending.st_mode))
            continue;

        int flags = CU_OPEN_FLAGS | O_NOFOLLOW;

        if (S_ISDIR(pending.st_mode))
            flags |= O_DIRECTORY;

        int child = openat(frame->fd, entry->d_name, flags);
        if (child < 0) {
            if (errno != ELOOP)
                status |= cu_error("chmod", strerror(errno));

            continue;
        }

        ASTIA_CHMOD_TEST_HOOK(frame->fd, entry->d_name, child);

        status |= change_descriptor(child, mode_text, recursive, &frames);
    }

    cu_stack_destroy(&frames);

    return status;
}

int main(int argc, char** argv) {
    cu_args args;

    cu_args_init(&args, argc, argv);

    int recursive = 0;

    const char* mode = 0;

    int operands = 0;
    int status   = 0;

    const char* value;

    while ((value = cu_args_next(&args)) != 0) {
        if (cu_is_help(value))
            return cu_help("chmod", "[-R] MODE FILE...",
                           "Change file mode bits; -R changes directory trees.");

        if (cu_is_version(value))
            return cu_version("chmod");

        if (args.options && cu_arg_is(value, "-R", "--recursive")) {
            recursive = 1;

            continue;
        }

        if (args.options && value[0] == '-') {
            mode_t ignored;

            if (mode != 0 || cu_parse_mode(value, 0, 0, &ignored) != 0)
                return cu_error("chmod", "unknown option");
        }

        if (mode == 0) {
            mode = value;

            continue;
        }

        ++operands;

        if (change_tree(value, mode, recursive) != 0)
            status = 1;
    }

    if (mode == 0 || operands == 0)
        return cu_usage("chmod", "[-R] MODE FILE...");

    return status;
}
