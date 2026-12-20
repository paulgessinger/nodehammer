#!/usr/bin/env bash
# Exercise an independent source build and its installed package. Extra CMake
# arguments can point FetchContent at cached sources; no Conan profile is needed.
set -euo pipefail
export CMAKE_BUILD_PARALLEL_LEVEL=${CMAKE_BUILD_PARALLEL_LEVEL:-4}
repo=$(cd "$(dirname "$0")/.." && pwd)
build=${1:?usage: verify-connector.sh BUILD_DIR [CMake arguments...]}
shift
mkdir -p "$build"
build=$(cd "$build" && pwd)

cmake -S "$repo" -B "$build/library" -G Ninja \
    -DNODEHAMMER_CONNECTOR_ONLY=ON -DNODEHAMMER_BUILD_TESTS=ON \
    -DNODEHAMMER_WERROR=ON -DCMAKE_BUILD_TYPE=Release "$@"
cmake --build "$build/library"
ctest --test-dir "$build/library" --output-on-failure
cmake --install "$build/library" --prefix "$build/stage"
if [ "$(uname -s)" = "Linux" ]; then
    # Follow the installed linker name even if an older version remains in stage.
    connector_library=$(find "$build/stage" -name 'libnodehammer_connector.so' -print -quit)
    "$repo/ci/check_shared_exports.py" "$connector_library"
fi
cmake -DPREFIX="$build/stage" -DBUILD_DIR="$build/components" -DHAS_SHARED=OFF \
    -P "$repo/ci/verify-package-components.cmake"

# Backend choices must match the library. Read the cache rather than guess from
# the machine (which might have an unused ROOT installation).
backend_args=()
for backend in TGEO DD4HEP GEOMODEL; do
    if grep -q "^NODEHAMMER_WITH_${backend}:BOOL=ON$" "$build/library/CMakeCache.txt"; then
        backend_args+=("-DCONSUMER_WITH_${backend}=ON")
    fi
done
cmake -S "$repo/ci/connector_consumer" -B "$build/installed" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$build/stage" "${backend_args[@]}"
cmake --build "$build/installed"
PATH="$build/stage/bin:$PATH" ctest --test-dir "$build/installed" --output-on-failure

# The standalone CI job fetches its exact revision from the local checkout,
# including PR merge commits. Key4hep and developer builds use the working tree.
source_args=(-DFETCHCONTENT_SOURCE_DIR_NODEHAMMER="$repo")
if [ -n "${NH_CONNECTOR_REVISION:-}" ]; then
    source_args=(-DCONNECTOR_REPOSITORY="$repo" -DCONNECTOR_REVISION="$NH_CONNECTOR_REVISION"
                 -DFETCHCONTENT_SOURCE_DIR_NODEHAMMER=)
fi
cmake -S "$repo/ci/connector_consumer" -B "$build/embedded" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DCONSUMER_FETCH=ON "${source_args[@]}" "${backend_args[@]}" "$@"
cmake --build "$build/embedded" --target consumer plugin_host
ctest --test-dir "$build/embedded" --output-on-failure
