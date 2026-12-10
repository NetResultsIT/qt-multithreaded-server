#!/bin/bash
# Code coverage of the library sources (SRC_DIRS) by the test programs, with clang source-based coverage.
#
# usage (from the repository root): scripts/coverage.sh <build dir>
#
# Builds each test program of TESTS (qmake projects that compile the sources they test) with
# -fprofile-instr-generate -fcoverage-mapping, runs it, merges the profiles and writes into <build dir>:
#   summary.txt   one line per program: "<name> rc=<exit code> <its Totals line>", or "<name> NOT BUILT"
#   report.txt    llvm-cov report of the sources (tests, generated files and IGNORE left out)
#   coverage.txt  llvm-cov show with branch counts, for sonar.cfamily.llvm-cov.reportPath (absolute paths: the
#                 SonarQube analysis must run on this same checkout)
#   logs/         the qmake, build and test output of each program
#
# Environment: QMAKE (default: qmake in PATH), JOBS (default: number of cpus), TEST_TIMEOUT (seconds per program,
# default 600, Linux only), MAKE_WRAPPER (a command put before the build of all the programs, e.g. the SonarQube
# build-wrapper with its --out-dir; all programs are built by one command so that it records all of them).
# Needs clang and the llvm tools (llvm-profdata, llvm-cov): on macOS Xcode's, on Linux the clang and llvm packages.
# Exit code: 0 report written (see summary.txt for the test results), 1 build or report failed, 2 not run.

set -u

# the test programs (qmake projects), the folders of the sources reported, the files left out of the report besides
# the tests themselves, and where the programs run: "build" (their build folder) or "source" (the folder of their
# .pro, for programs that read files there)
TESTS="tests/tst_mtserver/tst_mtserver.pro"
SRC_DIRS="src"
IGNORE='/src/ext/'
RUN_IN="build"

BUILD=${1:-}
[ -n "$BUILD" ] || { echo "usage: $0 <build dir>"; exit 2; }
for p in $TESTS; do [ -f "$p" ] || { echo "$p not found: run it from the repository root"; exit 2; }; done
mkdir -p "$BUILD/logs" "$BUILD/profiles" || exit 2
BUILD=$(cd "$BUILD" && pwd)
ROOT=$(pwd)
QMAKE=${QMAKE:-qmake}
OS=$(uname -s)
if [ "$OS" = Darwin ]; then
    JOBS=${JOBS:-$(sysctl -n hw.ncpu)}
    SPEC="-spec macx-clang"
    ARCH="QMAKE_APPLE_DEVICE_ARCHS=$(uname -m)"
    LLVM="xcrun llvm"
    TIMEOUT=""
    # Qt 6.8 headers call __yield() without declaring it on Apple Clang for arm64
    [ "$(uname -m)" = arm64 ] && EXTRA="-include arm_acle.h"
else
    JOBS=${JOBS:-$(nproc)}
    SPEC="-spec linux-clang"
    ARCH=""
    LLVM="llvm"
    TIMEOUT="timeout ${TEST_TIMEOUT:-600}"
    EXTRA=""
fi
COVFLAGS="-fprofile-instr-generate -fcoverage-mapping"
CXXEXTRA=${EXTRA:-}

# the program name is the TARGET of the project, else the name of the .pro file
target_of() {
    local t
    t=$(sed -n 's/^[[:space:]]*TARGET[[:space:]]*=[[:space:]]*\([^[:space:]]*\).*/\1/p' "$1" | tail -1)
    [ -n "$t" ] || t=$(basename "$1" .pro)
    echo "$t"
}

# 1. qmake for each program, then one build command for all of them
: > "$BUILD/build_all.sh"
for p in $TESTS; do
    name=$(target_of "$p")
    dir="$BUILD/$name"
    mkdir -p "$dir"
    # shellcheck disable=SC2086
    (cd "$dir" && "$QMAKE" "$ROOT/$p" $SPEC CONFIG+=debug "QMAKE_CXXFLAGS+=$COVFLAGS $CXXEXTRA" "QMAKE_LFLAGS+=$COVFLAGS" \
        ${ARCH:+-after "$ARCH"}) > "$BUILD/logs/$name-qmake.log" 2>&1 || { echo "qmake failed for $p"; exit 1; }
    echo "make -C '$dir' -j$JOBS > '$BUILD/logs/$name-build.log' 2>&1 || echo '$name' >> '$BUILD/failed_builds'" \
        >> "$BUILD/build_all.sh"
done
rm -f "$BUILD/failed_builds"
# shellcheck disable=SC2086
${MAKE_WRAPPER:-} bash "$BUILD/build_all.sh" || { echo "the build command failed"; exit 1; }

# 2. run the programs that were built
: > "$BUILD/summary.txt"
BINS=""
for p in $TESTS; do
    name=$(target_of "$p")
    dir="$BUILD/$name"
    bin="$dir/$name"
    # a project without CONFIG -= app_bundle builds an application bundle on macOS
    [ -x "$bin" ] || bin="$dir/$name.app/Contents/MacOS/$name"
    if [ ! -x "$bin" ]; then
        echo "$name NOT BUILT" >> "$BUILD/summary.txt"
        continue
    fi
    BINS="$BINS $bin"
    rm -f "$BUILD/profiles/$name"-*.profraw
    rundir=$dir
    [ "$RUN_IN" = source ] && rundir="$ROOT/$(dirname "$p")"
    (cd "$rundir" && LLVM_PROFILE_FILE="$BUILD/profiles/$name-%p.profraw" $TIMEOUT "$bin") \
        > "$BUILD/logs/$name-test.log" 2>&1
    rc=$?
    echo "$name rc=$rc $(grep -E '^Totals:' "$BUILD/logs/$name-test.log" | tail -1)" >> "$BUILD/summary.txt"
done
cat "$BUILD/summary.txt"
[ -n "$BINS" ] || { echo "no test program was built"; exit 1; }

# 3. the report
# shellcheck disable=SC2086
$LLVM-profdata merge -sparse "$BUILD"/profiles/*.profraw -o "$BUILD/merged.profdata" || exit 1
set -- $BINS
FIRST=$1; shift
OBJS=""
for b in "$@"; do OBJS="$OBJS -object $b"; done
REGEX="(^|/)(moc_|qrc_)|$ROOT/(tests|ut|tester|example)/|/unittest/${IGNORE:+|$IGNORE}"
# only the sources of the repository (else the report lists the Qt headers too)
SOURCES=$(cd "$ROOT" && find $SRC_DIRS -type f \( -name '*.cpp' -o -name '*.h' -o -name '*.c' -o -name '*.tpp' \) | sed "s|^|$ROOT/|" | grep -v -E "$REGEX" | sort)
# shellcheck disable=SC2086
$LLVM-cov report "$FIRST" $OBJS -instr-profile="$BUILD/merged.profdata" $SOURCES > "$BUILD/report.txt" || exit 1
# one file at a time with its "<path>:" header, which llvm-cov show leaves out when it shows a single file
: > "$BUILD/coverage.txt"
for f in $SOURCES; do
    # shellcheck disable=SC2086
    $LLVM-cov show "$FIRST" $OBJS -instr-profile="$BUILD/merged.profdata" --show-branches=count "$f" \
        > "$BUILD/one_file.txt" 2> /dev/null || continue
    [ -s "$BUILD/one_file.txt" ] || continue
    { echo "$f:"; cat "$BUILD/one_file.txt"; echo; } >> "$BUILD/coverage.txt"
done
rm -f "$BUILD/one_file.txt"
[ -s "$BUILD/coverage.txt" ] || { echo "coverage.txt is empty"; exit 1; }
grep '^TOTAL' "$BUILD/report.txt"
exit 0
