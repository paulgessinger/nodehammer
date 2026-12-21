#!/usr/bin/env bash
# Run after native CTest and the separate GeoModel install. Detector workers
# use the build tree while the SDK checks use their own consumer directories.
set -euo pipefail

PYTHONPATH="$PWD/build/Release/python${PYTHONPATH:+:$PYTHONPATH}" \
    "$NH_PYTHON" ci/detectors.py --jobs 2 &
detectors=$!

(
    export CMAKE_BUILD_PARALLEL_LEVEL=2
    # Key4hep is the only SDK check with shared backend dependencies.
    ci/build.sh install native stage
    ci/verify-shared-install.sh stage
    bash ci/verify-connector.sh build/connector-key4hep \
        -DNODEHAMMER_WITH_TGEO=ON -DNODEHAMMER_WITH_DD4HEP=ON \
        -DNODEHAMMER_WITH_GEOMODEL=ON -DNODEHAMMER_FETCH_GEOMODEL=OFF \
        -DCMAKE_DISABLE_FIND_PACKAGE_GeoModelIO=ON
    "$NH_PYTHON" -m pytest ci -q
) &
validation=$!

# Reap both processes so failures cannot truncate the other suite's diagnostics.
validation_status=0
detector_status=0
wait "$validation" || validation_status=$?
wait "$detectors" || detector_status=$?

# Check for memory pressure or CPU throttling in the shared container.
for counter in /sys/fs/cgroup/{memory.peak,memory.events,cpu.stat}; do
    if [[ -r "$counter" ]]; then
        echo "$counter"
        cat "$counter" || true
    fi
done
echo "SDK and CI tests exited $validation_status, detectors exited $detector_status"
(( validation_status == 0 && detector_status == 0 ))
