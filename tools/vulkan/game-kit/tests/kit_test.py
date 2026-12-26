#!/usr/bin/env python3
"""Kit tests. Host only, independent parts run together, about half a minute.

  python3 tools/vulkan/game-kit/tests/kit_test.py"""
import concurrent.futures
import copy
import json
import os
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import types

HERE = Path(__file__).resolve().parent
KIT = HERE.parent
sys.path.insert(0, str(KIT))
import capture
import kit
import paths


def sh(*cmd):
    done = sp.run([str(c) for c in cmd], text=True, capture_output=True)
    if done.returncode:
        raise AssertionError(f"{' '.join(map(str, cmd))}\n{done.stdout[-3000:]}{done.stderr[-3000:]}")
    return done.stdout + done.stderr


def renderer(work):
    out = work / "mac"
    sh(sys.executable, KIT / "kit.py", "mac", KIT / "sample", out)
    assert "kit contract: pass" in sh(out / "run")
    return "renderer contract"


def painter(work):
    out = work / "paint"
    sh(sys.executable, KIT / "kit.py", "mac", HERE / "paint", out)
    assert "paint: pass" in sh(out / "run")
    return "painter against supersampled shapes"


def wasm(work):
    return sh(sys.executable, HERE / "wasm_test.py", work / "wasm").strip()


def phone_client(work, sanitizer, *flags):
    out = work / "".join((sanitizer, *flags))
    out.mkdir()
    (out / "recorded.h").write_text("static const uint32_t vg_recorded_ranges[] = {0xf2c00000,0xf2d00000,0xf2d30000,0xf2d50000,0xf2d51000,0xf3d51000};\n"
                                    "static const uint32_t vg_recorded_pitch[] = {0};\n")
    sh("clang", "-std=gnu17", "-O1", "-g", f"-fsanitize={sanitizer}", *flags, "-DVIOLET_MESH_PHONE", f"-I{out}", f"-I{KIT}", f"-I{paths.SDK}", f"-I{paths.VULKAN}/include",
       HERE / "phone_test.c", KIT / "vg_frame.c", "-o", out / "test")
    text = sh(out / "test")
    assert "phone client: pass" in text and "WARNING: ThreadSanitizer" not in text, text
    return f"phone client ({' '.join((sanitizer, *flags))})"


def heap(work, *flags):
    out = work / f"heap{len(flags)}{flags[-1][-6:]}"
    sh("clang", "-std=gnu17", *flags, f"-I{KIT}", HERE / "heap/heap.c", "-o", out)
    assert "heap: ok" in sh(out)
    return f"phone memory ({flags[-1]})"


def objects(work):
    """A source or header that changed is compiled again, whatever its date says."""
    out = work / "objects"
    out.mkdir()
    game = types.SimpleNamespace(out=out, info={}, files=lambda _: [])
    source, header = out / "a.c", out / "a.h"

    def build(a, h):
        for path, text in ((source, a), (header, h)):
            path.write_text(text)
            os.utime(path, (1, 1))
        obj, = kit.objects(game, "o", "clang", [], [source])
        return obj.read_bytes(), obj.stat().st_mtime_ns

    code = '#include "a.h"\nint f(void) { return N; }\n'
    first = build(code, "#define N 1\n")
    assert build(code, "#define N 1\n") == first, "unchanged, but compiled again"
    second = build(code, "#define N 2\n")
    assert second[0] != first[0], "a changed header was missed"
    assert build(code.replace("N;", "N + 1;"), "#define N 2\n")[0] != second[0], "a changed source was missed"
    return "objects follow their sources"


def recording(work):
    out = work / "record"
    sh(sys.executable, KIT / "kit.py", "record", KIT / "sample", out)
    sh(sys.executable, KIT / "kit.py", "phone", KIT / "sample", out)
    sh(sys.executable, KIT / "kit.py", "verify", KIT / "sample", out)
    folder, binary = out / "record", out / "recorder"
    good = json.loads((folder / "program.json").read_text())

    def refused(name, change):
        bad = copy.deepcopy(good)
        change(bad)
        (folder / "program.json").write_text(json.dumps(bad))
        try:
            capture.pack(folder, binary)
        except (ValueError, KeyError, StopIteration):
            return
        finally:
            (folder / "program.json").write_text(json.dumps(good))
        raise AssertionError(f"accepted a recording with {name}")

    def rename(old, new):
        def change(m):
            for b in m["buffers"].values():
                if b["name"] == old:
                    b["name"] = new
        return change
    stream = next(a for a, b in good["buffers"].items() if b["name"] == "visibility stream")
    refused("no tile memory", rename("tile store cs", "other"))
    refused("a changed recorder", lambda m: m.update(recorder_sha256="0" * 64))
    refused("a changed fixture", lambda m: m.update(fixed_sha256="0" * 64))
    refused("too few repeats", lambda m: m.update(repeats=2))
    refused("reordered ranges", lambda m: m["mutable_ranges"].reverse())
    refused("a resized range", lambda m: m["mutable_ranges"][4].update(bytes=4096))
    refused("an input over the visibility stream", lambda m: m["mutable_ranges"][0].update(base=int(stream)))
    refused("nine command buffers", lambda m: m.update(commands=m["commands"][:1] * 9))
    refused("an altered allocation", lambda m: m["buffers"][stream].update(sha256="0" * 64))
    return "recording, signature, device decoder and bundle"


def main():
    work = Path(tempfile.mkdtemp(prefix="vg-kit-"))
    try:
        capture.driver(paths.CACHE)
        with concurrent.futures.ThreadPoolExecutor() as pool:
            jobs = [pool.submit(renderer, work), pool.submit(painter, work), pool.submit(wasm, work), pool.submit(recording, work), pool.submit(objects, work),
                    pool.submit(phone_client, work, "thread"), pool.submit(phone_client, work, "address"), pool.submit(phone_client, work, "address", "-DVG_FULL_SCREEN"),
                    pool.submit(heap, work, "-O1", "-g", "-fsanitize=thread"), pool.submit(heap, work, "-O1", "-g", "-fsanitize=address,undefined")]
            for job in jobs:
                print("pass:", job.result(), flush=True)
    finally:
        shutil.rmtree(work)


if __name__ == "__main__":
    main()
