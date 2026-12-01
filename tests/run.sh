#!/bin/sh
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
out=${COREUTILS_TEST_BUILD:-$root/utils/coreutils/tests/build}
sysroot=${ASTIA_SYSROOT:-/tmp/astia-zsh-build/sysroot}
crt0=${ASTIA_CRT0:-/tmp/astia-zsh-build/astia/image/crt0.o}
kernel=${ASTIA_KERNEL:-$root/kernel/build-tests/src/astiakrn_runtime}
kernel_build=$(CDPATH= cd -- "$(dirname -- "$kernel")/.." && pwd)
clang=${CLANG:-clang}
qemu=${QEMU:-qemu-system-x86_64}
cpio=${ASTIA_CPIO:-cpio}
target=x86_64-unknown-elf
qemu_timeout_seconds=600
expected_qemu_status=1
resource=$($clang --target=$target -print-resource-dir)

command -v "$qemu" >/dev/null 2>&1 || {
    echo "QEMU executable not found: $qemu" >&2
    exit 1
}
command -v timeout >/dev/null 2>&1 || {
    echo "timeout command not found (required for the regression test)" >&2
    exit 1
}
command -v "$cpio" >/dev/null 2>&1 || {
    echo "cpio executable not found: $cpio" >&2
    exit 1
}

rm -rf "$out"
mkdir -p "$out/bin" "$out/root/bin" "$out/root/sbin"
ASTIA_SYSROOT="$sysroot" ASTIA_CRT0="$crt0" COREUTILS_BUILD="$out" \
    "$root/utils/coreutils/build.sh"
mkdir -p "$out/host"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/ls_layout_test.c" -o "$out/host/ls_layout_test"
"$out/host/ls_layout_test"
$clang -std=c11 -Wall -Wextra -Werror -D_DEFAULT_SOURCE \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/ls_mode_test.c" \
    -o "$out/host/ls_mode_test"
"$out/host/ls_mode_test"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/grep_regex_test.c" -o "$out/host/grep_regex_test"
"$out/host/grep_regex_test"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/daemonctl_path_test.c" -o "$out/host/daemonctl_path_test"
"$out/host/daemonctl_path_test"
daemonctl_socket=$out/host/daemonctl_test.sock
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I "$root/utils/coreutils/src" \
    -idirafter "$root/libc/include" \
    -Dmain=cu_daemonctl_main -Dwrite=daemonctl_test_write \
    -DDAEMON_SOCKET_PATH="\"$daemonctl_socket\"" \
    -DDAEMON_SOCKET_FALLBACK="\"$daemonctl_socket\"" \
    -c "$root/utils/coreutils/src/daemonctl.c" -o "$out/host/daemonctl_write.o"
$clang -std=c11 -Wall -Wextra -Werror \
    -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -I "$root/utils/coreutils/src" \
    -idirafter "$root/libc/include" \
    -DDAEMON_SOCKET_PATH="\"$daemonctl_socket\"" \
    -DDAEMON_SOCKET_FALLBACK="\"$daemonctl_socket\"" \
    "$root/utils/coreutils/tests/daemonctl_write_test.c" "$out/host/daemonctl_write.o" \
    -o "$out/host/daemonctl_write_test"
"$out/host/daemonctl_write_test"
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -Dmain=cu_touch_main -Dutimensat=cu_test_utimensat \
    -I "$root/utils/coreutils/src" -c "$root/utils/coreutils/src/touch.c" \
    -o "$out/host/touch_times_touch.o"
$clang -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/touch_times_test.c" \
    "$out/host/touch_times_touch.o" -o "$out/host/touch_times_test"
"$out/host/touch_times_test"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/sort_growth_test.c" -o "$out/host/sort_growth_test"
"$out/host/sort_growth_test"
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -fsanitize=address,undefined \
    -fno-sanitize-recover=all -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/src/sort.c" -o "$out/host/sort_sanitize"
printf 'b\na\nb\n' | "$out/host/sort_sanitize" -u >"$out/host/sort_unique_interleaved.out"
printf 'a\nb\n' >"$out/host/sort_unique_interleaved.expected"
cmp "$out/host/sort_unique_interleaved.expected" "$out/host/sort_unique_interleaved.out"
printf 'delta\nalpha\ncharlie\nbravo\nalpha\ndelta\n' | \
    "$out/host/sort_sanitize" -u >"$out/host/sort_unique_scattered.out"
printf 'alpha\nbravo\ncharlie\ndelta\n' >"$out/host/sort_unique_scattered.expected"
cmp "$out/host/sort_unique_scattered.expected" "$out/host/sort_unique_scattered.out"
printf 'a\000c\na\000b\n' | "$out/host/sort_sanitize" >"$out/host/sort_nul_order.out"
printf 'a\000b\na\000c\n' >"$out/host/sort_nul_order.expected"
cmp "$out/host/sort_nul_order.expected" "$out/host/sort_nul_order.out"
printf 'a\000b\na\000z\na\000b\na\n' | \
    "$out/host/sort_sanitize" -u >"$out/host/sort_nul_unique.out"
printf 'a\na\000b\na\000z\n' >"$out/host/sort_nul_unique.expected"
cmp "$out/host/sort_nul_unique.expected" "$out/host/sort_nul_unique.out"
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function -I "$root/utils/coreutils/src" \
    -Dmain=cu_tee_main -c "$root/utils/coreutils/src/tee.c" -o "$out/host/tee_eintr_tee.o"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/tee_eintr_test.c" "$out/host/tee_eintr_tee.o" \
    -o "$out/host/tee_eintr_test"
"$out/host/tee_eintr_test"
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" -Dmain=head_main \
    -Dwrite=head_test_write -c "$root/utils/coreutils/src/head.c" \
    -o "$out/host/head_write_head.o"
$clang -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/head_write_test.c" \
    "$out/host/head_write_head.o" -o "$out/host/head_write_test"
"$out/host/head_write_test"

# wc: only the exact operand "-" selects standard input; a one-character
# filename is opened as a file.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/src/wc.c" -o "$out/host/wc"
mkdir -p "$out/host/wc_one" "$out/host/wc_missing"
printf 'one\n' >"$out/host/wc_one/a"
(cd "$out/host/wc_one" && "$out/host/wc" a) >"$out/host/wc_one.out"
printf '1 1 4 a\n' >"$out/host/wc_one.expected"
cmp "$out/host/wc_one.expected" "$out/host/wc_one.out"
if (cd "$out/host/wc_missing" && printf 'stdin\n' | "$out/host/wc" a) \
    >"$out/host/wc_missing.out" 2>"$out/host/wc_missing.err"; then
    echo "wc accepted a missing one-character file" >&2
    exit 1
fi
grep -qF 'wc: a' "$out/host/wc_missing.err"
test ! -s "$out/host/wc_missing.out"
printf 'dash\n' | "$out/host/wc" - >"$out/host/wc_dash.out"
printf '1 1 5 -\n' >"$out/host/wc_dash.expected"
cmp "$out/host/wc_dash.expected" "$out/host/wc_dash.out"
printf 'bare\n' | "$out/host/wc" >"$out/host/wc_bare.out"
printf '1 1 5\n' >"$out/host/wc_bare.expected"
cmp "$out/host/wc_bare.expected" "$out/host/wc_bare.out"

# wc -w: the C locale counts vertical tab and form feed as white space, just
# like space, tab, newline, and carriage return.
printf 'a\vb\f c\n' | "$out/host/wc" -w >"$out/host/wc_words_issue.out"
printf '3\n' >"$out/host/wc_words_issue.expected"
cmp "$out/host/wc_words_issue.expected" "$out/host/wc_words_issue.out"
for wc_separator in 'a\vb:1 2 4' 'a\fb:1 2 4' 'a\rb:1 2 4' \
    'a\vb\fc\rd e\tf\ng:2 7 14'; do
    printf '%b\n' "${wc_separator%%:*}" | "$out/host/wc" >"$out/host/wc_separator.out"
    printf '%s\n' "${wc_separator#*:}" >"$out/host/wc_separator.expected"
    cmp "$out/host/wc_separator.expected" "$out/host/wc_separator.out"
done

# cat: -- ends option parsing, so following operands are literal file names,
# including -- and names that look like options; - always means stdin, and a
# bare -- with no operands still reads stdin.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/src/cat.c" -o "$out/host/cat"
cat_dash_root=$out/host/cat_dash
rm -rf "$cat_dash_root"
mkdir -p "$cat_dash_root"
printf 'dash file\n' >"$cat_dash_root/-file"
printf 'dashdash file\n' >"$cat_dash_root/--"
printf 'help file\n' >"$cat_dash_root/--help"
printf 'dash name\n' >"$cat_dash_root/-"
(cd "$cat_dash_root" && "$out/host/cat" -- -file) >"$out/host/cat_dash_file.out"
printf 'dash file\n' >"$out/host/cat_dash_file.expected"
cmp "$out/host/cat_dash_file.expected" "$out/host/cat_dash_file.out"
(cd "$cat_dash_root" && "$out/host/cat" -- --) >"$out/host/cat_dash_dashdash.out"
printf 'dashdash file\n' >"$out/host/cat_dash_dashdash.expected"
cmp "$out/host/cat_dash_dashdash.expected" "$out/host/cat_dash_dashdash.out"
(cd "$cat_dash_root" && "$out/host/cat" -- --help) >"$out/host/cat_dash_help.out"
printf 'help file\n' >"$out/host/cat_dash_help.expected"
cmp "$out/host/cat_dash_help.expected" "$out/host/cat_dash_help.out"
(cd "$cat_dash_root" && printf 'stdin\n' | "$out/host/cat" -- -) \
    >"$out/host/cat_dash_stdin.out"
printf 'stdin\n' >"$out/host/cat_dash_stdin.expected"
cmp "$out/host/cat_dash_stdin.expected" "$out/host/cat_dash_stdin.out"
(cd "$cat_dash_root" && "$out/host/cat" ./-) >"$out/host/cat_dash_literal.out"
printf 'dash name\n' >"$out/host/cat_dash_literal.expected"
cmp "$out/host/cat_dash_literal.expected" "$out/host/cat_dash_literal.out"
(cd "$cat_dash_root" && printf 'stdin\n' | "$out/host/cat" - -- -) \
    >"$out/host/cat_dash_mix.out"
printf 'stdin\n' >"$out/host/cat_dash_mix.expected"
cmp "$out/host/cat_dash_mix.expected" "$out/host/cat_dash_mix.out"
(cd "$cat_dash_root" && printf 'bare\n' | "$out/host/cat" --) \
    >"$out/host/cat_dash_only.out"
printf 'bare\n' >"$out/host/cat_dash_only.expected"
cmp "$out/host/cat_dash_only.expected" "$out/host/cat_dash_only.out"
status=0
(cd "$cat_dash_root" && "$out/host/cat" -- -missing --) \
    >"$out/host/cat_dash_missing.out" 2>"$out/host/cat_dash_missing.err" || status=$?
test "$status" -eq 1
printf 'dashdash file\n' >"$out/host/cat_dash_missing.expected"
cmp "$out/host/cat_dash_missing.expected" "$out/host/cat_dash_missing.out"
grep -qF 'cat: -missing' "$out/host/cat_dash_missing.err"
rm -rf "$cat_dash_root"

$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/src/grep.c" \
    -o "$out/host/grep"
grep_root="$out/host/grep_prefix"
mkdir -p "$grep_root"
printf 'hit\n' >"$grep_root/a"
printf 'hit\n' >"$grep_root/b"
(cd "$grep_root" && "$out/host/grep" -n hit a b) >"$out/host/grep_numbered_files.out"
printf 'a:1:hit\nb:1:hit\n' >"$out/host/grep_numbered_files.expected"
cmp "$out/host/grep_numbered_files.expected" "$out/host/grep_numbered_files.out"
(cd "$grep_root" && "$out/host/grep" -n hit a) >"$out/host/grep_numbered_one.out"
printf '1:hit\n' >"$out/host/grep_numbered_one.expected"
cmp "$out/host/grep_numbered_one.expected" "$out/host/grep_numbered_one.out"
(cd "$grep_root" && "$out/host/grep" -Hn hit a) >"$out/host/grep_forced_name.out"
printf 'a:1:hit\n' >"$out/host/grep_forced_name.expected"
cmp "$out/host/grep_forced_name.expected" "$out/host/grep_forced_name.out"
(cd "$grep_root" && "$out/host/grep" -hn hit a b) >"$out/host/grep_hidden_name.out"
printf '1:hit\n1:hit\n' >"$out/host/grep_hidden_name.expected"
cmp "$out/host/grep_hidden_name.expected" "$out/host/grep_hidden_name.out"
status=0
(cd "$grep_root" && "$out/host/grep" -n hit a) >/dev/null || status=$?
test "$status" -eq 0
status=0
(cd "$grep_root" && "$out/host/grep" -n missing a) >/dev/null || status=$?
test "$status" -eq 1
status=0
(cd "$grep_root" && "$out/host/grep" -n hit a missing) >/dev/null 2>&1 || status=$?
test "$status" -eq 2

$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/src/env.c" \
    -o "$out/host/env"
if "$out/host/env" /no/such/command 2>"$out/host/env_missing.err"; then
    echo "env accepted a missing command" >&2
    exit 1
else
    status=$?
fi
test "$status" -eq 127
status=0
"$out/host/env" --bad 2>"$out/host/env_bad_option.err" || status=$?
test "$status" -eq 125
printf 'not executable\n' >"$out/host/env_noexec"
chmod 0644 "$out/host/env_noexec"
if "$out/host/env" "$out/host/env_noexec" 2>"$out/host/env_noexec.err"; then
    echo "env accepted a non-executable command" >&2
    exit 1
else
    status=$?
fi
test "$status" -eq 126
status=0
"$out/host/env" false || status=$?
test "$status" -eq 1

# cut -d takes exactly one byte, or one of the \t, \n, and \\ escapes. A
# multi-byte argument is rejected instead of silently using its first byte.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/src/cut.c" \
    -o "$out/host/cut"
printf 'one,two,three\n' | "$out/host/cut" -d ',' -f 2 >"$out/host/cut_comma.out"
printf 'two\n' >"$out/host/cut_comma.expected"
cmp "$out/host/cut_comma.expected" "$out/host/cut_comma.out"
printf 'one:two:three\n' | "$out/host/cut" -d ':' -f 1 >"$out/host/cut_first.out"
printf 'one\n' >"$out/host/cut_first.expected"
cmp "$out/host/cut_first.expected" "$out/host/cut_first.out"
printf 'one\ttwo\n' | "$out/host/cut" -d '\t' -f 2 >"$out/host/cut_tab_escape.out"
printf 'two\n' >"$out/host/cut_tab_escape.expected"
cmp "$out/host/cut_tab_escape.expected" "$out/host/cut_tab_escape.out"
printf 'one\ttwo\n' | "$out/host/cut" -d "$(printf '\t')" -f 2 \
    >"$out/host/cut_tab_literal.out"
printf 'two\n' >"$out/host/cut_tab_literal.expected"
cmp "$out/host/cut_tab_literal.expected" "$out/host/cut_tab_literal.out"
printf 'one\ntwo\n' | "$out/host/cut" -d '\n' -f 1 >"$out/host/cut_newline.out"
printf 'one\ntwo\n' >"$out/host/cut_newline.expected"
cmp "$out/host/cut_newline.expected" "$out/host/cut_newline.out"
printf 'one\251two\n' | "$out/host/cut" -d "$(printf '\251')" -f 2 \
    >"$out/host/cut_single_byte.out"
printf 'two\n' >"$out/host/cut_single_byte.expected"
cmp "$out/host/cut_single_byte.expected" "$out/host/cut_single_byte.out"
for cut_delimiter_value in '::' 'ab' '' "$(printf '\303\251')"; do
    if printf 'one:two\n' | "$out/host/cut" -d "$cut_delimiter_value" -f 1 \
        >"$out/host/cut_bad.out" 2>"$out/host/cut_bad.err"; then
        echo "cut accepted an invalid delimiter" >&2
        exit 1
    else
        status=$?
    fi
    test "$status" -eq 1
    test ! -s "$out/host/cut_bad.out"
    grep -qF 'cut: the delimiter must be a single character' "$out/host/cut_bad.err"
done

# cut -f accepts field numbers above the old fixed limit of 64.  Build a
# 1000-field line once and select from it at several points, including field
# 65 alone (the regression) and a range that crosses 64.
cut_wide=$out/host/cut_wide
cut_field=1
: >"$cut_wide.in"
while [ "$cut_field" -le 1000 ]; do
    if [ "$cut_field" -gt 1 ]; then
        printf ':' >>"$cut_wide.in"
    fi
    printf '%s' "$cut_field" >>"$cut_wide.in"
    cut_field=$((cut_field + 1))
done
printf '\n' >>"$cut_wide.in"
"$out/host/cut" -d ':' -f 100 <"$cut_wide.in" >"$cut_wide.100.out"
printf '100\n' >"$cut_wide.100.expected"
cmp "$cut_wide.100.expected" "$cut_wide.100.out"
"$out/host/cut" -d ':' -f 1000 <"$cut_wide.in" >"$cut_wide.1000.out"
printf '1000\n' >"$cut_wide.1000.expected"
cmp "$cut_wide.1000.expected" "$cut_wide.1000.out"
"$out/host/cut" -d ':' -f 65 <"$cut_wide.in" >"$cut_wide.65.out"
printf '65\n' >"$cut_wide.65.expected"
cmp "$cut_wide.65.expected" "$cut_wide.65.out"
"$out/host/cut" -d ':' -f 63-66 <"$cut_wide.in" >"$cut_wide.cross.out"
printf '63:64:65:66\n' >"$cut_wide.cross.expected"
cmp "$cut_wide.cross.expected" "$cut_wide.cross.out"
"$out/host/cut" -d ':' -f 1-1000 <"$cut_wide.in" >"$cut_wide.all.out"
cmp "$cut_wide.in" "$cut_wide.all.out"
printf 'one:two:three:four:five\n' |
    "$out/host/cut" -d ':' -f 1,3,5 >"$cut_wide.list.out"
printf 'one:three:five\n' >"$cut_wide.list.expected"
cmp "$cut_wide.list.expected" "$cut_wide.list.out"
if "$out/host/cut" -d ':' -f 999999999999999999999999 <"$cut_wide.in" \
    >"$cut_wide.large.out" 2>"$cut_wide.large.err"; then
    echo "cut accepted a field number that overflows" >&2
    exit 1
else
    status=$?
fi
test "$status" -eq 2
test ! -s "$cut_wide.large.out"
grep -qF 'cut: field number is too large' "$cut_wide.large.err"

# close() failure injection: link each tool with its main renamed and fail a
# chosen close() call through the linker's --wrap hook.
close_host_flags="-std=c11 -Wall -Wextra -Werror -Wno-unused-function \
-D_DEFAULT_SOURCE -D_POSIX_C_SOURCE=200809L -include stdio.h -I $root/utils/coreutils/src"
for tool in head wc grep sort cp mv tee; do
    # shellcheck disable=SC2086
    $clang $close_host_flags -Dmain=cu_${tool}_main \
        -c "$root/utils/coreutils/src/$tool.c" -o "$out/host/${tool}_close.o"
done
# shellcheck disable=SC2086
$clang $close_host_flags "$root/utils/coreutils/tests/close_error_test.c" \
    "$out/host/head_close.o" "$out/host/wc_close.o" "$out/host/grep_close.o" \
    "$out/host/sort_close.o" "$out/host/cp_close.o" "$out/host/mv_close.o" \
    "$out/host/tee_close.o" \
    -Wl,--wrap=close -o "$out/host/close_error_test"
"$out/host/close_error_test"
$clang -std=c11 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/mv_symlink_test.c" "$out/host/mv_close.o" \
    -o "$out/host/mv_symlink_test"
"$out/host/mv_symlink_test"
$clang -std=c11 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/mv_dest_symlink_test.c" "$out/host/mv_close.o" \
    -o "$out/host/mv_dest_symlink_test"
"$out/host/mv_dest_symlink_test"
$clang -std=c11 -Wall -Wextra -Werror -D_DEFAULT_SOURCE -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/mv_cross_fs_test.c" "$out/host/mv_close.o" \
    -Wl,--wrap=write -Wl,--wrap=rename -o "$out/host/mv_cross_fs_test"
"$out/host/mv_cross_fs_test"
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function -Wno-unused-parameter \
    -D_DEFAULT_SOURCE -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/login_read_test.c" -o "$out/host/login_read_test"
"$out/host/login_read_test"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/read_retry_test.c" -o "$out/host/read_retry_test" \
    -Wl,--wrap=read
"$out/host/read_retry_test"
$clang -std=c11 -Wall -Wextra -Werror -I "$root/utils/coreutils/src" -I "$root/kernel/include" \
    "$root/utils/coreutils/tests/ps_state_test.c" -o "$out/host/ps_state_test"
"$out/host/ps_state_test"
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function -pthread \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/tree_walk_test.c" \
    -o "$out/host/tree_walk_test"
"$out/host/tree_walk_test"
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/chmod_mode_test.c" \
    -o "$out/host/chmod_mode_test"
"$out/host/chmod_mode_test"
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/chmod_symlink_test.c" \
    -o "$out/host/chmod_symlink_test"
timeout 60 "$out/host/chmod_symlink_test"
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/rm_root_guard_test.c" \
    -o "$out/host/rm_root_guard_test"
"$out/host/rm_root_guard_test"
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/rm_symlink_swap_test.c" \
    -o "$out/host/rm_symlink_swap_test"
"$out/host/rm_symlink_swap_test"
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/src/rm.c" -o "$out/host/rm"
# A symlink whose target is / is unlinked like any other link: the operand is
# a symlink, not a directory, so the root guard must not follow it (#796).
mkdir -p "$out/host/rm_guard"
ln -s / "$out/host/rm_guard/rootlink"
"$out/host/rm" "$out/host/rm_guard/rootlink"
test ! -e "$out/host/rm_guard/rootlink"
test ! -L "$out/host/rm_guard/rootlink"
test -d /
ln -s / "$out/host/rm_guard/rootlink"
"$out/host/rm" -r "$out/host/rm_guard/rootlink"
test ! -e "$out/host/rm_guard/rootlink"
test ! -L "$out/host/rm_guard/rootlink"
test -d /
if "$out/host/rm" / 2>"$out/host/rm_guard.err"; then
    echo "rm accepted the filesystem root" >&2
    exit 1
fi
test -d /
grep -qF 'refusing to remove the filesystem root' "$out/host/rm_guard.err"
mkdir -p "$out/host/rm_guard/tree/nested"
printf 'leaf\n' >"$out/host/rm_guard/tree/nested/file"
"$out/host/rm" -r "$out/host/rm_guard/tree"
test ! -e "$out/host/rm_guard/tree"
rm -f "$out/host/rm_guard/rootlink"
rmdir "$out/host/rm_guard"
mkdir -p "$out/root/bin" "$out/root/sbin" "$out/root/etc"

# A source operand that starts with '-' is a file when such a file exists.
$clang -D_GNU_SOURCE -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/src/cp.c" -o "$out/host/cp"
cp_dash_root=$(mktemp -d)
mkdir -p "$cp_dash_root/dir"
printf 'dash file\n' >"$cp_dash_root/-file"
( cd "$cp_dash_root" && "$out/host/cp" -file dir )
test -f "$cp_dash_root/dir/-file"
grep -qxF 'dash file' "$cp_dash_root/dir/-file"
rm -rf "$cp_dash_root"

# cp -r copies symlinks found inside the tree as symlinks instead of following
# them, so a link back to an ancestor terminates (issue #799).
cp_link_root="$out/host/cp_links"
mkdir -p "$cp_link_root/tree/sub"
printf 'leaf\n' >"$cp_link_root/tree/file"
ln -s file "$cp_link_root/tree/link"
ln -s .. "$cp_link_root/tree/sub/up"
timeout 60 "$out/host/cp" -r "$cp_link_root/tree" "$cp_link_root/copy"
test -L "$cp_link_root/copy/link"
test "$(readlink "$cp_link_root/copy/link")" = "file"
test -L "$cp_link_root/copy/sub/up"
test "$(readlink "$cp_link_root/copy/sub/up")" = ".."
test -f "$cp_link_root/copy/file"
grep -qxF 'leaf' "$cp_link_root/copy/file"

# A symlink named on the command line keeps its non-recursive cp semantics:
# the target is copied, not the link.
printf 'target\n' >"$cp_link_root/source"
ln -s source "$cp_link_root/source_link"
"$out/host/cp" "$cp_link_root/source_link" "$cp_link_root/source_copy"
test -f "$cp_link_root/source_copy"
test ! -L "$cp_link_root/source_copy"
grep -qxF 'target' "$cp_link_root/source_copy"

# ln TARGET DIR creates DIR/<basename TARGET>, including the trailing-slash
# form, and keeps relative symbolic-link targets verbatim (issue #819).
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -Dmain=cu_ln_main -I "$root/utils/coreutils/src" \
    -c "$root/utils/coreutils/src/ln.c" -o "$out/host/ln_dir_ln.o"
$clang -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/tests/ln_dir_test.c" "$out/host/ln_dir_ln.o" \
    -o "$out/host/ln_dir_test"
"$out/host/ln_dir_test"

# mkdir -p must accept any path the host filesystem can represent up to
# PATH_MAX.  The QEMU guest has its own long-path check (coreutils_test.c:
# relative mkdir/chdir/getcwd and absolute mkdir/open/stat past 300 bytes),
# so this host pass only covers the argument handling of the host binary.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/src/mkdir.c" -o "$out/host/mkdir"
repeat_character() {
    repeat_value=
    repeat_index=0
    while [ "$repeat_index" -lt "$2" ]; do
        repeat_value=$repeat_value$1
        repeat_index=$((repeat_index + 1))
    done
    printf '%s' "$repeat_value"
}
long_path_root=$(mktemp -d)
trap 'rm -rf "$long_path_root"' EXIT
long_component_a=$(repeat_character a 100)
long_component_b=$(repeat_character b 100)
long_component_c=$(repeat_character c 100)
long_path="$long_path_root/$long_component_a/$long_component_b/$long_component_c/leaf"
test "${#long_path}" -gt 255
"$out/host/mkdir" -p "$long_path"
test -d "$long_path"
"$out/host/mkdir" -p "$long_path"
test -d "$long_path"
overlong_path="$long_path_root/$(repeat_character x 5000)"
if "$out/host/mkdir" -p "$overlong_path" 2>"$out/host/mkdir_too_long.err"; then
    echo "mkdir -p accepted a path longer than PATH_MAX" >&2
    exit 1
fi
grep -qF 'File name too long' "$out/host/mkdir_too_long.err"

# pwd must print a working directory longer than the old 255-byte buffer and
# any path up to PATH_MAX; the unit test also covers the getcwd ERANGE retry.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/src/pwd.c" -o "$out/host/pwd"
pwd_deep=$long_path_root
while [ "${#pwd_deep}" -lt 300 ]; do
    pwd_deep=$pwd_deep/$(repeat_character p 100)
done
mkdir -p "$pwd_deep"
(cd "$pwd_deep" && "$out/host/pwd") >"$out/host/pwd_deep.out"
printf '%s\n' "$pwd_deep" >"$out/host/pwd_deep.expected"
cmp "$out/host/pwd_deep.expected" "$out/host/pwd_deep.out"
pwd_max=$long_path_root
while [ "${#pwd_max}" -lt 4095 ]; do
    pwd_component_length=$((4095 - ${#pwd_max} - 1))
    if [ "$pwd_component_length" -gt 200 ]; then
        pwd_component_length=200
    fi
    pwd_max=$pwd_max/$(repeat_character r "$pwd_component_length")
done
"$out/host/mkdir" -p "$pwd_max"
(cd "$pwd_max" && "$out/host/pwd") >"$out/host/pwd_max.out"
printf '%s\n' "$pwd_max" >"$out/host/pwd_max.expected"
cmp "$out/host/pwd_max.expected" "$out/host/pwd_max.out"
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    -Dmain=cu_pwd_main -Dgetcwd=pwd_test_getcwd -Dwrite=pwd_test_write \
    -c "$root/utils/coreutils/src/pwd.c" -o "$out/host/pwd_cwd_pwd.o"
$clang -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/pwd_cwd_test.c" \
    "$out/host/pwd_cwd_pwd.o" -o "$out/host/pwd_cwd_test"
"$out/host/pwd_cwd_test"

# mkdir -p applies the umask to intermediate components exactly as it does to
# the final component; it must not add owner write/execute bits.  Scratch
# space lives outside the build tree because the mode-0 intermediate is not
# readable by the artifact uploader.
mkdir_modes_root=$(mktemp -d "${TMPDIR:-/tmp}/astia-mkdir-modes.XXXXXX")
cleanup_mkdir_scratch() {
    chmod -R u+rwX "$long_path_root" "$mkdir_modes_root" 2>/dev/null || true
    rm -rf "$long_path_root" "$mkdir_modes_root"
}
trap cleanup_mkdir_scratch EXIT
trap 'cleanup_mkdir_scratch; exit 1' HUP INT TERM
( umask 0077; "$out/host/mkdir" -p "$mkdir_modes_root/a/b/c" )
for directory in a a/b a/b/c; do
    test "$(stat -c %a "$mkdir_modes_root/$directory")" = 700
done
mkdir -p "$mkdir_modes_root/existing"
chmod 0700 "$mkdir_modes_root/existing"
( umask 0077; "$out/host/mkdir" -p "$mkdir_modes_root/existing/child" )
test "$(stat -c %a "$mkdir_modes_root/existing")" = 700
test "$(stat -c %a "$mkdir_modes_root/existing/child")" = 700
# A umask that removes owner write/execute leaves the created level at mode 0.
# Whether the child can then be created depends on privileges, so only the
# mode is asserted; the unconditional owner-bit widening this guards against
# used to produce 0300 regardless of the umask.
set +e
( umask 0777; "$out/host/mkdir" -p "$mkdir_modes_root/restricted/child" ) \
    2>"$out/host/mkdir_restricted.err"
set -e
test "$(stat -c %a "$mkdir_modes_root/restricted")" = 0
if [ -e "$mkdir_modes_root/restricted/child" ]; then
    test "$(stat -c %a "$mkdir_modes_root/restricted/child")" = 0
fi

# ls -l must print complete symlink targets; the old 256-byte buffer cut

# ls -l must print complete symlink targets; the old 256-byte buffer cut
# targets longer than 255 bytes short.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/src/ls.c" -o "$out/host/ls"
for target_length in 255 256 300 4095; do
    long_target=$(repeat_character l "$target_length")
    long_link="$long_path_root/link-$target_length"
    ln -s "$long_target" "$long_link"
    "$out/host/ls" -l "$long_link" >"$out/host/ls_long_target_$target_length.out"
    grep -qF " -> $long_target" "$out/host/ls_long_target_$target_length.out"
done

# readlink must print complete targets up to PATH_MAX - 1 and reject anything
# beyond its documented 4 * PATH_MAX cap instead of printing a prefix.
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    "$root/utils/coreutils/src/readlink.c" -o "$out/host/readlink"
ln -s coreutils_a "$long_path_root/readlink_short"
printf 'coreutils_a\n' >"$out/host/readlink_short.expected"
"$out/host/readlink" "$long_path_root/readlink_short" >"$out/host/readlink_short.out"
cmp "$out/host/readlink_short.expected" "$out/host/readlink_short.out"
for target_length in 300 4095; do
    long_target=$(repeat_character r "$target_length")
    long_link="$long_path_root/readlink-$target_length"
    ln -s "$long_target" "$long_link"
    printf '%s\n' "$long_target" >"$out/host/readlink_$target_length.expected"
    "$out/host/readlink" "$long_link" >"$out/host/readlink_$target_length.out"
    cmp "$out/host/readlink_$target_length.expected" "$out/host/readlink_$target_length.out"
done
$clang -std=c11 -Wall -Wextra -Werror -Wno-unused-function \
    -D_POSIX_C_SOURCE=200809L -I "$root/utils/coreutils/src" \
    -Dmain=cu_readlink_main -Dreadlink=readlink_test_readlink \
    -Dwrite=readlink_test_write -c "$root/utils/coreutils/src/readlink.c" \
    -o "$out/host/readlink_target_readlink.o"
$clang -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
    -I "$root/utils/coreutils/src" "$root/utils/coreutils/tests/readlink_target_test.c" \
    "$out/host/readlink_target_readlink.o" -o "$out/host/readlink_target_test"
"$out/host/readlink_target_test"

# ls hides dot entries by default; -a adds . and .., -A adds dotfiles only.
hidden_dir="$out/host/ls_hidden"
mkdir -p "$hidden_dir"
: >"$hidden_dir/visible"
: >"$hidden_dir/.hidden"
printf 'visible\n' >"$out/host/ls_hidden_default.expected"
"$out/host/ls" "$hidden_dir" >"$out/host/ls_hidden_default.out"
cmp "$out/host/ls_hidden_default.expected" "$out/host/ls_hidden_default.out"
printf '.\n..\n.hidden\nvisible\n' >"$out/host/ls_hidden_all.expected"
"$out/host/ls" -a "$hidden_dir" >"$out/host/ls_hidden_all.out"
cmp "$out/host/ls_hidden_all.expected" "$out/host/ls_hidden_all.out"
printf '.hidden\nvisible\n' >"$out/host/ls_hidden_almost.expected"
"$out/host/ls" -A "$hidden_dir" >"$out/host/ls_hidden_almost.out"
cmp "$out/host/ls_hidden_almost.expected" "$out/host/ls_hidden_almost.out"
"$out/host/ls" -la "$hidden_dir" >"$out/host/ls_hidden_long_all.out"
grep -q ' \.$' "$out/host/ls_hidden_long_all.out"
grep -q ' \.\.$' "$out/host/ls_hidden_long_all.out"
grep -q ' \.hidden$' "$out/host/ls_hidden_long_all.out"
grep -q ' visible$' "$out/host/ls_hidden_long_all.out"

common="--target=$target -ffreestanding -fno-pic -fno-pie -fno-stack-protector -fno-asynchronous-unwind-tables -mno-red-zone"
# shellcheck disable=SC2086
$clang $common -fno-builtin -nostdinc -isystem "$resource/include" \
    -isystem "$sysroot/include" -c "$root/utils/coreutils/tests/coreutils_test.c" \
    -o "$out/coreutils_test.o"
# shellcheck disable=SC2086
$clang $common -nostdlib -nostartfiles -nodefaultlibs -static -Wl,-no-pie \
    -Wl,-e,_start -Wl,-Ttext-segment=0x40000000 -o "$out/root/sbin/init" \
    "$crt0" "$out/coreutils_test.o" "$sysroot/lib/libastia_libc.a" \
    "$resource/lib/linux/libclang_rt.builtins-x86_64.a"
cp "$out/bin/"* "$out/root/bin/"
for key in "$out/.keys/"*; do
    [ -f "$key" ] || continue
    [ "$(basename "$key")" = sources ] && continue
    cp "$key" "$out/root/bin/$(basename "$key").key"
done
cp "$root/daemond/passwd" "$out/root/etc/passwd"
cp "$root/daemond/group" "$out/root/etc/group"
init_libc=$kernel_build/tests/fixtures/init_libc
init_libc=${ASTIA_INIT_LIBC:-$init_libc}
test -f "$init_libc" || {
    echo "Astia init_libc fixture missing: $init_libc" >&2
    exit 1
}
cp "$init_libc" "$out/root/bin/"
# The libc-backed fixtures are dynamically linked: stage the interpreter and
# the shared libc next to them.
ld_so=${ASTIA_LD_SO:-$kernel_build/tests/fixtures/ld.astia.so}
for required in "$sysroot/lib/libc.so" "$ld_so"; do
    test -f "$required" || {
        echo "Astia dynamic runtime missing: $required" >&2
        exit 1
    }
done
mkdir -p "$out/root/lib"
cp "$sysroot/lib/libc.so" "$out/root/lib/libc.so"
cp "$ld_so" "$out/root/lib/ld.astia.so"
(cd "$out/root" && find sbin bin etc lib -print |
    "$cpio" -o --format=newc --quiet) >"$out/initrd.cpio"

initrd=$("$root/toolchain/compress-initrd.sh" "$out/initrd.cpio")

log="$out/qemu.log"
set +e
timeout "$qemu_timeout_seconds" "$qemu" -m 128M -kernel "$kernel" -initrd "$initrd" \
    -serial "file:$log" -display none -monitor none -device isa-debug-exit -no-reboot
status=$?
set -e
cat "$log"
test "$status" -eq "$expected_qemu_status"
grep -qF 'coreutils tests ok' "$log"
