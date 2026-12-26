#!/usr/bin/env python3
"""Translate a self-contained WebAssembly module to C, bit for bit.

  python3 wasm2c.py module.wasm out_dir name [parts]

Browser games often keep their simulation and art in one compiled module.
Running that same module gives the phone the reference's exact arithmetic.

Every function takes the instance's memory as its first argument, so several
instances can run at once and a worker can draw from a copy. Globals live in the
WasmState just below memory address 0. Supports the MVP, sign extension,
saturating conversion and bulk memory; anything else is refused. Memory accesses
are not checked: translate only modules you already trust. Compile with
-ffp-contract=off -fno-strict-aliasing, or floating point will differ."""
import struct
import sys
from pathlib import Path

TYPES = {0x7f: "i32", 0x7e: "i64", 0x7d: "f32", 0x7c: "f64"}
C = {"i32": "uint32_t", "i64": "uint64_t", "f32": "float", "f64": "double"}

LOAD = {0x28: ("i32", "uint32_t"), 0x29: ("i64", "uint64_t"), 0x2a: ("f32", "float"), 0x2b: ("f64", "double"),
        0x2c: ("i32", "int8_t"), 0x2d: ("i32", "uint8_t"), 0x2e: ("i32", "int16_t"), 0x2f: ("i32", "uint16_t"),
        0x30: ("i64", "int8_t"), 0x31: ("i64", "uint8_t"), 0x32: ("i64", "int16_t"), 0x33: ("i64", "uint16_t"),
        0x34: ("i64", "int32_t"), 0x35: ("i64", "uint32_t")}
STORE = {0x36: "uint32_t", 0x37: "uint64_t", 0x38: "float", 0x39: "double", 0x3a: "uint8_t", 0x3b: "uint16_t",
         0x3c: "uint8_t", 0x3d: "uint16_t", 0x3e: "uint32_t"}


def table():
    ops = {}

    def binary(first, kind, names, result=None):
        for i, form in enumerate(names):
            ops[first + i] = (2, kind, result or kind, form)

    def unary(code, source, result, form):
        ops[code] = (1, source, result, form)
    for eqz, first, t, s in ((0x45, 0x46, "i32", "int32_t"), (0x50, 0x51, "i64", "int64_t")):
        unary(eqz, t, "i32", "{a} == 0")
        signed = lambda op: f"({s}){{a}} {op} ({s}){{b}}"
        binary(first, t, ["{a} == {b}", "{a} != {b}", signed("<"), "{a} < {b}", signed(">"), "{a} > {b}",
                          signed("<="), "{a} <= {b}", signed(">="), "{a} >= {b}"], "i32")
    for first, t in ((0x5b, "f32"), (0x61, "f64")):
        binary(first, t, [f"{{a}} {op} {{b}}" for op in ("==", "!=", "<", ">", "<=", ">=")], "i32")
    for first, t, s, bits in ((0x67, "i32", "int32_t", 32), (0x79, "i64", "int64_t", 64)):
        for i, f in enumerate(("clz", "ctz", "popcnt")):
            unary(first + i, t, t, f"w_{f}{bits}({{a}})")
        binary(first + 3, t, ["{a} + {b}", "{a} - {b}", "{a} * {b}", f"w_div_s{bits}({{a}}, {{b}})", f"w_div_u{bits}({{a}}, {{b}})",
                              f"w_rem_s{bits}({{a}}, {{b}})", f"w_rem_u{bits}({{a}}, {{b}})", "{a} & {b}", "{a} | {b}", "{a} ^ {b}",
                              f"{{a}} << ({{b}} & {bits - 1})", f"({C[t]})(({s}){{a}} >> ({{b}} & {bits - 1}))", f"{{a}} >> ({{b}} & {bits - 1})",
                              f"w_rotl{bits}({{a}}, {{b}})", f"w_rotr{bits}({{a}}, {{b}})"])
    for first, t, f in ((0x8b, "f32", "f"), (0x99, "f64", "")):
        for i, form in enumerate((f"fabs{f}({{a}})", "-{a}", f"ceil{f}({{a}})", f"floor{f}({{a}})", f"trunc{f}({{a}})", f"rint{f}({{a}})", f"sqrt{f}({{a}})")):
            unary(first + i, t, t, form)
        n = t[1:]
        binary(first + 7, t, ["{a} + {b}", "{a} - {b}", "{a} * {b}", "{a} / {b}", f"w_min{n}({{a}}, {{b}})", f"w_max{n}({{a}}, {{b}})", f"copysign{f}({{a}}, {{b}})"])
    unary(0xa7, "i64", "i32", "(uint32_t){a}")
    for code, a, r, form in ((0xa8, "f32", "i32", "s32"), (0xa9, "f32", "i32", "u32"), (0xaa, "f64", "i32", "s32"), (0xab, "f64", "i32", "u32"),
                             (0xae, "f32", "i64", "s64"), (0xaf, "f32", "i64", "u64"), (0xb0, "f64", "i64", "s64"), (0xb1, "f64", "i64", "u64")):
        unary(code, a, r, f"w_trunc_{form}({{a}})")
    unary(0xac, "i32", "i64", "(uint64_t)(int64_t)(int32_t){a}")
    unary(0xad, "i32", "i64", "(uint64_t){a}")
    for first, r, c in ((0xb2, "f32", "float"), (0xb7, "f64", "double")):
        for i, (a, s) in enumerate((("i32", "int32_t"), ("i32", "uint32_t"), ("i64", "int64_t"), ("i64", "uint64_t"))):
            unary(first + i, a, r, f"({c})({s}){{a}}")
    unary(0xb6, "f64", "f32", "(float){a}")
    unary(0xbb, "f32", "f64", "(double){a}")
    for code, a, r in ((0xbc, "f32", "i32"), (0xbd, "f64", "i64"), (0xbe, "i32", "f32"), (0xbf, "i64", "f64")):
        unary(code, a, r, f"w_bits_{r}({{a}})")
    for code, t, small in ((0xc0, "i32", "int8_t"), (0xc1, "i32", "int16_t"), (0xc2, "i64", "int8_t"), (0xc3, "i64", "int16_t"), (0xc4, "i64", "int32_t")):
        unary(code, t, t, f"({C[t]})({'int32_t' if t == 'i32' else 'int64_t'})({small}){{a}}")
    return ops


OPS = table()


class Reader:
    def __init__(self, data, at=0):
        self.d, self.p = data, at

    def byte(self):
        self.p += 1
        return self.d[self.p - 1]

    def u(self):
        value = shift = 0
        while True:
            c = self.byte()
            value |= (c & 127) << shift
            shift += 7
            if c < 128:
                return value

    def s(self, bits):
        value = shift = 0
        while True:
            c = self.byte()
            value |= (c & 127) << shift
            shift += 7
            if c < 128:
                break
        if c & 64:
            value -= 1 << shift
        return value & ((1 << bits) - 1)

    def raw(self, n):
        self.p += n
        return self.d[self.p - n:self.p]

    def name(self):
        return self.raw(self.u()).decode()


class Module:
    def __init__(self, data):
        if data[:8] != b"\0asm\1\0\0\0":
            raise ValueError("not a WebAssembly 1 module")
        self.types, self.funcs, self.globals, self.exports, self.code = [], [], [], {}, []
        self.elements, self.data, self.table, self.pages, self.limit = [], [], 0, 0, None
        r = Reader(data, 8)
        while r.p < len(data):
            kind, size = r.byte(), r.u()
            end = r.p + size
            if kind in (2, 8) and (kind == 8 or r.u()):
                raise ValueError("imports and start functions are not supported")
            handler = getattr(self, f"section{kind}", None)
            if handler and kind != 2:
                for _ in range(r.u()):
                    handler(r)
            r.p = end

    def constant(self, r):
        op = r.byte()
        value = {0x41: lambda: r.s(32), 0x42: lambda: r.s(64), 0x43: lambda: r.raw(4), 0x44: lambda: r.raw(8)}[op]()
        if r.byte() != 0x0b:
            raise ValueError("constant expression")
        return value

    def section1(self, r):
        if r.byte() != 0x60:
            raise ValueError("type")
        args = [TYPES[r.byte()] for _ in range(r.u())]
        self.types.append((args, [TYPES[r.byte()] for _ in range(r.u())]))
        if len(self.types[-1][1]) > 1:
            raise ValueError("multiple results")

    def section3(self, r):
        self.funcs.append(r.u())

    def section4(self, r):
        if r.byte() != 0x70 or self.table:
            raise ValueError("table")
        flag, self.table = r.byte(), r.u()
        if flag:
            r.u()

    def section5(self, r):
        flag, self.pages = r.byte(), r.u()
        if flag > 1:
            raise ValueError("shared or 64-bit memory")
        self.limit = r.u() if flag else None

    def section6(self, r):
        kind, _ = TYPES[r.byte()], r.byte()
        self.globals.append((kind, self.constant(r)))

    def section7(self, r):
        name = r.name()
        self.exports[name] = (r.byte(), r.u())

    def section9(self, r):
        if r.u() != 0:
            raise ValueError("element segment")
        at = self.constant(r)
        self.elements.append((at, [r.u() for _ in range(r.u())]))

    def section10(self, r):
        end = r.u() + r.p
        types = []
        for _ in range(r.u()):
            n = r.u()
            types += [TYPES[r.byte()]] * n
        self.code.append((types, r.d[r.p:end]))
        r.p = end

    def section11(self, r):
        if r.u() != 0:
            raise ValueError("data segment")
        at = self.constant(r)
        self.data.append((at, r.raw(r.u())))


def number(kind, bits):
    if kind == "i32":
        return f"{bits}u"
    if kind == "i64":
        return f"{bits}ull"
    value = struct.unpack("<f" if kind == "f32" else "<d", bits)[0]
    if value != value or value in (float("inf"), float("-inf")):
        as_int = int.from_bytes(bits, "little")
        return f"w_bits_{kind}({as_int}{'u' if kind == 'f32' else 'ull'})"
    return value.hex() + ("f" if kind == "f32" else "")


SHORT = 512  # bytes of WebAssembly


class Function:
    """Each stack slot becomes a C variable, named by depth and type."""

    def __init__(self, module, index):
        self.m, self.index = module, index
        self.args, self.results = module.types[module.funcs[index]]
        extra, self.body = module.code[index]
        self.locals = self.args + extra
        self.out, self.stack, self.used, self.blocks = [], [], set(), []
        self.labels = 0
        self.calls = set()

    def push(self, kind, text=None):
        name = f"s{len(self.stack)}_{kind}"
        self.used.add((name, kind))
        self.stack.append((name, kind))
        if text is not None:
            self.out.append(f"{name} = {text};")
        return name

    def pop(self):
        return self.stack.pop()[0]

    def branch(self, depth):
        if depth == len(self.blocks) - 1:  # the function itself
            return f"return {self.stack[-1][0]};" if self.results else "return;"
        b = self.blocks[-1 - depth]
        if b["loop"]:
            return f"goto L{b['label']};"
        b["used"] = True
        move = ""
        if b["result"]:
            target = f"s{b['height']}_{b['result']}"
            self.used.add((target, b["result"]))
            if self.stack[-1][0] != target:
                move = f"{target} = {self.stack[-1][0]}; "
        return f"{{ {move}goto L{b['label']}; }}"

    def call(self, type_index, callee):
        args, results = self.m.types[type_index]
        values = [self.pop() for _ in args][::-1]
        text = f"{callee}({', '.join(['m'] + values)})"
        if results:
            self.push(results[0], text)
        else:
            self.out.append(text + ";")

    def translate(self):
        r, out = Reader(self.body), self.out
        self.blocks = [{"loop": False, "label": 0, "height": 0, "result": self.results[0] if self.results else None, "used": False, "if": False}]
        skip = 0  # depth of nested blocks inside unreachable code
        dead = False
        while self.blocks:
            op = r.byte()
            if dead:
                if op in (0x02, 0x03, 0x04):
                    r.byte()
                    skip += 1
                    continue
                if op == 0x0b and skip:
                    skip -= 1
                    continue
                if skip or op not in (0x05, 0x0b):
                    self.skip(op, r)
                    continue
            if op == 0x00:
                out.append("w_trap();")
                dead = True
            elif op == 0x01:
                pass
            elif op in (0x02, 0x03, 0x04):
                kind = r.byte()
                if kind != 0x40 and kind not in TYPES:
                    raise ValueError("block signature")
                condition = self.pop() if op == 4 else None
                self.labels += 1
                self.blocks.append({"loop": op == 3, "label": self.labels, "height": len(self.stack), "result": TYPES.get(kind), "used": False, "if": op == 4})
                if op == 3:
                    out.append(f"L{self.labels}:;")
                if op == 4:
                    out.append(f"if ({condition}) {{")
            elif op in (0x05, 0x0b):
                b = self.blocks[-1]
                target = f"s{b['height']}_{b['result']}"
                if not dead and b["result"] and self.stack[-1][0] != target:
                    self.used.add((target, b["result"]))
                    out.append(f"{target} = {self.stack[-1][0]};")
                if op == 0x05:
                    del self.stack[b["height"]:]
                    out.append("} else {")
                    dead = False
                    continue
                self.blocks.pop()
                if not self.blocks:
                    if not dead and self.results:
                        out.append(f"return {target};")
                    elif dead and self.results:
                        out.append("__builtin_unreachable();")
                    break
                if b["if"]:
                    out.append("}")
                if b["used"] and not b["loop"]:
                    out.append(f"L{b['label']}:;")
                del self.stack[b["height"]:]
                if b["result"]:
                    self.push(b["result"])
                # Code after a block nobody leaves is still emitted; the C compiler drops it.
                dead = False
            elif op == 0x0c:
                out.append(self.branch(r.u()))
                dead = True
            elif op == 0x0d:
                condition = self.pop()
                out.append(f"if ({condition}) {self.branch(r.u())}")
            elif op == 0x0e:
                targets = [r.u() for _ in range(r.u())]
                other = r.u()
                value = self.pop()
                out.append(f"switch ({value}) {{")
                for i, t in enumerate(targets):
                    out.append(f"case {i}: {self.branch(t)}")
                out.append(f"default: {self.branch(other)} }}")
                dead = True
            elif op == 0x0f:
                out.append(f"return {self.pop()};" if self.results else "return;")
                dead = True
            elif op == 0x10:
                f = r.u()
                self.calls.add(f)
                self.call(self.m.funcs[f], f"f{f}")
            elif op == 0x11:
                kind = r.u()
                r.u()  # the only table
                args, results = self.m.types[kind]
                slot = self.pop()
                sig = f"{C[results[0]] if results else 'void'} (*)({', '.join(['uint8_t *'] + [C[a] for a in args])})"
                self.call(kind, f"(({sig})w_table[{slot}])")
            elif op == 0x1a:
                self.pop()
            elif op == 0x1b:
                condition, b = self.pop(), self.pop()
                a, kind = self.stack.pop()
                self.push(kind, f"{condition} ? {a} : {b}")
            elif op == 0x20:
                i = r.u()
                self.push(self.locals[i], f"l{i}")
            elif op == 0x21:
                out.append(f"l{r.u()} = {self.pop()};")
            elif op == 0x22:
                out.append(f"l{r.u()} = {self.stack[-1][0]};")
            elif op == 0x23:
                i = r.u()
                self.push(self.m.globals[i][0], f"W_STATE(m)->g{i}")
            elif op == 0x24:
                out.append(f"W_STATE(m)->g{r.u()} = {self.pop()};")
            elif op in LOAD:
                kind, c = LOAD[op]
                r.u()
                offset = r.u()
                at = self.pop()
                value = f"*(const {c} *)(m + {at} + {offset}u)" if not offset else f"*(const {c} *)(m + (uint64_t){at} + {offset}u)"
                if kind.startswith("i") and c.startswith("int"):
                    value = f"({C[kind]})({'int32_t' if kind == 'i32' else 'int64_t'}){value}"
                self.push(kind, value)
            elif op in STORE:
                r.u()
                offset = r.u()
                value, at = self.pop(), self.pop()
                out.append(f"*({STORE[op]} *)(m + (uint64_t){at} + {offset}u) = ({STORE[op]}){value};")
            elif op == 0x3f:
                r.byte()
                self.push("i32", "W_STATE(m)->pages")
            elif op == 0x40:
                r.byte()
                self.push("i32", f"w_grow(m, {self.pop()})")
            elif op == 0x41:
                self.push("i32", number("i32", r.s(32)))
            elif op == 0x42:
                self.push("i64", number("i64", r.s(64)))
            elif op == 0x43:
                self.push("f32", number("f32", r.raw(4)))
            elif op == 0x44:
                self.push("f64", number("f64", r.raw(8)))
            elif op == 0xfc:
                sub = r.u()
                if sub < 8:
                    source = "f32" if sub in (0, 1, 4, 5) else "f64"
                    if self.stack[-1][1] != source:
                        raise ValueError("saturating conversion operand")
                    self.push_unary("i32" if sub < 4 else "i64", f"w_sat_{'u' if sub & 1 else 's'}{32 if sub < 4 else 64}({{}})")
                elif sub == 10:
                    r.raw(2)
                    n, b, a = self.pop(), self.pop(), self.pop()
                    out.append(f"memmove(m + {a}, m + {b}, {n});")
                elif sub == 11:
                    r.raw(1)
                    n, b, a = self.pop(), self.pop(), self.pop()
                    out.append(f"memset(m + {a}, (int){b}, {n});")
                else:
                    raise ValueError(f"instruction 0xfc {sub}")
            elif op in OPS:
                count, _, result, form = OPS[op]
                b = self.pop() if count == 2 else None
                a = self.pop()
                self.push(result, form.format(a=a, b=b))
            else:
                raise ValueError(f"instruction {op:#x} in function {self.index}")
        return self.text()

    def push_unary(self, result, form):
        value = self.pop()
        self.push(result, form.format(value))

    def skip(self, op, r):
        if op in (0x0c, 0x0d, 0x10, 0x20, 0x21, 0x22, 0x23, 0x24):
            r.u()
        elif op == 0x0e:
            for _ in range(r.u() + 1):
                r.u()
        elif op == 0x11 or op in LOAD or op in STORE:
            r.u(), r.u()
        elif op in (0x3f, 0x40):
            r.byte()
        elif op in (0x41, 0x42):
            r.s(64)
        elif op == 0x43:
            r.raw(4)
        elif op == 0x44:
            r.raw(8)
        elif op == 0xfc:
            r.raw({10: 2, 11: 1}.get(r.u(), 0))

    def signature(self):
        result = C[self.results[0]] if self.results else "void"
        return f"{result} f{self.index}({', '.join(['uint8_t *restrict m'] + [f'{C[t]} l{i}' for i, t in enumerate(self.args)])})"

    def text(self):
        lines = [self.signature() + " {"]
        lines += [f"  {C[t]} l{i + len(self.args)} = 0;" for i, t in enumerate(self.locals[len(self.args):])]
        lines += [f"  {C[t]} {n};" for n, t in sorted(self.used)]
        return "\n".join(lines + ["  " + s for s in self.out] + ["}"])


def main():
    source, out, name = Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3]
    parts = int(sys.argv[4]) if len(sys.argv) > 4 else 8
    m = Module(source.read_bytes())
    out.mkdir(parents=True, exist_ok=True)
    functions = [Function(m, i) for i in range(len(m.funcs))]
    bodies = [f.translate() for f in functions]
    here = Path(__file__).resolve().parent
    state = "\n".join(f"  {C[k]} g{i};" for i, (k, _) in enumerate(m.globals))
    header = [f"/* Generated from {source.name} by wasm2c.py. */", "#pragma once", "#include <stdint.h>", "typedef struct {", state, "  uint32_t pages, limit;", "} WasmState;",
              "#define W_STATE(m) ((WasmState *)(m) - 1)", f"enum {{ {name.upper()}_PAGES = {m.pages} }};",
              f"/* m: 16-aligned, with room below it for a WasmState and {m.pages} pages or more of zeroes above. */",
              f"void {name}_start(uint8_t *m, uint32_t limit_pages);"]
    for text, (kind, i) in m.exports.items():
        if kind == 0:
            f = functions[i]
            args = ", ".join(["m"] + [f"a{k}" for k in range(len(f.args))])
            call = f"{'return ' if f.results else ''}f{i}({args});"
            header.append(f.signature().replace("*restrict", "*") + ";")
            header.append(f"static inline {C[f.results[0]] if f.results else 'void'} {name}_{text}({', '.join(['uint8_t *m'] + [f'{C[t]} a{k}' for k, t in enumerate(f.args)])}) {{ {call} }}")
        elif kind == 3:
            header.append(f"enum {{ {name.upper()}_{text.strip('_').upper()} = {m.globals[i][1]} }};")
    (out / f"{name}.h").write_text("\n".join(header) + "\n")
    # Short functions that call only other short ones go in the header, callees
    # first, so that every file can inline them: a picture calls min() per pixel.
    exported, short, more = {i for kind, i in m.exports.values() if kind == 0}, [], True
    while more:
        more = [i for i, f in enumerate(functions) if i not in short and i not in exported and len(f.body) <= SHORT and f.calls <= set(short)]
        short += more
    internal = [f'#include "{name}.h"', f'#include "{here}/wasm_ops.h"', "extern void *const w_table[];"] + [f.signature().replace("*restrict", "*") + ";" for i, f in enumerate(functions) if i not in short]
    internal += ["static inline " + bodies[i] for i in short]
    (out / f"{name}_internal.h").write_text("\n".join(internal) + "\n")
    # Even parts by size, so a parallel build finishes together.
    bins = [[] for _ in range(parts)]
    for i in sorted(set(range(len(bodies))) - set(short), key=lambda i: -len(bodies[i])):
        min(bins, key=lambda b: sum(len(bodies[k]) for k in b)).append(i)
    for n, b in enumerate(bins):
        (out / f"{name}_{n}.c").write_text(f'#include "{name}_internal.h"\n' + "\n".join(bodies[i] for i in sorted(b)) + "\n")
    slots = ["0"] * m.table
    for at, items in m.elements:
        for k, f in enumerate(items):
            slots[at + k] = f"(void *)f{f}"
    lines = [f'#include "{name}_internal.h"', "void *const w_table[] = {", ",\n".join(slots) or "0", "};"]
    for k, (at, raw) in enumerate(m.data):
        lines.append(f"static const uint8_t data{k}[] = {{{','.join(map(str, raw))}}};")
    lines += [f"void {name}_start(uint8_t *m, uint32_t limit_pages) {{", f"  *W_STATE(m) = (WasmState){{{', '.join([number(k, v) for k, v in m.globals] + [f'{m.pages}', 'limit_pages'])}}};"]
    lines += [f"  memcpy(m + {at}, data{k}, sizeof data{k});" for k, (at, _) in enumerate(m.data)] + ["}"]
    (out / f"{name}_data.c").write_text("\n".join(lines) + "\n")
    print(len(functions), "functions")


if __name__ == "__main__":
    main()
