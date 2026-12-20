#!/usr/bin/env bash
# Verify an *installed* nodehammer tree — #41 step 5's verification. Asks the
# three questions no in-tree build can answer:
#
#   1. Is the installed header set exactly include/nodehammer?
#   2. Did anything escape into the export table? (ci/check_shared_exports.py)
#   3. Can somebody outside the build tree use the result — with no dependency
#      hints, no include paths, no source access? (ci/shared_consumer/)
#
# Usage: ci/verify-shared-install.sh <install-prefix>
#
# Step 2 is ELF-only, skipped elsewhere for opposite reasons: macOS has no
# --exclude-libs equivalent, so it would fail for something that is not a defect;
# Windows has nothing to check, since PE/COFF exports nothing without
# __declspec(dllexport). Steps 1 and 3 run everywhere.

set -euo pipefail

here=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$here"

prefix=${1:?install prefix required}
case "$prefix" in
    /*) ;;
    *) prefix="$PWD/$prefix" ;;
esac
consumer_build=${NH_CONSUMER_BUILD_DIR:-build/shared-consumer}

# Runs everywhere, including where there is no ELF library to inspect, so the
# rules stay honest on macOS and on any run that fails before the link.
echo "== export-rule self-test =="
ci/check_shared_exports.py --self-test

# Nothing but the public headers may be installed. Cheap to assert directly,
# and it fails with a far clearer message than a consumer's include error.
echo "== installed headers =="
installed_headers=$(cd "$prefix/include" && find . -name '*.hpp' | sort)
echo "$installed_headers"
# Empty is its own failure and needs its own message: `echo ""` emits one blank
# line, which the pattern below does not match, so an empty install would
# otherwise be reported as headers being in the wrong place.
if [ -z "$installed_headers" ]; then
    echo "error: no headers installed under $prefix/include" >&2
    exit 1
fi
if echo "$installed_headers" | grep -vqE '^\./nodehammer/[^/]+\.hpp$'; then
    echo "error: installed headers outside include/nodehammer/" >&2
    exit 1
fi

echo "== export table =="
if [ "$(uname -s)" = "Linux" ]; then
    lib=$(find "$prefix" -name 'libnodehammer.so*' -type f | head -1)
    if [ -z "$lib" ]; then
        echo "error: no libnodehammer.so under $prefix" >&2
        exit 1
    fi
    # Survives `cmake --install --strip`: strip drops .symtab but never .dynsym,
    # which is what the loader needs and the only table this script reads.
    ci/check_shared_exports.py "$lib"
else
    echo "skipped: ELF only (see the header of this script)"
fi

echo "== consumer =="
rm -rf "$consumer_build"
# CMAKE_PREFIX_PATH deliberately carries *only* nodehammer's install prefix: if
# the package config needed a find_dependency() for zstd/flatbuffers/manifold,
# this is where it would fail.
#
# The build type is the one configuration knob this has to pin, and only because
# MSVC makes it a correctness requirement rather than a preference: the debug and
# release C runtimes lay std:: containers out differently
# (_ITERATOR_DEBUG_LEVEL adds a proxy pointer, so sizeof(std::string) is 40
# against 32), and this API returns containers. Left unset, the Windows runner's
# environment supplies CMAKE_BUILD_TYPE=Debug — CMake honours that env var — and
# the consumer linked cleanly against the Release library, read an empty vector
# out of formats(), and segfaulted freeing it. Testing a configuration the
# platform does not support proves nothing; the package config now rejects it at
# configure time, and this pins the supported one.
consumer_build_type=${NH_CONSUMER_BUILD_TYPE:-Release}
cmake -S ci/shared_consumer -B "$consumer_build" -G Ninja \
    -DCMAKE_BUILD_TYPE="$consumer_build_type" \
    -DCMAKE_PREFIX_PATH="$prefix"
cmake --build "$consumer_build"

# Windows puts the DLL in the runtime dir (bin/) rather than beside the import
# library, and has no rpath to record where it went — so the loader needs PATH.
# Harmless elsewhere: on ELF/Mach-O the consumer already carries an rpath.
consumer_exe="$consumer_build/consumer"
[ -x "$consumer_exe" ] || consumer_exe="$consumer_build/consumer.exe"
PATH="$prefix/bin:$PATH" "$consumer_exe"

cmake -DPREFIX="$prefix" -DBUILD_DIR="$consumer_build/components" -DHAS_SHARED=ON \
    -P "$here/ci/verify-package-components.cmake"

# The same full SDK must also support a consumer linking only its connector
# shared library, without resolving backend development packages.
cmake -S ci/connector_consumer -B "$consumer_build/connector" -G Ninja \
    -DCMAKE_BUILD_TYPE="$consumer_build_type" -DCMAKE_PREFIX_PATH="$prefix"
cmake --build "$consumer_build/connector"
PATH="$prefix/bin:$PATH" ctest --test-dir "$consumer_build/connector" --output-on-failure

echo "== ok =="
