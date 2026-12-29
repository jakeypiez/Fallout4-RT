#!/usr/bin/env python3
"""Recovers HLSL for every extracted shader, recompiles it with fxc and dxc and records what happened.

Usage (after extract.py):
    python -I devtools/shaders/pipeline.py decompile [--only <md5 or name prefix>]
    python -I devtools/shaders/pipeline.py compile   [--only ...] [--jobs 16] [--force]
    python -I devtools/shaders/pipeline.py failures  [decompile|fxc|dxc]

Work folder: .local/shaders, or the one the environment variable F4SHADER_WORK names (game data, ignored by git):
    blobs/<md5>.dxbc    originals (extract.py)          hlsl/<md5>.hlsl   recovered source
    meta/<md5>.json     what the shader binds           fxc/<md5>.dxbc    fxc build (shader model 5.0)
    dxil/<md5>.dxil     dxc build (shader model 6.x)    dxil/<md5>.txt    dxc listing (signatures, bindings)
    state.json          per blob: result of every step
"""
import concurrent.futures
import glob
import json
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
import decompile as dec  # noqa: E402

WORK = os.environ.get("F4SHADER_WORK") or os.path.join(REPO, ".local", "shaders")     # the variable: another work folder, for every tool here
DXC_MODEL = "6_5"
# The dxc build uses -Od: dxc then leaves the arithmetic as written, and the driver treats it as it treats the
# original (bit-identical vertex outputs on both adapters tried; see docs/port/shaders_dxc.md, "Build flags").
# A second dxc build with other options, kept apart from the main one: set F4SHADER_DXC_FLAGS (may be empty)
# together with F4SHADER_DXIL_DIR (for example -O3 -Gis and dxil_gis). compile then builds only that one,
# and verify.py cases / run use it as the dxc variant.
DXC_FLAGS = os.environ.get("F4SHADER_DXC_FLAGS", "-Od").split()
DXIL_DIR = os.environ.get("F4SHADER_DXIL_DIR", "dxil")
DXC_KEY = "dxc" if DXIL_DIR == "dxil" else "dxc_" + DXIL_DIR
DIXL_MAIN = DXIL_DIR == "dxil"


def sdk_tool(name):
    found = sorted(glob.glob(r"C:\Program Files (x86)\Windows Kits\10\bin\*\x64\%s" % name))
    if not found:
        raise SystemExit(name + " not found in the Windows SDK")
    return found[-1]


def load_unique():
    return json.load(open(os.path.join(WORK, "unique.json")))


def load_state():
    path = os.path.join(WORK, "state.json")
    return json.load(open(path)) if os.path.exists(path) else {}


def save_state(state):
    path = os.path.join(WORK, "state.json")
    with open(path + ".tmp", "w", encoding="ascii", newline="\n") as handle:
        json.dump(state, handle, indent=0, sort_keys=True)
    os.replace(path + ".tmp", path)


def select(unique, only):
    if not only:
        return unique
    return [u for u in unique if u["md5"].startswith(only) or u["name"].startswith(only)
            or any(r.startswith(only) for r in u["records"])]


def step_decompile(unique, state):
    for folder in ("hlsl", "meta"):
        os.makedirs(os.path.join(WORK, folder), exist_ok=True)
    done = 0
    for u in unique:
        md5 = u["md5"]
        entry = state.setdefault(md5, {})
        blob = open(os.path.join(WORK, "blobs", md5 + ".dxbc"), "rb").read()
        try:
            # a shader the compile step had to write again with uint temporaries keeps that form (delete state.json to start over)
            text, meta = dec.decompile(blob, typed=entry.get("typed", True))
        except dec.Unsupported as error:
            entry["decompile"] = "unsupported: %s" % error
            continue
        except Exception as error:      # a bug in the decompiler: recorded, not hidden
            entry["decompile"] = "error: %s: %s" % (type(error).__name__, error)
            continue
        with open(os.path.join(WORK, "hlsl", md5 + ".hlsl"), "w", encoding="ascii", newline="\n") as handle:
            handle.write("// %s (%s)\n" % (u["name"], md5) + text)
        with open(os.path.join(WORK, "meta", md5 + ".json"), "w", encoding="ascii", newline="\n") as handle:
            json.dump(meta, handle)
        entry["decompile"] = "ok"
        done += 1
    print("decompiled %d of %d" % (done, len(unique)))


def first_error(text):
    lines = [l.strip() for l in text.splitlines() if "error" in l.lower()]
    return (lines[0] if lines else text.strip().splitlines()[-1] if text.strip() else "no output")[:300]


def compile_one(job):
    md5, stage, which = job
    source = os.path.join(WORK, "hlsl", md5 + ".hlsl")
    if which == "fxc":
        target = os.path.join(WORK, "fxc", md5 + ".dxbc")
        command = [sdk_tool("fxc.exe"), "/nologo", "/T", stage + "_5_0", "/E", "main", "/O3", "/Fo", target, source]
    else:
        target = os.path.join(WORK, DXIL_DIR, md5 + ".dxil")
        command = [sdk_tool("dxc.exe"), "-nologo", "-T", stage + "_" + DXC_MODEL, "-E", "main"] + DXC_FLAGS + ["-Fo", target,
                   "-Fc", target[:-5] + ".txt", source]
    if os.path.exists(target):
        os.remove(target)
    try:
        run = subprocess.run(command, capture_output=True, text=True, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0), timeout=900, errors="replace")
    except subprocess.TimeoutExpired:
        return md5, which, "timeout"
    if run.returncode != 0 or not os.path.exists(target):
        return md5, which, "failed: " + first_error(run.stdout + "\n" + run.stderr)
    return md5, which, "ok"


def step_compile(unique, state, jobs, force, *, dxil_only=False):
    for folder in ("fxc", DXIL_DIR):
        os.makedirs(os.path.join(WORK, folder), exist_ok=True)
    key = {"fxc": "fxc", "dxc": DXC_KEY}
    builds = ("fxc", "dxc") if DXIL_DIR == "dxil" and not dxil_only else ("dxc",)
    work = []
    for u in unique:
        entry = state.get(u["md5"], {})
        if entry.get("decompile") != "ok":
            continue
        for which in builds:
            if force or entry.get(key[which]) != "ok":
                work.append((u["md5"], u["stage"], which))
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        for count, (md5, which, result) in enumerate(pool.map(compile_one, work), 1):
            state[md5][key[which]] = result
            if count % 400 == 0:
                print("  %d of %d compiles" % (count, len(work)), flush=True)
                save_state(state)
    # A shader a compiler refuses in the typed form (seen: fxc "internal error" on two compute shaders) is
    # written again with every temporary as uint and both compilers run again.
    again = [u for u in unique if DIXL_MAIN and state.get(u["md5"], {}).get("decompile") == "ok"
             and any(state[u["md5"]].get(key[w], "ok") != "ok" for w in builds)
             and state[u["md5"]].get("typed", True)]
    if again:
        work = []
        for u in again:
            blob = open(os.path.join(WORK, "blobs", u["md5"] + ".dxbc"), "rb").read()
            text, _meta = dec.decompile(blob, typed=False)
            with open(os.path.join(WORK, "hlsl", u["md5"] + ".hlsl"), "w", encoding="ascii", newline="\n") as handle:
                handle.write("// %s (%s)\n" % (u["name"], u["md5"]) + text)
            state[u["md5"]]["typed"] = False
            work += [(u["md5"], u["stage"], which) for which in builds]
        with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
            for md5, which, result in pool.map(compile_one, work):
                state[md5][key[which]] = result
        print("%d shaders written again with uint temporaries only" % len(again))
    for which in builds:
        print("%s: %d ok of %d decompiled" % (key[which], sum(1 for u in unique if state.get(u["md5"], {}).get(key[which]) == "ok"),
                                              sum(1 for u in unique if state.get(u["md5"], {}).get("decompile") == "ok")))


def step_failures(unique, state, which):
    from collections import Counter, defaultdict
    import re
    classes = Counter()
    example = defaultdict(list)
    for u in unique:
        entry = state.get(u["md5"], {})
        for step in ([which] if which else ["decompile", "fxc", "dxc"]):
            result = entry.get(step)
            if result and result != "ok":
                key = step + ": " + re.sub(r"^.*?\.hlsl(\(\S+\))?:? ?", "", result.replace("failed: ", ""))
                key = re.sub(r"\d+", "N", key)[:160]
                classes[key] += 1
                example[key].append(u["md5"][:8] + " " + u["name"])
    for key, n in classes.most_common():
        print("%5d  %s\n         e.g. %s" % (n, key, "; ".join(example[key][:3])))


def main(argv):
    args = argv[1:]
    if not args:
        print(__doc__)
        return 2
    step = args.pop(0)
    only = None
    jobs = 16
    force = False
    rest = []
    while args:
        a = args.pop(0)
        if a == "--only":
            only = args.pop(0)
        elif a == "--jobs":
            jobs = int(args.pop(0))
        elif a == "--force":
            force = True
        else:
            rest.append(a)
    unique = select(load_unique(), only)
    state = load_state()
    if step == "decompile":
        step_decompile(unique, state)
    elif step == "compile":
        step_compile(unique, state, jobs, force)
    elif step == "failures":
        step_failures(unique, state, rest[0] if rest else None)
        return 0
    else:
        print(__doc__)
        return 2
    save_state(state)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
