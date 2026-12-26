#!/usr/bin/env python3
"""Build one game for the native Violet Vulkan renderer.

  kit.py mac GAME OUT      Mac renderer and the game's host program (images, tests)
  kit.py record GAME OUT   two independent sets of three recordings, checked and signed
                           with the existing development shader key
  kit.py phone GAME OUT    the app bundle, bound to that exact signed recording
  kit.py verify GAME OUT   re-check a finished recording and bundle

GAME holds game.json, sources and shaders. OUT is outside the repository.
Nothing here talks to a phone or publishes anything.
"""
import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess as sp
import sys
import tempfile

import capture
import paths

HERE = Path(__file__).resolve().parent
sha = lambda data: hashlib.sha256(data).hexdigest()


def run(*cmd, **kw):
    done = sp.run([str(c) for c in cmd], **kw)
    if done.returncode:
        raise SystemExit(f"{Path(str(cmd[0])).name} failed ({done.returncode})")


class Game:
    def __init__(self, folder, out):
        self.dir, self.out = Path(folder).resolve(), Path(out).resolve()
        self.out.mkdir(parents=True, exist_ok=True)
        self.info = json.loads((self.dir / "game.json").read_text())
        unknown = set(self.info) - {"name", "id", "sources", "passes", "shaders", "host", "phone",
                                    "flags", "phone_flags", "includes", "caps", "shader_flags", "assets", "libs", "paint", "prepare", "game", "vendor", "large_arena", "large_visibility", "warm_mb", "full_screen"}
        if unknown:
            raise SystemExit(f"game.json: unknown keys {sorted(unknown)}")
        if self.info.get("large_arena"):
            self.info.setdefault("flags", []).append("-DVG_LARGE_ARENA")
        if self.info.get("full_screen"):
            self.info.setdefault("flags", []).append("-DVG_FULL_SCREEN")
        capture.HEIGHT = 1600 if self.info.get("full_screen") else 1528
        capture.SIZES[4] = 22376448 if self.info.get("large_arena") else 16777216
        if self.info.get("prepare"):
            (self.out / "gen").mkdir(exist_ok=True)
            run(sys.executable, self.dir / self.info["prepare"], self.out / "gen")

    def find(self, name):
        """A file beside game.json, or `gen:pattern` for files the prepare step made."""
        if not name.startswith("gen:"):
            return [(self.dir / name).resolve()]
        found = sorted((self.out / "gen").glob(name[4:]))
        if not found:
            raise SystemExit(f"nothing matches {name}")
        return found

    def files(self, key):
        extra = {"sources": ["vg_paint.c"], "passes": ["vg_paint_vulkan.c"], "shaders": ["paint.vert", "paint.frag", "plain.vert", "plain.frag"]}
        kit = [HERE / "paint" / f for f in extra.get(key, [])] if self.info.get("paint") else []
        return kit + [p for f in self.info.get(key, []) for p in self.find(f)]

    def includes(self):
        return [f"-I{self.dir}", f"-I{HERE}", f"-I{self.out / 'shaders'}", f"-I{self.out / 'gen'}",
                *(f"-I{self.out / 'gen' / p[4:] if p.startswith('gen:') else (self.dir / p).resolve()}" for p in self.info.get("includes", []))]


def shaders(game):
    """Compile and validate every shader, as C arrays named file_stage."""
    out = game.out / "shaders"
    out.mkdir(exist_ok=True)

    def one(src):
        name = src.name.replace(".", "_").replace("-", "_")
        spv = out / (name + ".spv")
        run(paths.GLSLC, "--target-env=vulkan1.3", "-O", "-I", src.parent, f"-DVG_H={capture.HEIGHT}.0", f"-DVG_SAFE_TOP={capture.HEIGHT - 1528}.0", *game.info.get("shader_flags", []), src, "-o", spv)
        run(paths.SPIRV_VAL, "--target-env", "vulkan1.3", spv)
        words = struct.unpack(f"<{spv.stat().st_size // 4}I", spv.read_bytes())
        body = ",".join(f"0x{w:x}" for w in words)
        text = f"static const uint32_t {name}[] = {{{body}}};\n"
        header = out / (name + ".h")
        if not header.exists() or header.read_text() != text:
            header.write_text(text)

    with concurrent.futures.ThreadPoolExecutor() as pool:
        list(pool.map(one, game.files("shaders")))


COMMON = ["-std=gnu17", "-O2", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Wno-unused-parameter"]


def objects(game, folder, compiler, flags, sources):
    """Compile in parallel; keep objects whose command and included files are unchanged."""
    out = game.out / folder
    out.mkdir(exist_ok=True)
    jobs = [(p, []) for p in sources]
    if folder != "recorder.o":  # the recorder needs only the layout and the passes
        jobs += [(p, []) for p in game.files("game")]
        jobs += [(p, group.get("flags", [])) for group in game.info.get("vendor", []) for f in group["files"] for p in game.find(f)]

    def one(job):
        source, extra = job
        obj = out / f"{source.stem}-{sha(str(source).encode())[:8]}.o"
        deps, stamp = obj.with_suffix(".d"), obj.with_suffix(".cmd")
        command = [str(c) for c in (compiler, *flags, *extra, "-c", source, "-o", obj)]
        # By content, not by date: a source copied in with its old date is still new here.
        def now():
            files = map(Path, deps.read_text().replace("\\\n", " ").split(":", 1)[1].split())
            return "\n".join([*command, *(f"{sha(f.read_bytes()) if f.exists() else 'gone'} {f}" for f in files)])

        if obj.exists() and deps.exists() and stamp.exists() and stamp.read_text() == now():
            return obj
        stamp.unlink(missing_ok=True)
        run(*command, "-MD", "-MF", deps)
        stamp.write_text(now())
        return obj

    with concurrent.futures.ThreadPoolExecutor(4) as pool:
        return list(pool.map(one, jobs))


def mac(game):
    binary, wrapper = game.out / "host", game.out / "run"
    for old in (binary, wrapper):
        old.unlink(missing_ok=True)  # a failed build must not leave the last one to be tested
    shaders(game)
    built = objects(game, "host.o", "clang", [*COMMON, *game.info.get("flags", []), f"-I{paths.VULKAN}/include", *game.includes()],
                    [HERE / "vg_frame.c", HERE / "vg_vulkan.c", *game.files("sources"), *game.files("passes"), *game.files("host")])
    run("clang", *(f for f in game.info.get("flags", []) if f.startswith("-fsanitize")), *built, "-lm", "-o", binary)
    wrapper.write_text(f'#!/bin/sh\nMVK_CONFIG_LOG_LEVEL=1 VIOLET_VULKAN_LIBRARY="{paths.MOLTENVK}" exec "{binary}" "$@"\n')
    wrapper.chmod(0o755)
    print(wrapper)


def recorder(game):
    shaders(game)
    binary = game.out / "recorder"
    # No debug paths: the same sources must give the same recorder.
    flags = [f for f in COMMON if f != "-g"]
    built = objects(game, "recorder.o", "clang", [*flags, "-DVIOLET_OFFLINE_RECORD", *game.info.get("flags", []), f"-I{paths.VULKAN}/include", *game.includes()],
                    [HERE / "vg_frame.c", HERE / "vg_vulkan.c", HERE / "record_main.c", *game.files("sources"), *game.files("passes")])
    run("clang", *built, "-lm", "-o", binary)
    return binary


def record(game):
    binary = recorder(game)
    driver = capture.driver(paths.CACHE, bool(game.info.get("large_visibility")))
    with concurrent.futures.ThreadPoolExecutor(2) as pool:
        first, second = pool.map(lambda n: capture.capture(binary, driver, game.out / n), ("record", "check"))
    message, meta = capture.pack(game.out / "record", binary)
    again, other = capture.pack(game.out / "check", binary)
    if message != again or meta != other:
        raise SystemExit("two independent recordings differ")
    binary_program, point = capture.sign(message)
    service = game.out / "service"
    service.mkdir(exist_ok=True)
    (service / "program.vkm").write_bytes(binary_program)
    (service / "compiler-public.bin").write_bytes(point)
    report = capture.report(message, meta, binary_program)
    report["large_visibility"] = bool(game.info.get("large_visibility"))
    (service / "profile.json").write_text(json.dumps(report, indent=2) + "\n")
    (service / "recorded.h").write_text(
        "static const uint32_t vg_recorded_ranges[] = {" + ",".join(f"0x{r['base']:x}" for r in meta["mutable_ranges"]) + "};\n"
        "static const uint32_t vg_recorded_pitch[] = {" + ",".join(map(str, meta["pitches"] or [0])) + "};\n")
    print(json.dumps(report, indent=2))


def phone(game, defines=(), name="app"):
    program = game.out / "service/program.vkm"
    if not program.is_file():
        raise SystemExit("run `kit.py record` first")
    verify_program(game)
    out = game.out / name
    out.mkdir(exist_ok=True)
    clang, flags, link, tail = paths.phone_toolchain()
    (out / "program.S").write_text('.section .rodata\n.balign 8\n.global vg_program,vg_program_end\nvg_program:\n.incbin "'
                                  + str(program) + '"\nvg_program_end:\n')
    main = out / "main"
    built = objects(game, f"{name}.o", clang, [*flags, "-O3", "-D_GNU_SOURCE", "-DVIOLET_MESH_PHONE", f"-ffile-prefix-map={game.out}/=", f"-ffile-prefix-map={HERE.parent}/=", f"-DVG_WARM_MB={game.info.get('warm_mb', 8)}", *defines, *game.info.get("flags", []), *game.info.get("phone_flags", []),
        f"-I{paths.VULKAN}/include", f"-I{paths.SDK}", f"-I{HERE / 'compat'}", f"-I{game.out / 'service'}", *game.includes()],
        [HERE / "vg_frame.c", HERE / "vg_phone.c", HERE / "vg_heap.c", *game.files("sources"), *game.files("phone")])
    # The program is embedded by path, so its object is always made afresh.
    run(clang, *flags, *link, *built, out / "program.S",
        "-Wl,--build-id=sha1", "-Wl,--gc-sections", "-Wl,--strip-all", "-lm", *game.files("libs"), *tail, "-o", main)
    data = main.read_bytes()
    problems = paths.elf_problems(data)
    if problems:
        raise SystemExit(problems)
    private = [str(p) for p in (Path.home(), paths.REPO, game.out) if str(p).encode() in data]
    if private:
        raise SystemExit(f"the app contains this computer's folder names: {', '.join(private)}")
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        tree = Path(tmp)
        (tree / "main").write_bytes(data)
        (tree / "main").chmod(0o755)
        for asset in game.files("assets"):
            shutil.copy2(asset, tree / asset.name)
        blob = paths.pack_bundle(tree, "main", "".join(f"{line}\n" for line in game.info.get("caps", [])))
    bundle = out / (game.info["id"] + ".vbdl")
    bundle.write_bytes(blob)
    result = dict(id=game.info["id"], bundle=str(bundle), bytes=len(blob), sha256=sha(blob), program_sha256=sha(program.read_bytes()))
    (out / "bundle.json").write_text(json.dumps(result, indent=2) + "\n")
    print(json.dumps(result, indent=2))


def verify_program(game):
    """The program must match the current sources, both recordings, its signature and the device decoder."""
    # This setting changes the driver that records, not the recorder.
    if json.loads((game.out / "service/profile.json").read_text()).get("large_visibility", False) != bool(game.info.get("large_visibility")):
        raise SystemExit("large_visibility changed: run `kit.py record` again")
    binary = recorder(game)
    message, meta = capture.pack(game.out / "record", binary)
    again, _ = capture.pack(game.out / "check", binary)
    program = (game.out / "service/program.vkm").read_bytes()
    if message != again or program[:-64] != message:
        raise SystemExit("signed program does not match the recordings")
    capture.verify_signature(program)
    capture.device_decode(program, game.out)
    return meta


def verify(game):
    verify_program(game)
    for path in game.out.glob("*/bundle.json"):
        info = json.loads(path.read_text())
        if sha(Path(info["bundle"]).read_bytes()) != info["sha256"] or info["program_sha256"] != sha((game.out / "service/program.vkm").read_bytes()):
            raise SystemExit(f"{path.parent.name}: bundle does not match the verified program")
        print(f"{path.parent.name}: bundle matches")
    print("recording, signature and device decoder: pass")


def main():
    cli = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    cli.add_argument("step", choices=["mac", "record", "phone", "verify"])
    cli.add_argument("game")
    cli.add_argument("out")
    cli.add_argument("-D", dest="defines", action="append", default=[], help="phone build define")
    cli.add_argument("--variant", default="app", help="phone build folder name")
    args = cli.parse_args()
    game = Game(args.game, args.out)
    if args.step == "phone":
        phone(game, [f"-D{d}" for d in args.defines], args.variant)
    else:
        dict(mac=mac, record=record, verify=verify)[args.step](game)


if __name__ == "__main__":
    main()
