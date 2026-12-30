#!/bin/sh
# Builds the library and tests/security_tests.cpp with AddressSanitizer and runs them.
# An argument names the one test to run.
set -e
cd "$(dirname "$0")/.."
out="${TMPDIR:-/tmp}/rtspserver_security_tests.$$"
${CXX:-c++} -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer \
	-Isrc -Isrc/xop -Isrc/3rdpart \
	src/net/*.cpp src/xop/*.cpp tests/security_tests.cpp \
	-lpthread -o "$out"
status=0
"$out" "$@" || status=$?
rm -f "$out"
exit $status
