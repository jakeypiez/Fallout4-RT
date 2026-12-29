"""Generate the local Steam shader cache using only the private setup runtime."""
import json
import os
from pathlib import Path
import struct
import sys

root = Path(__file__).resolve().parent
work = Path(sys.argv[2]).resolve()
sys.path.insert(0, str(root / "devtools" / "shaders"))
sys.stdout.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
sys.stderr.reconfigure(encoding="utf-8", errors="replace")
for key in list(os.environ):
    if key.startswith("F4SHADER_"):
        del os.environ[key]
os.environ["F4SHADER_WORK"] = str(work)
os.environ["TEMP"] = os.environ["TMP"] = str(work)
import extract
import pipeline
import fwd
import package


def tool(name):
    if name != "dxc.exe":
        raise ValueError("Unexpected compiler requested")
    return str(root / "dxc" / name)


def check(code):
    if code:
        raise RuntimeError("Shader preparation failed at this stage")


pipeline.sdk_tool = tool
jobs = min(12, max(1, (os.cpu_count() or 4) - 2))
print("@10 Reading the local shader archive")
check(extract.main(["extract", "--game", sys.argv[1], "--out", str(work)]))
meta = json.loads((work / "manifest.json").read_text(encoding="utf-8"))
if meta["md5"] != "83c71550525a5ca952ba711c06f48679":
    raise ValueError("Restore the original Steam 1.11.240.0 shader archive.")
# Match the two uint fallback variants selected by the developer build's FXC pass.
state = {key: {"typed": False} for key in
         ("926c0ab13815fdfe1cbd32032b873c43", "f20235e1e02829717ed6403c63587de7")}
print("@16 Preparing shaders from your game")
unique = pipeline.load_unique()
pipeline.step_decompile(unique, state)
pipeline.save_state(state)
print("@40 Optimizing shaders for Direct3D 12")
pipeline.step_compile(unique, state, jobs, False, dxil_only=True)
pipeline.save_state(state)
print("@78 Preparing water and sun shadows")
check(fwd.main(["fwd", "write", "--families", "Water"]))
check(fwd.main(["fwd", "compile", "--jobs", str(jobs)]))
check(fwd.main(["fwd", "static"]))
print("@84 Checking the local shader package")
out = work / "f4rhi_shaders.bin"
check(package.main(["build", "--work", str(work), "--fwd", "fwd/dxil", "--out", str(out)]))
check(package.main(["check", str(out)]))
data = out.read_bytes()
count = struct.unpack_from("<I", data, 12)[0]
if count != 2016 or sum(data[64 + 64*i + 61] != 0 for i in range(count)) != 6:
    raise RuntimeError("Shader package failed validation.")
print("@91 Verified 2,016 shaders")
