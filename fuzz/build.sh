#!/bin/sh
# Build the API fuzz target: ASan + UBSan, assertions on. With AFL++
# (afl-clang-fast or afl-gcc-fast) for fuzz/run.sh; else with libFuzzer
# (clang -fsanitize=fuzzer), run as fuzz/apifuzz -max_total_time=S fuzz/out fuzz/seeds.
set -e
cd "$(dirname "$0")/.."
S="-std=gnu99 -g3 -O1 -DANVIL_DEBUG -fsanitize=address,undefined -fno-sanitize-recover=all"
if command -v afl-clang-fast > /dev/null; then
    AFL_QUIET=1 afl-clang-fast $S -o fuzz/apifuzz fuzz/apifuzz.c
elif command -v afl-gcc-fast > /dev/null; then
    AFL_QUIET=1 AFL_GCC_DISABLE_VERSION_CHECK=1 afl-gcc-fast $S -o fuzz/apifuzz fuzz/apifuzz.c
else
    clang $S -fsanitize=fuzzer -DAPIFUZZ_LIBFUZZER -o fuzz/apifuzz fuzz/apifuzz.c
fi
