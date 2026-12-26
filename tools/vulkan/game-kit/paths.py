"""Where the local compilers live. Every path can be overridden by environment.
Each game's prepare.py names its own inputs the same way.

The Turnip build, MoltenVK and the AArch64 runtime are large, unpublished
inputs from the earlier Vulkan checkouts. They are read, never written."""
import os
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[2]
SCRATCH = Path(os.environ.get("VIOLET_SCRATCH", Path.home() / ".gemini/antigravity/scratch"))
HARDWARE = Path(os.environ.get("VIOLET_VULKAN_HARDWARE", SCRATCH / "VioletOS-vulkan-hardware"))
TRUST = Path(os.environ.get("VIOLET_W4_TRUST_ROOT", SCRATCH / "VioletOS-gpu-generation-review/image-source"))
DECODER = Path(os.environ.get("VIOLET_W4_DECODER", SCRATCH / "VioletOS-w4-memory-trial/clock-evidence/arr-sampling/speed-native/image/image-source/targets/moto-g-play-2024/gpu_mesh_layout.rs"))
VULKAN = Path(os.environ.get("VIOLET_MOLTENVK", SCRATCH / "VioletOS-vulkan-lab/.tools/MoltenVK/MoltenVK"))
MOLTENVK = VULKAN / "dynamic/dylib/macOS/libMoltenVK.dylib"
CACHE = Path(os.environ.get("VIOLET_KIT_CACHE", REPO / "build/vulkan-game-kit"))
SDK = HARDWARE / "apps/lib/violet/include"
NDK = Path(os.environ.get("ANDROID_NDK_HOME") or Path.home() / "Library/Android/sdk/ndk/28.2.13676358")
GLSLC = NDK / "shader-tools/darwin-x86_64/glslc"
SPIRV_VAL = NDK / "shader-tools/darwin-x86_64/spirv-val"
RUSTC = Path(os.environ.get("VIOLET_RUSTC", Path.home() / ".rustup/toolchains/1.98.1-aarch64-apple-darwin/bin/rustc"))


def _tools():
    if str(HARDWARE / "tools") not in sys.path:
        sys.path.insert(0, str(HARDWARE / "tools"))


def phone_toolchain():
    _tools()
    import build_initfs
    return build_initfs.c_toolchain("aarch64")


def elf_problems(data):
    _tools()
    import elf_check
    return elf_check.problems(elf_check.inspect(data, "aarch64"))


def pack_bundle(tree, main, caps):
    _tools()
    import vbundle
    return vbundle.pack_bundle(tree, main, caps)
