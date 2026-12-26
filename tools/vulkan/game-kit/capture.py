"""Record, check, pack and sign one game's fixed GPU program. Never submits to a GPU."""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shlex
import shutil
import struct
import subprocess as sp
import sys
import tempfile

import paths

HERE = Path(__file__).resolve().parent
WIDTH, HEIGHT, PITCH = 720, 1528, 3072  # kit.py: HEIGHT is 1600 for a full-screen game
DATA = (0xF2C00000, 0xFCC00000)
CODE = (0xF1100000, 0xF1140000)
LABELS = ["w4_vertices", "w4_indices", "w4_instances", "w4_uniforms", "w4_atlas", "w4_indexed_draws"]
SIZES = [1048576, 196608, 131072, 928, 16777216, 960]
MESA = "mesa-26.3.3"
sha = lambda data: hashlib.sha256(data).hexdigest()


def once(text, old, new):
    if text.count(old) != 1:
        raise RuntimeError("recording interface changed: " + old)
    return text.replace(old, new)


def driver(cache, large_visibility=False):
    """Turnip with a recording allocator. Cached by the exact inputs; the Mesa tree is not modified.
    large_visibility gives each column of the picture four times the triangle visibility memory."""
    native = paths.HARDWARE / "build/turnip-modern"
    source = native / MESA / "src/freedreno/vulkan"
    hook = (HERE / "record.cc").read_text()
    inputs = [hook.encode(), (source / "tu_knl_offline.cc").read_bytes(), (source / "tu_queue.cc").read_bytes(), Path(__file__).read_bytes()]
    if large_visibility:
        inputs.append((source / "tu_device.cc").read_bytes())
    key = sha(b"".join(hashlib.sha256(i).digest() for i in inputs))[:16]
    out = Path(cache) / ("driver-" + key)
    if (out / "record.dylib").is_file():
        return out / "record.dylib"
    Path(cache).mkdir(parents=True, exist_ok=True)
    work = Path(tempfile.mkdtemp(dir=cache))
    text = (source / "tu_knl_offline.cc").read_text()
    text = once(text, "VkMemoryPropertyFlags,tu_bo_alloc_flags,", "VkMemoryPropertyFlags,tu_bo_alloc_flags flags,")
    text = once(text, "bo->iova=(uintptr_t)bo->map;", "track(bo, flags, name);")
    text = once(text, "free(bo->map);", "untrack(bo);free(bo->map);")
    (work / "record.cc").write_text(hook + text)
    (work / "resolve.cc").write_text(f'#include "{(source / "tu_queue.cc").resolve()}"\n' + """
/* The queue normally gives each frame its visibility memory at submit time.
 * Do that here, so the recording owns one private, fixed stream. */
extern "C" int prepare_visibility(VkQueue qh, VkCommandBuffer ch);
extern "C" int prepare_visibility(VkQueue qh, VkCommandBuffer ch) {
  auto *q = (tu_queue *)qh;
  auto *cmd = (tu_cmd_buffer *)ch;
  if (!q || !cmd || cmd->usage_flags & VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT) return -1;
  return cmd->vsc_size ? resolve_vis_stream_patchpoints(q, nullptr, nullptr, &cmd, 1) : VK_SUCCESS;
}
""")
    units = [("tu_knl_offline.cc", "record"), ("tu_queue.cc", "resolve")]
    if large_visibility:
        text = (source / "tu_device.cc").read_text()
        (work / "device.cc").write_text(once(text, "vsc_prim_strm_pitch = 0x4000 + VSC_PAD", "vsc_prim_strm_pitch = 0x10000 + VSC_PAD"))
        units.append(("tu_device.cc", "device"))
    lib = "src/freedreno/vulkan/libvulkan_freedreno.dylib"
    build = native / "mbuild"
    commands = [shlex.split(c) for c in sp.check_output([paths.HARDWARE / "build/turnip-tools/.venv/bin/ninja", "-t", "commands", lib], cwd=build, text=True).splitlines()]
    link = next(c for c in commands if lib in c and "-c" not in c)
    for unit, replacement in units:
        obj = f"{lib}.p/{unit}.o"
        compile_cmd = next(c for c in commands if obj in c and "-c" in c)
        sp.run([*compile_cmd[:compile_cmd.index("-MD")], "-o", str(work / f"{replacement}.o"), "-c", str(work / f"{replacement}.cc")], cwd=build, check=True)
        link[link.index(obj)] = str(work / f"{replacement}.o")
    link[link.index(lib)] = str(work / "record.dylib")
    sp.run(link, cwd=build, check=True)
    try:
        work.rename(out)
    except OSError:  # another build finished first with the same inputs
        shutil.rmtree(work)
    return out / "record.dylib"


def inspect(folder, stdout):
    buffers, commands, spans, ranges, outputs, pitches = {}, [], [], [], [], []
    for line in stdout.splitlines():
        kind, _, rest = line.partition(" ")
        if kind == "BO":
            address, length, flags, name = rest.split(" ", 3)
            base, size, flags = int(address, 16), int(length), int(flags)
            code = name == "pipeline_suballoc"
            end = base + ((size + 4095) & ~4095)
            lo, hi = CODE if code else DATA
            if size <= 0 or base % 4096 or not lo <= base < end <= hi or any(base < b and a < end for a, b in spans):
                raise ValueError(f"allocation {name} is outside the profile or overlaps")
            if code and not flags & 2:
                raise ValueError("shader memory must be read-only")
            data = (folder / f"{base:x}.bin").read_bytes()
            if len(data) != size:
                raise ValueError("truncated allocation")
            spans.append((base, end))
            buffers[base] = dict(name=name, size=size, flags=flags, sha256=sha(data))
        elif kind == "IB":
            base, offset, size = rest.split()
            commands.append(dict(base=int(base, 16), offset=int(offset), bytes=int(size)))
        elif kind == "MUTABLE":
            label, address, length = rest.split()
            ranges.append((label, int(address, 16), int(length)))
        elif kind == "READBACK":
            address, length = rest.split()
            outputs.append(("output", int(address, 16), int(length)))
        elif kind == "PITCH":
            pitches.append(int(rest.split()[1]))

    def place(item):
        label, address, length = item
        owner = [b for b, v in buffers.items() if b <= address and address + length <= b + v["size"]]
        if len(owner) != 1 or length <= 0 or buffers[owner[0]]["name"] == "pipeline_suballoc":
            raise ValueError(f"{label} is not inside one data allocation")
        return dict(label=label, base=address, buffer=owner[0], offset=address - owner[0], bytes=length)

    for c in commands:
        if c["base"] not in buffers or c["bytes"] <= 0 or (c["offset"] | c["bytes"]) % 4 or c["offset"] + c["bytes"] > buffers[c["base"]]["size"]:
            raise ValueError("command range outside its allocation")
    if len(outputs) != 1 or outputs[0][2] != PITCH * HEIGHT:
        raise ValueError(f"expected one 720x{HEIGHT} output with a 3072-byte pitch")
    return dict(buffers={str(k): v for k, v in buffers.items()}, commands=commands, mutable_ranges=[place(r) for r in ranges],
                readback=place(outputs[0]), pitches=pitches, reserved=sum(b - a for a, b in spans))


def capture(binary, dylib, out, repeat=3):
    out = Path(out)
    if out.exists():
        shutil.rmtree(out)  # our own previous recording
    out.mkdir(parents=True)
    env = dict(os.environ, VIOLET_VULKAN_LIBRARY=str(dylib), MESA_SHADER_CACHE_DISABLE="true", TU_DEBUG="gmem")
    for key in ("MESA_VK_VERSION_OVERRIDE", "MESA_VK_DEVICE_SELECT"):
        env.pop(key, None)
    baseline = None
    for i in range(repeat):
        folder = out / f"run{i}"
        folder.mkdir()
        done = sp.run([str(binary)], cwd=folder, env=env, text=True, capture_output=True, timeout=120)
        (folder / "resources.txt").write_text(done.stdout + done.stderr)
        if done.returncode:
            raise RuntimeError(f"recorder exited {done.returncode}: {done.stderr[-2000:]}")
        meta = inspect(folder, done.stdout)
        if baseline is None:
            baseline = meta
        elif meta != baseline:
            raise ValueError(f"recording changed on repetition {i + 1}")
    words = b"".join(struct.pack("<II", int(base) + 4 * i, w) for base in sorted(baseline["buffers"], key=int)
                     for i, (w,) in enumerate(struct.iter_unpack("<I", (out / "run0" / f"{int(base):x}.bin").read_bytes())) if w)
    (out / "program.fixed").write_bytes(words)
    baseline.update(tiled=True, repeats=repeat, recorder_sha256=sha(Path(binary).read_bytes()), fixed_sha256=sha(words), driver_sha256=sha(Path(dylib).read_bytes()))
    (out / "program.json").write_text(json.dumps(baseline, indent=2) + "\n")
    return baseline


def pack(folder, binary):
    """Re-derive the service message from a recording, checking every rule on the way."""
    folder = Path(folder)
    m = json.loads((folder / "program.json").read_text())
    raw = (folder / "program.fixed").read_bytes()
    if not m["tiled"] or m["repeats"] < 3 or sha(raw) != m["fixed_sha256"] or sha(Path(binary).read_bytes()) != m["recorder_sha256"]:
        raise ValueError("recording does not belong to this build")
    for i in range(m["repeats"]):
        for base, b in m["buffers"].items():
            if sha((folder / f"run{i}/{int(base):x}.bin").read_bytes()) != b["sha256"]:
                raise ValueError("saved recording was altered")
    ranges = m["mutable_ranges"]
    if [r["label"] for r in ranges] != LABELS or [r["bytes"] for r in ranges] != SIZES:
        raise ValueError("the six typed ranges are missing, reordered or resized")
    if any(r["base"] % 4096 or m["buffers"][str(r["buffer"])]["name"] != "vkAlloc()" for r in ranges):
        raise ValueError("typed range is unaligned or not app data")
    names = [b["name"] for b in m["buffers"].values()]
    if "tile store cs" not in names:
        raise ValueError("this recording does not use tile memory")
    streams = [(int(a), b) for a, b in m["buffers"].items() if b["name"] == "visibility stream"]
    if len(streams) > 1 or any("vsc" in n.lower() for n in names):
        raise ValueError("unexpected visibility memory")
    pairs = list(struct.iter_unpack("<II", raw))
    values = dict(pairs)
    for start, b in streams:
        end = start + b["size"]
        # Empty, private, and really referenced by the binning commands.
        if b["sha256"] != sha(bytes(b["size"])) or any(r["base"] < end and start < r["base"] + r["bytes"] for r in ranges):
            raise ValueError("visibility memory is not private")
        if sum(start <= v < end and not values.get(a + 4) for a, v in pairs) < 3:
            raise ValueError("visibility memory is not connected")
    if not 1 <= len(m["commands"]) <= 8 or any(m["buffers"][str(c["base"])]["name"] != "cmd cs" for c in m["commands"]):
        raise ValueError(f"{len(m['commands'])} command buffers; the service runs one to eight")
    # Arrakis is proven to 16 KiB per primary command buffer.
    if max(c["bytes"] for c in m["commands"]) > 16384:
        raise ValueError("primary command buffer exceeds 16 KiB")
    mutable = [(r["base"], r["bytes"]) for r in ranges]
    commands = [(c["base"] + c["offset"], c["bytes"]) for c in m["commands"]]
    arena = max(int(a) + ((b["size"] + 4095) & ~4095) for a, b in m["buffers"].items() if b["name"] != "pipeline_suballoc") - DATA[0]
    fixed = sorted((a, w) for a, w in pairs if not any(b <= a < b + n for b, n in mutable))
    payload = b"".join(struct.pack("<II", *p) for p in commands + mutable + fixed)
    message = struct.pack("<8s6I32s", b"VKM5A610", WIDTH, HEIGHT, arena, m["readback"]["base"], len(commands), len(mutable), hashlib.sha256(payload).digest()) + payload
    if len(message) + 64 > 262144:
        raise ValueError(f"program is {len(message) + 64} bytes; the service accepts 262144")
    return message, m


def report(message, meta, program):
    code = [b for b in meta["buffers"].values() if b["name"] == "pipeline_suballoc"]
    return dict(profile="development-only tiled recording", program_bytes=len(program), program_sha256=sha(program), limit_bytes=262144,
                arena_bytes=struct.unpack_from("<I", message, 16)[0], shader_memory_bytes=sum(b["size"] for b in code),
                command_buffers=[c["bytes"] for c in meta["commands"]], recordings=2 * meta["repeats"],
                visibility_stream=[b["size"] for b in meta["buffers"].values() if b["name"] == "visibility stream"],
                recorder_sha256=meta["recorder_sha256"], driver_sha256=meta["driver_sha256"], fixed_sha256=meta["fixed_sha256"],
                verified_on_phone=False)


def _trust():
    folder = paths.HARDWARE / "tools/vulkan/app-trust"
    sys.path.insert(0, str(folder))
    spec = importlib.util.spec_from_file_location("violet_shader_trust", folder / "sign.py")
    trust = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(trust)
    trust.ROOT = paths.TRUST.resolve()
    if not (trust.ROOT / "build/vulkan-app-trust/compiler.pem").is_file():
        raise SystemExit("the existing development shader key is required; this tool never creates one")
    return trust


def sign(message):
    trust = _trust()
    key, point = trust.identity()
    signature = trust.package_sign.der_to_raw(sp.check_output(["openssl", "dgst", "-sha256", "-sign", key], input=message))
    if not trust.package_sign.openssl_verify(point, message, signature):
        raise RuntimeError("signature self-check failed")
    return message + signature, point


def verify_signature(program):
    trust = _trust()
    _, point = trust.identity()
    bad = bytearray(program[:-64])
    bad[-1] ^= 1
    if not trust.package_sign.openssl_verify(point, program[:-64], program[-64:]) or trust.package_sign.openssl_verify(point, bytes(bad), program[-64:]):
        raise SystemExit("signature check failed")


def device_decode(program, work):
    """Run the phone service's own decoder over the program and its typed ranges."""
    with tempfile.TemporaryDirectory(dir=work) as tmp:
        tmp = Path(tmp)
        (tmp / "p").write_bytes(program[:-64])
        (tmp / "t.rs").write_text(f'''#[path="{paths.DECODER}"] mod mesh;
fn main() {{
  let b = std::fs::read(r"{tmp / 'p'}").unwrap();
  let (m, _) = mesh::Layout::decode(&b, 720, {HEIGHT}).expect("the device decoder refused this program");
  assert_eq!(m.pitch, 3072);
  for (i, s) in m.uploads.iter().filter(|s| s.len > 0).enumerate() {{
    let n = [32usize, 4, 128, 928, 4, 960][i];
    assert!(m.accepts(s.start, &vec![0; n]), "typed range {{i}}");
  }}
  assert!(!m.accepts(0xf1100000, &[0; 4]), "shader memory is writable");
  assert!(!m.accepts(m.ib[0].start, &[0; 4]), "commands are writable");
}}''')
        sp.run([paths.RUSTC, "--edition=2021", "-Awarnings", tmp / "t.rs", "-o", tmp / "t"], check=True)
        sp.run([tmp / "t"], check=True)
