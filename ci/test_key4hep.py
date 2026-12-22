"""Exercise the Key4hep shell coordinator without the detector stack."""
import os
from pathlib import Path
import subprocess

import pytest


@pytest.mark.skipif(os.name != 'posix', reason='Key4hep runs under Bash on Linux')
@pytest.mark.parametrize('sdk_failure', [False, True])
@pytest.mark.parametrize('detector_failure', [False, True])
def test_key4hep_waits_for_both_suites(tmp_path, sdk_failure, detector_failure):
    ci = tmp_path / 'ci'
    ci.mkdir()

    def stub(name, body):
        path = ci / name
        path.write_text('#!/usr/bin/env bash\nset -eu\n' + body)
        path.chmod(0o755)
        return str(path)

    # Neither branch can finish before the other starts.
    os.mkfifo(tmp_path / 'ready')
    stub('build.sh', '''
        read -r jobs < ready
        test "$jobs" = 2
        test "$CMAKE_BUILD_PARALLEL_LEVEL" = 2
        touch sdk
        exit "$SDK_STATUS"
    ''')
    stub('verify-shared-install.sh', 'touch shared')
    stub('verify-connector.sh', 'test "$CMAKE_BUILD_PARALLEL_LEVEL" = 2 && touch connector')
    python = stub('python', '''
        if [[ "$1" == ci/detectors.py ]]; then
            [[ "$PYTHONPATH" == "$PWD/build/Release/python"* ]]
            [[ "$2" == --jobs ]]
            echo "$3" > ready
            touch detectors
            exit "$DETECTOR_STATUS"
        fi
        [[ "$*" == "-m pytest ci -q" ]]
        touch pytest
    ''')
    result = subprocess.run(
        ['bash', str(Path(__file__).with_name('check-key4hep.sh').resolve())],
        cwd=tmp_path, timeout=10,
        env=dict(os.environ, NH_PYTHON=python, SDK_STATUS=str(int(sdk_failure)),
                 DETECTOR_STATUS=str(int(detector_failure))),
    )
    assert (result.returncode == 0) == (not sdk_failure and not detector_failure)
    assert (tmp_path / 'sdk').exists() and (tmp_path / 'detectors').exists()
    for step in ['shared', 'connector', 'pytest']:
        assert (tmp_path / step).exists() == (not sdk_failure)
