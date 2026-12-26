# Dead West 3D

Play the Vulkan edition of Dead West on a compatible AArch64 VioletOS phone. Look for **West3d** in the phone Store or download **west3d-aarch64.vbdl** from [Releases](https://github.com/wonderdawg/violetos-west3d/releases).

This edition installs as `west3d` and saves to `/data/west3d.web`. It can live alongside the original Dead West. It requires a VioletOS image that supports the large GPU arena and trusts the included GPU program. Tested on a Moto G Play 2024 running VioletOS 22.

## Source and build

Based on [Dead West by Leanderlorenzo](https://github.com/Leanderlorenzo/Dead-West-Violet-OS/tree/b6326448). The browser game, prepared art and audio are under `inputs/dead-west`. The native port and Vulkan kit are under `tools/vulkan`. See [dependency notices](NOTICES.txt) and the [VioletOS tools license](tools/LICENSE). The tools license does not grant rights to the original game content.

Building requires the VioletOS developer environment on macOS. The SDK, vendor sources and raw GPU capture pair are external inputs. The public key and signed GPU program are included for verification. No signing keys are needed to reproduce the unchanged program.

1. Set the SDK and compiler paths described in `tools/vulkan/game-kit/paths.py`. Use the AArch64 SDK, Vulkan headers, shader tools and Rust decoder toolchain.
2. Set `VIOLET_WEST_VENDOR` to a directory containing quickjs-2025-09-13, plutovg-1.2.0 and zlib-1.3.1. Set `VIOLET_ESBUILD` to the esbuild 0.25.12 module.
3. Run `python3 build.py /path/to/VioletOS /path/to/captures` with the original matching `record` and `check` directories. The script validates the captures against the compiled recorder and compares the resulting package with SHA256SUMS. GPU command changes require a new recording and authorized signature.

To verify a downloaded release, put both release files in the same folder and run `shasum -a 256 -c SHA256SUMS`.
