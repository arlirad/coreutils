#pragma once

/*
 * astia coreutils - shared includes.
 *
 * The helpers themselves live in libastiautils (arlirad/astiautils), which
 * the Astia sysroot installs under lib/include/astia/utils.  This header only
 * pulls them in and keeps the project's version line in one place.
 */

#include <astia/utils/args.h>
#include <astia/utils/help.h>
#include <astia/utils/io.h>
#include <astia/utils/line.h>
#include <astia/utils/stack.h>

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CU_PACKAGE "Astia coreutils"
#define CU_VERSION "0.1"

static int cu_tool_version(const char* name) {
    return cu_version(name, CU_PACKAGE, CU_VERSION);
}

/* The standard missing-operand diagnostic, shared by every tool. */
static int cu_missing_operand(const char* name) {
    cu_puts_fd(CU_STDERR, name);
    cu_puts_fd(CU_STDERR, ": missing operand\n");
    cu_try_help(name);

    return 1;
}

static int cu_missing_file_operand(const char* name) {
    cu_puts_fd(CU_STDERR, name);
    cu_puts_fd(CU_STDERR, ": missing file operand\n");
    cu_try_help(name);

    return 1;
}

static int cu_missing_destination(const char* name, const char* operand) {
    cu_puts_fd(CU_STDERR, name);
    cu_puts_fd(CU_STDERR, ": missing destination file operand after '");
    cu_puts_fd(CU_STDERR, operand);
    cu_puts_fd(CU_STDERR, "'\n");
    cu_try_help(name);

    return 1;
}
