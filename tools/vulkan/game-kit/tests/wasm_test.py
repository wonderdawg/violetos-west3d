#!/usr/bin/env python3
"""Every numeric instruction on awkward operands: translated C against Node."""
from pathlib import Path
import struct
import subprocess as sp
import sys

WASM = Path(__file__).resolve().parent.parent / "wasm"
sys.path.insert(0, str(WASM))
import wasm2c

CODE = {v: k for k, v in wasm2c.TYPES.items()}
FORMAT = {"i32": "<I", "i64": "<Q", "f32": "<I", "f64": "<Q"}
VALUES = {
    "i32": [0, 1, 7, 31, 32, 0x7fffffff, 0x80000000, 0xffffffff, 0x12345678, 0xfffffff9],
    "i64": [0, 1, 7, 63, 64, 2**63 - 1, 2**63, 2**64 - 1, 0x123456789abcdef0, 2**64 - 9],
    "f32": [struct.unpack("<I", struct.pack("<f", v))[0] for v in (0., -0., 1., -1.5, 2.5, 3.5, 1e-40, 1e9, -3e9, 5e18, 1e20, float("inf"), float("-inf"))] + [0x7fc00000],
    "f64": [struct.unpack("<Q", struct.pack("<d", v))[0] for v in (0., -0., 1., -1.5, 2.5, 3.5, 5e-324, 1e9, -3e9, 5e18, 1e20, float("inf"), float("-inf"))] + [0x7ff8 << 48],
}


def leb(n):
    out = bytearray()
    while True:
        out.append(n & 127 | (128 if n > 127 else 0))
        n >>= 7
        if not n:
            return bytes(out)


def section(kind, items):
    body = leb(len(items)) + b"".join(items)
    return bytes([kind]) + leb(len(body)) + body


def main():
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    ops = [(bytes([c]), n, a, r) for c, (n, a, r, _) in sorted(wasm2c.OPS.items())]
    ops += [(b"\xfc" + bytes([i]), 1, ("f32", "f64")[i >> 1 & 1], ("i32", "i64")[i >> 2]) for i in range(8)]
    types, funcs, exports, bodies = [], [], [], []
    load, store = {"i32": 0x28, "i64": 0x29, "f32": 0x2a, "f64": 0x2b}, {"i32": 0x36, "i64": 0x37, "f32": 0x38, "f64": 0x39}
    types = [b"\x60\0\0"]
    for i, (code, n, a, r) in enumerate(ops):
        # f(): mem[16] = op(mem[0], mem[8]), so NaN bits pass through untouched.
        body = b"\0" + b"\x41\x10" + b"".join(bytes([0x41, 8 * k, load[a], 0, 0]) for k in range(n)) + code + bytes([store[r], 0, 0, 0x0b])
        funcs.append(b"\0")
        name = f"t{i}".encode()
        exports.append(leb(len(name)) + name + b"\0" + leb(i))
        bodies.append(leb(len(body)) + body)
    exports.append(b"\6memory\2\0")
    (out / "ops.wasm").write_bytes(b"\0asm\1\0\0\0" + section(1, types) + section(3, funcs) + section(5, [b"\0\1"]) + section(7, exports) + section(10, bodies))
    sp.run([sys.executable, WASM / "wasm2c.py", out / "ops.wasm", out, "ops", "1"], check=True, stdout=sp.DEVNULL)

    cases = [(i, x, y) for i, (_, n, a, _) in enumerate(ops) for x in VALUES[a] for y in (VALUES[a] if n == 2 else [0])]
    rows = ",".join(f"[{i},{x}n,{y}n]" for i, x, y in cases)
    node = f"""const m=new WebAssembly.Instance(new WebAssembly.Module(require('fs').readFileSync({str(out / 'ops.wasm')!r}))).exports,v=new DataView(m.memory.buffer);
for(const [i,x,y] of [{rows}]){{v.setBigUint64(0,x,true);v.setBigUint64(8,y,true);v.setBigUint64(16,0n,true);let t='';try{{m['t'+i]()}}catch{{t='trap'}}console.log(t||v.getBigUint64(16,true).toString())}}"""
    (out / "ops.cjs").write_text(node)
    want = sp.run(["node", out / "ops.cjs"], check=True, capture_output=True, text=True).stdout.split()

    calls = ",".join(f"ops_t{i}" for i in range(len(ops)))
    (out / "main.c").write_text(f"""#include "ops.h"
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
static _Alignas(16) uint8_t b[65536 + 64];
static sigjmp_buf j;
static void trap(int s) {{ (void)s; siglongjmp(j, 1); }}
static void (*const f[])(uint8_t *) = {{{calls}}};
static const struct {{ int i; uint64_t x, y; }} c[] = {{{",".join(f"{{{i},{x}ull,{y}ull}}" for i, x, y in cases)}}};
int main(void) {{
  uint8_t *m = b + 64; ops_start(m, 1); signal(SIGTRAP, trap); signal(SIGILL, trap);
  for (unsigned k = 0; k < sizeof c / sizeof *c; k++) {{
    uint64_t r = 0; memcpy(m, &c[k].x, 8); memcpy(m + 8, &c[k].y, 8); memcpy(m + 16, &r, 8);
    if (sigsetjmp(j, 1)) {{ puts("trap"); continue; }}
    f[c[k].i](m); memcpy(&r, m + 16, 8); printf("%llu\\n", (unsigned long long)r);
  }}
}}""")
    sp.run(["clang", "-std=gnu17", "-O2", "-ffp-contract=off", "-fno-strict-aliasing", "-w", *map(str, out.glob("*.c")), "-lm", "-o", out / "ops"], check=True)
    got = sp.run([out / "ops"], check=True, capture_output=True, text=True).stdout.split()

    def same(i, a, b):
        if a == b or "trap" in (a, b):
            return a == b
        kind = ops[i][3]  # which NaN an operation makes is the machine's choice
        if kind[0] != "f":
            return False
        top, mask = (0x7f800000, 0x7fffff) if kind == "f32" else (0x7ff << 52, (1 << 52) - 1)
        return all(int(v) & top == top and int(v) & mask for v in (a, b))
    bad = [(ops[c[0]][0].hex(), c, a, b) for c, a, b in zip(cases, want, got) if not same(c[0], a, b)]
    if bad or len(want) != len(got) or len(want) != len(cases):
        raise SystemExit(f"{len(bad)} of {len(cases)} differ: {bad[:8]}")
    print(f"wasm: pass, {len(ops)} instructions, {len(cases)} cases")


if __name__ == "__main__":
    main()
