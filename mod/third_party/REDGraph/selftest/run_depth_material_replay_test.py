"""Run the standalone VS-only and material fixture using local game cache 2.5.

The shader identifiers come from the test fixture. Cache digests and complete
HASH-chunk container identities are checked by the shared extraction routine.
Only temporary local copies are created and removed at process exit.
"""

import argparse
import pathlib
import re
import subprocess
import tempfile

from run_transparent_coverage_gpu import read_shaders


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache_directory", type=pathlib.Path, help="Installed game engine directory")
    parser.add_argument("exe", type=pathlib.Path, help="Built cvdc_depth_material_replay_test.exe")
    args = parser.parse_args()
    source = pathlib.Path(__file__).with_name("depth_material_replay_test.cpp").read_text(encoding="utf-8")
    wanted = set(re.findall(r'"([0-9a-f]{32})"', source))
    if not wanted:
        raise RuntimeError("No shader identifiers in the fixture")
    shaders = read_shaders(args.cache_directory, wanted)
    with tempfile.TemporaryDirectory(prefix="cvdc-depth-material-gpu-") as temp:
        directory = pathlib.Path(temp)
        for shader_hash, container in shaders.items():
            (directory / f"{shader_hash}.dxil").write_bytes(container)
        return subprocess.run([str(args.exe.resolve()), str(directory)], check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
