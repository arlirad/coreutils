#include "common.h"

int main(int argc, char** argv) {
    if (argc == 2 && cu_is_help(argv[1]))
        return cu_help("clear", "", "Clear the terminal screen.");

    if (argc == 2 && cu_is_version(argv[1]))
        return cu_tool_version("clear");

    if (argc > 1)
        return cu_usage("clear", "");

    static const char sequence[] = "\x1b[H\x1b[2J";

    if (cu_write_all(CU_STDOUT, sequence, sizeof sequence - 1) < 0)
        return 1;

    return 0;
}
