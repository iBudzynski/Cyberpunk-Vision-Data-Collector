"""Run the standalone D32 fixture with the locally installed game 2.5 caches.

No cache content is part of the test source. Temporary shader containers are
removed after the fixture process exits, including a failed GPU test.
"""

import argparse
import hashlib
import os
import pathlib
import shutil
import struct
import subprocess
import tempfile


CACHES = {
    "shader_final.cache": "fcce67714691edfac0e19282b28062d57612c2d87dfbb6638550629756417b26",
    "staticshader_final.cache": "768511fc012197f21b460cf363187d59cb9c44fa6b1a0840a1ac5e4032ef62b4",
}
SHADERS = {
    "c1c83f18bfdcfde8da67c8380ff49fbb",  # hologram VS
    "673cd485ba824e3133fa4a1ecae80d01",
    "dc2cece8f92c73efd49d3af4583036fa",
    "fa17f270aa7f210c7ee6ef38f03c4fc7",  # observed glasses VS
    "e5216b1075d8e6149d5cfc5ac6fbba89",
    "2f9e961b0acb8fed3e4928a72f378153",
    "68a74fc308f6392a209637507c22f35a",  # source-alpha VS
    "5c4239543c702b5ee513230db9acb660",
    "d0933de3408ff5284091f9f5b25ba891",
    "d0340d98065cfd47d9b6705853abece8",  # observed premultiplied VS
    "ef8efb0ceb129d5e17e512a26b45e4a0",  # RT0 and RT2
    "b73d6d911d51f2f625430d60fdef4964",  # observed RT2-only draw
    "29ca2db7fca6af832a486dda932b9385",
}

# Test-owned code, compiled to signed SM6 containers by the installed SDK.
# In particular, retain a positive control for the wave/discard classifier.
NEGATIVE_SHADER_FIXTURE = """
float4 safe(float4 p : SV_Position) : SV_Target0 {
    clip(p.x - 0.5);
    return float4(WaveReadLaneFirst(p.x), p.yzw);
}
float4 waveDiscard(float4 p : SV_Position) : SV_Target0 {
    float x = WaveReadLaneFirst(p.x);
    clip(x - 0.5);
    return float4(x, p.yzw);
}
[earlydepthstencil] float4 early(float4 p : SV_Position) : SV_Target0 {
    clip(p.x - 0.5);
    return p;
}
RWTexture2D<uint> feedback : register(u0);
float4 uav(float4 p : SV_Position) : SV_Target0 {
    feedback[uint2(p.xy)] = uint(p.x);
    return p;
}
float4 depth(float4 p : SV_Position, out float z : SV_Depth) : SV_Target0 {
    z = p.z;
    return p;
}
"""


def read_shaders(cache_directory, wanted=SHADERS):
    found = {}
    for name, digest in CACHES.items():
        data = (cache_directory / name).read_bytes()
        if hashlib.sha256(data).hexdigest() != digest:
            raise RuntimeError(f"Unexpected game cache hash: {name}")
        offset = 0
        while (start := data.find(b"DXBC", offset)) != -1:
            offset = start + 4
            if start + 32 > len(data):
                continue
            size, count = struct.unpack_from("<II", data, start + 24)
            if not 0 < count <= 128 or size < 32 + 4 * count or start + size > len(data):
                continue
            chunks = struct.unpack_from(f"<{count}I", data, start + 32)
            if any(not 32 + count * 4 <= chunk <= size - 8 for chunk in chunks):
                continue
            if any(struct.unpack_from("<I", data, start + chunk + 4)[0] > size - chunk - 8
                   for chunk in chunks):
                continue
            for chunk in chunks:
                p = start + chunk
                if data[p:p + 4] != b"HASH" or struct.unpack_from("<I", data, p + 4)[0] != 20:
                    continue
                shader_hash = data[p + 12:p + 28].hex()
                if shader_hash not in wanted:
                    continue
                container = data[start:start + size]
                if shader_hash in found and found[shader_hash] != container:
                    raise RuntimeError(f"Ambiguous game shader container: {shader_hash}")
                found[shader_hash] = container
            offset = start + size
    if wanted != found.keys():
        raise RuntimeError(f"Missing shader containers: {wanted - found.keys()}")
    return found


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("cache_directory", type=pathlib.Path, help="Installed game engine directory")
    parser.add_argument("exe", type=pathlib.Path, help="Built transparent_coverage_gpu.exe")
    parser.add_argument("--warp", action="store_true", help="Use the software D3D12 adapter")
    sdk_dxc = pathlib.Path(os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")) / "Windows Kits/10/bin/10.0.26100.0/x64/dxc.exe"
    parser.add_argument("--dxc", type=pathlib.Path, default=pathlib.Path(shutil.which("dxc") or sdk_dxc),
                        help="DXC compiler used for test-owned negative cases")
    args = parser.parse_args()
    shaders = read_shaders(args.cache_directory)
    with tempfile.TemporaryDirectory(prefix="cvdc-transparent-gpu-") as temp:
        directory = pathlib.Path(temp)
        for shader_hash, container in shaders.items():
            (directory / f"{shader_hash}.dxil").write_bytes(container)
        source = directory / "negative.hlsl"
        source.write_text(NEGATIVE_SHADER_FIXTURE, encoding="ascii")
        for entry in ("safe", "waveDiscard", "early", "uav", "depth"):
            subprocess.run([str(args.dxc), "-T", "ps_6_0", "-E", entry, "-O3", "-Fo",
                            str(directory / f"{entry}.dxil"), str(source)], check=True)
        command = [str(args.exe.resolve()), str(directory)]
        if args.warp:
            command.append("warp")
        return subprocess.run(command, check=False).returncode


if __name__ == "__main__":
    raise SystemExit(main())
