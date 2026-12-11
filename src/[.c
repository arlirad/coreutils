/*
 * The bracket form of test(1).  The build produces one binary per source
 * file, so this translation unit reuses test.c verbatim: its main() checks
 * the program name and requires a closing "]".
 */
#include "test.c"
