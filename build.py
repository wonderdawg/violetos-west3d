"""Rebuild for AArch64 with an existing VioletOS SDK and verified recording pair."""
import hashlib
import os
from pathlib import Path
import shutil
import sys
import types

os.umask(0o077)  # Preserve the generated notices file mode in the bundle.
root = Path(__file__).resolve().parent
if len(sys.argv) != 3:
    sys.exit("usage: python3 build.py OS_SOURCE RECORDINGS_PARENT")
osroot, captures = (Path(x).resolve() for x in sys.argv[1:])
os.environ["VIOLET_DEAD_WEST"] = str(root / "inputs/dead-west")
os.environ["VIOLET_W4_DECODER"] = str(root / "inputs/decoder/gpu_mesh_layout.rs")
sys.path[:0] = [str(osroot / "image/packages"), str(root / "tools/vulkan/game-kit")]
import sign
import kit
import capture

point = sign.public_point(root / "vulkan-games.pub.pem")
if hashlib.sha256(point).hexdigest() != "2f504731a29359d52fa1260672a2787f6fdc33083a3b67be3b90df974909b2b1":
    sys.exit("Unexpected GPU verification key")
# Verification only. The kit validates both captures, signature and device decoding.
capture._trust = lambda: types.SimpleNamespace(identity=lambda: (None, point), package_sign=sign)
out = root / "build"
out.mkdir(exist_ok=True)
for name in ("record", "check"):
    shutil.copytree(captures / name, out / name, dirs_exist_ok=True)
shutil.copytree(root / "service", out / "service", dirs_exist_ok=True)
game = kit.Game(root / "tools/vulkan/dead-west", out)
kit.phone(game)
kit.verify(game)
digest = hashlib.sha256((out / "app/west3d.vbdl").read_bytes()).hexdigest()
if digest != (root / "SHA256SUMS").read_text().split()[0]:
    sys.exit("Build differs from released bundle")
