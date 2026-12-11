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
