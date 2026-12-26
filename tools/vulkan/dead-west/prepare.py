#!/usr/bin/env python3
"""Make Dead West's generated sources from the pinned browser reference.

  prepare.py OUT

VIOLET_DEAD_WEST names the folder with reference/ (the captured browser game)
and port/art (its pictures, decoded by the browser that made the captures)."""
import hashlib
import json
import os
import re
from pathlib import Path
import subprocess as sp
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "game-kit/wasm"))
import wasm2c

SCRATCH = Path(os.environ.get("VIOLET_SCRATCH", Path.home() / ".gemini/antigravity/scratch"))
WEST = Path(os.environ.get("VIOLET_DEAD_WEST", SCRATCH / "VioletOS-w4-memory-trial/clock-evidence/arr-sampling/exp-test/claude-launch/ports/dead-west"))
VENDOR = Path(os.environ.get("VIOLET_WEST_VENDOR", SCRATCH / "audit-deadwest/vendor"))
ESBUILD = Path(os.environ.get("VIOLET_ESBUILD", SCRATCH / "port-mulholland/browser/node_modules/esbuild"))
MODULE = "steady.wasm"
PINNED = "713c22421955c65201c78924920684257b8378aa320dc3515d71020108c5b98b"  # everything read from VIOLET_DEAD_WEST, by reference()
# What each engine call does (workers.h). Changes are repeated in every copy of the
# engine. Pictures only write the sheet they are drawn on, so any copy can draw them.
# The rest read, or are rare and read straight away: the script's engine answers.
CHANGES = {"begin", "advance", "command", "packet", "enter", "ride", "chase", "fire", "strike", "post", "reset_posts"}
SHEETS = {"1097596", "1097652", "1097708", "1097764", "1097868"}  # where the engine keeps the addresses of its picture sheets
STROKE = "void f72(uint8_t *restrict m, uint32_t l0, float l1, float l2, float l3, float l4, float l5, uint32_t l6) {"
LIMBS = "void f98(uint8_t *restrict m, uint32_t l0, uint32_t l1, uint32_t l2, float l3, uint32_t l4, float l5, float l6, float l7) {"
SHAPE = "void f78(uint8_t *restrict m, uint32_t l0, uint32_t l1, uint32_t l2, uint32_t l3, float l4, uint32_t l5, uint32_t l6) {"
DIRT = "  s1_i32 = 2590935936u;"  # 384 * 73856093
GREYS = "  s1_i32 = 4294952344u;"
LIGHT = "uint32_t f213(uint8_t *restrict m, float l0, float l1, uint32_t l2, uint32_t l3, float l4) {"
PICTURES = {"frame", "corn", "mast", "dirt_tile", "lightmap"}


def put(path, text):
    if not path.exists() or path.read_text() != text:
        path.write_text(text)


def reference():
    """Stops unless the reference is the one this port was made from and compared with."""
    files = [WEST / "reference/work" / MODULE, WEST / "reference/source/edition/lettering.js", WEST / "port/sound/samples.z",
             *(WEST / "reference/source/dead-west/web").glob("*.js"), *(WEST / "port/art").glob("*.z"), WEST / "port/art/art.json"]
    lines = sorted(f"{hashlib.sha256(p.read_bytes()).hexdigest()} {p.relative_to(WEST)}" for p in files)
    found = hashlib.sha256("\n".join(lines).encode()).hexdigest()
    if found != PINNED:
        raise SystemExit(f"not the pinned Dead West reference: {found}")


def notices(out):
    """The licences of what is compiled in, for the app's own folder."""
    parts = {
        "QuickJS 2025-09-13": (VENDOR / "quickjs-2025-09-13/LICENSE").read_text(),
        "PlutoVG 1.2.0": (VENDOR / "plutovg-1.2.0/LICENSE").read_text(),
        "FreeType (PlutoVG's outline and stroke code)": "This software is based in part on the work of the FreeType Team.\n\n"
                                                        + (VENDOR / "plutovg-1.2.0/source/FTL.TXT").read_text(),
        "zlib 1.3.1": (VENDOR / "zlib-1.3.1/LICENSE").read_text(),
        "Blink (sound compressor)": (HERE.parent / "game-kit/audio/LICENSE-blink.txt").read_text(),
    }
    put(out / "NOTICES.txt", "\n".join(f"==== {name} ====\n\n{text.strip()}\n" for name, text in parts.items()))


def blob(symbol, path):
    """Embed a file; its hash in the text makes the object follow the content."""
    digest = hashlib.sha256(path.read_bytes()).hexdigest()
    return (f'/* {digest} */\n__asm__(DATA ".balign 8\\n" GLOBL({symbol}) ".incbin \\"{path}\\"\\n" GLOBL({symbol}_end) ".byte 0\\n.balign 8\\n" TEXT);\n')


def quicken(out):
    """Call quick.c where the engine's slowest loops are. The generated loops stay, for the
    cases quick.c leaves alone and for quick-check.c to compare with. The engine is pinned,
    so the places are known: if one is not found, the build stops."""
    found = dict(clean=0, wipe=0, sheet=0, stroke=0, light=0, limbs=0, shape=0, dirt=0, greys=0)
    for path in sorted(out.glob("west_[0-7].c")):
        lines = path.read_text().split("\n")
        head = ""
        for i, line in enumerate(lines):
            if line.endswith(") {") and not line.startswith(" "):
                head = line
            if line == "  s1_i32 = 4294965989u;":  # the hunter's eyes, which only capture() looks for
                top = next(k for k in range(i, 0, -1) if re.fullmatch(r"  L\d+:;", lines[k]))
                label = lines[top].strip(" :;")
                end = next(k for k in range(i, len(lines)) if lines[k] == f"  if (s0_i32) goto {label};")
                if end - top > 200:
                    continue
                pixel = next(re.search(r"= (l\d+);", lines[k - 1])[1] for k in range(top, end) if "*(const uint32_t *)(m + s0_i32 + 0u)" in lines[k])
                body = "\n".join(lines[top:end])
                if end - top == 142:
                    call = f"{{ quick_clean(m, {pixel}, {lines[end - 1].split()[0]}, 0); goto Q{label}; }}"
                else:  # this one also lists the eyes, if asked to
                    plain = re.search(r"= 255u;\n  l\d+ = s0_i32;\n  s0_i32 = (l\d+);\n  if \(s0_i32\)", body)[1]
                    push = re.search(r"  f61\(m, s0_i32\);\n  L\d+:;\n  s0_i32 = (l\d+);", body)[1]
                    call = (f"{{ uint32_t eyes = quick_clean(m, {pixel}, {lines[end - 6].split()[2].strip(';')}, !{plain}), at; for (uint32_t i = 0; i < eyes; i++) {{ "
                            f"at = *(uint32_t *)(m + {push} + 8); if (at == *(uint32_t *)(m + {push})) f61(m, {push}); "
                            f"*(uint32_t *)(m + {push} + 8) = at + 1; *(uint32_t *)(m + *(uint32_t *)(m + {push} + 4) + 4 * at) = quick_eye(m, i); }} goto Q{label}; }}")
                lines[top] = f"  {call}\n{lines[top]}"
                lines[end] += f"\n  Q{label}:;"
                found["clean"] += 1
            elif line == "  memset(m + s0_i32, (int)s1_i32, s2_i32);" and (sheet := re.search(r"s0_i32 \+ (\d+)u\);", lines[i - 3])) and sheet[1] in SHEETS:
                # Every one, or the record of where a sheet has ink goes wrong: a gun's or a dead man's picture, which
                # quick_clean() did not see, then stayed under the next man's.
                lines[i] = "  quick_wipe(m, s0_i32, s2_i32);"
                found["wipe"] += 1
            elif (sheet := re.fullmatch(r"  \*\(uint32_t \*\)\(m \+ \(uint64_t\)s0_i32 \+ (\d+)u\) = \(uint32_t\)s1_i32;", line)) and sheet[1] in SHEETS:
                lines[i] += "\n  quick_forget(m);"  # new sheets, in memory that held something else: begin(), and a menu's new ride too
                found["sheet"] += 1
            elif line == STROKE:
                first = next(k for k in range(i, len(lines)) if lines[k] == "  s0_f32 = l1;") - 1
                lines[first] += "\n#ifndef QUICK_CHECK\n  if (quick_stroke(m, l0, l1, l2, l3, l4, l5, l6)) return;\n#endif"
                found["stroke"] += 1
            elif line == SHAPE:
                first = next(k for k in range(i, len(lines)) if lines[k] == "  L42:;")
                lines[first] = "  if (l22) { quick_poly(m, &(Poly){l11, l1, l2, l9, l7, (int32_t)l20, (int32_t)l21}); goto L33; }\n  L42:;"
                found["shape"] += 1
            elif line == LIMBS:
                first = next(k for k in range(i, len(lines)) if lines[k] == "  L34:;")
                lines[first] = "  if (l16 <= l52) { quick_limb(m + l14 + l8, l0, l16, &(Limb){l43, l30, l38, l23, l44, l40, l18, l47, l48, l21, l6, l22, l35}, m[l65 + 32]); goto L31; }\n  L34:;"
                # A figure that is not fading is made whole by quick_figure(): no cells here, and no rows below.
                whole = "!(l5 > 0.f) && quick_fits(l52, *(const uint32_t *)(m + 1099812))"
                cells = max(k for k in range(first) if lines[k] == "  L15:;")
                cells = next(k for k in range(cells, first) if lines[k].startswith("  if (s0_i32) { goto L22; }"))
                lines[cells] += f"\n  if ({whole}) goto L27;"
                first = next(k for k in range(first, len(lines)) if lines[k] == "  L44:;")
                lines[first] += (f"\n  if ({whole}) {{ "
                                 "quick_figure(m, &(Figure){.tubes = *(const uint32_t *)(m + 1099808), .count = *(const uint32_t *)(m + 1099812), .canvas = l9, .salt = l2, .mode = l50, .frame = l71, .grit = l73, "
                                 ".x = (int32_t)l51, .y = (int32_t)l54, .w = (int32_t)l52, .h = (int32_t)l55, .column = (int32_t)l59, .line = (int32_t)l72, .flash = l74, .lamp = l15 * 0x1.4ccccc0000000p+1f, .grain = l46}); goto L13; }"
                                 "\n  if (l67 + l52 <= *(const uint32_t *)(m + 1099824)) { uint32_t x = quick_blank(m + *(const uint32_t *)(m + 1099820), l67 + l0, l67 + l52) - l67; "
                                 "if (x == l52) { l0 = l1 + 1; if (l1 == l55) goto L13; goto L43; } l0 = x; l19 = x + 1; }")
                first = next(k for k in range(first, len(lines)) if "0x1.570a3e0000000p+1f" in lines[k])  # 2.68: the widest grit
                first = max(k for k in range(first) if not lines[k].startswith("  s"))
                lines[first] += "\n  quick_grit(m, l9, l8, l60, l41, l37, l49, l71, l19); goto L46;"
                found["limbs"] += 1
            elif line == LIGHT:
                first = next(k for k in range(i, len(lines)) if lines[k] == "  L46:;")
                lines[first] = "  if (quick_light(m, &(Light){l0, l1, l4, l34, l14, l44, l45, l46, l22, l33, l20, l15, l19, l17, l18, l16, l2, l3, l48, l49, l47})) goto L45;\n  L46:;"
                found["light"] += 1
            elif line == GREYS and "f206(" in head:
                first = max(k for k in range(i) if lines[k] == "  L40:;")
                last = next(k for k in range(i, len(lines)) if lines[k] == "  if (s0_i32) goto L40;")
                lines[first] = "  { quick_greys(m, l1, l23 >> 2, l28 != 0); goto Q40; }\n" + lines[first]
                lines[last] += "\n  Q40:;"
                found["greys"] += 1
            elif line == DIRT:
                first = next(k for k in range(i, len(lines)) if lines[k] == "  L13:;")
                lines[first] = ("  if (l4 == 147456u) { quick_dirt((uint32_t *)(m + l5), (const float *)(m + l2 + 12u), (const uint32_t *)(m + l2 + 9616u), l10, l34); goto L12; }\n" + lines[first])
                first = max(k for k in range(i) if lines[k] == "  L8:;")
                last = next(k for k in range(first, i) if lines[k] == "  if (s0_i32) goto L8;")
                lines[first] = "  { quick_heights((float *)(m + l2 + 12u), l11, l10, l9); goto Q8; }\n" + lines[first]
                lines[last] += "\n  Q8:;"
                found["dirt"] += 1
        path.write_text(f'#include "{HERE}/quick.h"\n' + "\n".join(lines))
    if found != dict(clean=7, wipe=12, sheet=7, stroke=1, light=1, limbs=1, shape=1, dirt=1, greys=1):
        sys.exit(f"quick.h does not fit this engine: {found}")


FAST = """
/* Dead West: sums of a whole number and a fraction took the general way, which looks for
 * objects and big numbers first. The results are the same doubles. */
static force_inline BOOL west_number(JSValueConst v) { int t = JS_VALUE_GET_TAG(v); return t == JS_TAG_INT || JS_TAG_IS_FLOAT64(t); }
static force_inline double west_real(JSValueConst v) { return JS_VALUE_GET_TAG(v) == JS_TAG_INT ? (double)JS_VALUE_GET_INT(v) : JS_VALUE_GET_FLOAT64(v); }
#define WEST_NUMBERS(a, b) (west_number(a) && west_number(b))
static force_inline BOOL west_plain(JSValueConst v) { int t = JS_VALUE_GET_TAG(v); return t == JS_TAG_BOOL || t == JS_TAG_NULL || t == JS_TAG_UNDEFINED; }

"""


def quicken_script(source):
    """QuickJS with short ways through its most used steps. Each change must fit exactly once."""
    text = source.read_text()

    def swap(old, new, start=None, end=None):
        nonlocal text
        a = text.index(start) if start else 0
        b = text.index(end, a) if end else len(text)
        if text.count(old, a, b) < 1 or (not end and text.count(old, a, b) != 1):
            sys.exit(f"QuickJS changed: {old[:60]}")
        text = text[:a] + text[a:b].replace(old, new) + text[b:]

    sums = "        CASE(OP_add):", "        CASE(OP_div):"
    swap("JS_VALUE_IS_BOTH_FLOAT(", "WEST_NUMBERS(", *sums)
    swap("JS_VALUE_GET_FLOAT64(", "west_real(", *sums)
    swap("                } else {\n                    goto binary_arith_slow;", """                } else if (WEST_NUMBERS(op1, op2)) {
                    sp[-2] = __JS_NewFloat64(ctx, west_real(op1) / west_real(op2));
                    sp--;
                } else {
                    goto binary_arith_slow;""", sums[1], "        CASE(OP_mod):")
    compare = "#define OP_CMP(", "            OP_CMP(OP_lt,"
    swap("""                } else {                                                \\
                    sf->cur_pc""", """                } else if (WEST_NUMBERS(op1, op2)) {                    \\
                    sp[-2] = JS_NewBool(ctx, west_real(op1) binary_op west_real(op2)); \\
                    sp--;                                               \\
                } else if ((opcode == OP_strict_eq || opcode == OP_strict_neq) && west_plain(op1) && west_plain(op2)) { \\
                    sp[-2] = JS_NewBool(ctx, (JS_VALUE_GET_TAG(op1) == JS_VALUE_GET_TAG(op2) && (JS_VALUE_GET_TAG(op1) != JS_TAG_BOOL || JS_VALUE_GET_INT(op1) == JS_VALUE_GET_INT(op2))) binary_op 1); \\
                    sp--;                                               \\
                } else {                                                \\
                    sf->cur_pc""", *compare)
    # A browser call goes straight to its C function.
    swap("ret_val = JS_CallInternal(ctx, call_argv[-1], call_argv[-2],\n                                          JS_UNDEFINED, call_argc, call_argv, 0);",
         """if (JS_VALUE_GET_TAG(call_argv[-1]) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(call_argv[-1])->class_id == JS_CLASS_C_FUNCTION)
                    ret_val = js_call_c_function(ctx, call_argv[-1], call_argv[-2], call_argc, (JSValueConst *)call_argv, 0);
                else
                    ret_val = JS_CallInternal(ctx, call_argv[-1], call_argv[-2],
                                          JS_UNDEFINED, call_argc, call_argv, 0);""")
    swap("""                sf->cur_pc = pc;
                val = JS_GetPropertyValue(ctx, sp[-2], sp[-1]);
                JS_FreeValue(ctx, sp[-2]);""", """                sf->cur_pc = pc;
                if (JS_VALUE_GET_TAG(sp[-2]) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_INT) {
                    JSObject *list = JS_VALUE_GET_OBJ(sp[-2]);
                    uint32_t place = JS_VALUE_GET_INT(sp[-1]);
                    if (list->class_id == JS_CLASS_ARRAY && place < list->u.array.count)
                        val = JS_DupValue(ctx, list->u.array.u.values[place]);
                    else
                        val = JS_GetPropertyValue(ctx, sp[-2], sp[-1]);
                } else
                val = JS_GetPropertyValue(ctx, sp[-2], sp[-1]);
                JS_FreeValue(ctx, sp[-2]);""")
    for name, end in ("        CASE(OP_get_field):", "        CASE(OP_get_field2):"), ("        CASE(OP_get_field2):", "        CASE(OP_put_field):"):
        swap("                val = JS_GetProperty(ctx, sp[-1], atom);", """                {
                    JSProperty *at;
                    JSShapeProperty *kind = NULL;
                    if (JS_VALUE_GET_TAG(sp[-1]) == JS_TAG_OBJECT)
                        kind = find_own_property(&at, JS_VALUE_GET_OBJ(sp[-1]), atom);
                    if (kind && !(kind->flags & JS_PROP_TMASK))
                        val = JS_DupValue(ctx, at->u.value);
                    else
                        val = JS_GetProperty(ctx, sp[-1], atom);
                }""", name, end)
    head = "/* argument of OP_special_object */"
    swap(head, FAST + head)
    return text


# canvas.c makes ground, corn and masts before they are asked for, so it must know all that they depend on besides their
# arguments. These are the game's fields each reads: the engine's lock and set-up (1096488, 1096492), its sheets, and then
# seed, ground, wave and nightmare; time, rider and camera; the camera.
READS = {
    "dirt_tile": {1061788, 1096488, 1096492, 1097820, 1097824, 1097836, 1097840, 1097844, 1097848, 1098824, 1098832} | {1096820, 1097424, 1099464, 1099535},
    "corn": {1096488, 1096492, 1097708, 1097712, 1097744, 1097748} | {1097380, 1097384, 1097388, 1097392, 1097396},
    "mast": {1096488, 1096492, 1097764, 1097768, 1097800, 1097804} | {1097392},
}


def check_reads(out):
    code = "\n".join(p.read_text() for p in sorted(out.glob("west_[0-7].c")))
    for name, known in READS.items():
        function = re.search(rf"west_{name}\(uint8_t.*return (f\d+)\(", (out / "west.h").read_text())[1]
        body = re.search(rf"^uint32_t {function}\([^;]*?\) {{\n.*?^}}", code, re.S | re.M)[0]
        if {int(at) for at in re.findall(r"= \*\(const \w+ \*\)\(m \+ \(uint64_t\)s\d_i32 \+ (\d{7})u\)", body)} != known:
            sys.exit(f"{name} depends on something else now")


def quicken_sampler(source):
    """plutovg's scaled pictures, by vectors: the same rounding, one pixel's four channels and two rows at a time.
    Where a row is neither scaled nor turned (the title's), four pixels; solid pixels laid on a paper, sixteen."""
    text = source.read_text()
    old = """                    *b = INTERPOLATE_PIXEL(INTERPOLATE_PIXEL(top[x0],255-ax,top[x1],ax),255-ay,
                                           INTERPOLATE_PIXEL(bot[x0],255-ax,bot[x1],ax),ay);"""
    new = """                    uint8x8_t left = vreinterpret_u8_u32(vset_lane_u32(bot[x0], vdup_n_u32(top[x0]), 1)), right = vreinterpret_u8_u32(vset_lane_u32(bot[x1], vdup_n_u32(top[x1]), 1));
                    uint16x8_t across = vmlal_u8(vmull_u8(left, vdup_n_u8(255 - ax)), right, vdup_n_u8(ax));
                    uint8x8_t rows = vrshrn_n_u16(vsraq_n_u16(across, across, 8), 8);
                    uint16x8_t down = vmull_u8(rows, vreinterpret_u8_u32(vset_lane_u32(ay * 0x01010101u, vdup_n_u32((255 - ay) * 0x01010101u), 1)));
                    uint16x4_t sum = vadd_u16(vget_low_u16(down), vget_high_u16(down));
                    sum = vsra_n_u16(sum, sum, 8);
                    *b = vget_lane_u32(vreinterpret_u32_u8(vrshrn_n_u16(vcombine_u16(sum, sum), 8)), 0);"""
    row = """            uint32_t* b = buffer;
"""
    straight = """            uint32_t* b = buffer;
            if (fdx == 65536 && !fdy && y >= 32768 && x >= 32768 && ((y - 32768) >> 16) + 1 < image_height) {
                const int from = (x - 32768) >> 16, room = image_width - 2 - from; /* so many have both neighbours */
                const int n = (room < l ? room : l) & ~3;
                if (n >= 4) {
                    const uint32_t* top = (const uint32_t*)(texture->data + ((y - 32768) >> 16) * texture->stride) + from;
                    const int whole = coverage == 255 && func == composition_source_over;
                    quick_straight(whole ? target : buffer, top, texture->stride / 4, n, ((x - 32768) >> 8) & 255, ((y - 32768) >> 8) & 255, whole);
                    x += n * 65536;
                    if (whole) { target += n; length -= n; continue; }
                    b += n;
                }
            }
"""
    over = """        for(int i = 0; i < length; i++) {
            uint32_t s = src[i];
            if(s >= 0xff000000) {"""
    solid = """        for(int i = 0; i < length; i++) {
            for (; i + 16 <= length; i += 16) {
                const uint32x4x4_t p = vld1q_u32_x4(src + i);
                if (vminvq_u32(vminq_u32(vminq_u32(p.val[0], p.val[1]), vminq_u32(p.val[2], p.val[3]))) < 0xff000000) break;
                vst1q_u32_x4(dest + i, p);
            }
            if (i == length) break;
            uint32_t s = src[i];
            if(s >= 0xff000000) {"""
    begin = "static void blend_transformed_argb("
    helper = """/* As below, four pixels at a time, for a row that only moves by part of a pixel. over: lays them on `out` at once. */
static void quick_straight(uint32_t* out, const uint32_t* top, int stride, int n, unsigned ax, unsigned ay, int over)
{
    const uint32_t* bot = top + stride;
    const uint8x16_t l = vdupq_n_u8(255 - ax), r = vdupq_n_u8(ax), u = vdupq_n_u8(255 - ay), d = vdupq_n_u8(ay);
#define HALF(t) vrshrn_n_u16(vsraq_n_u16(t, t, 8), 8)
#define MIX(p, a, q, b) ({ const uint8x16_t p_ = (p), q_ = (q); const uint16x8_t lo_ = vmlal_u8(vmull_u8(vget_low_u8(p_), vget_low_u8(a)), vget_low_u8(q_), vget_low_u8(b)), hi_ = vmlal_high_u8(vmull_high_u8(p_, a), q_, b); vcombine_u8(HALF(lo_), HALF(hi_)); })
#define FOUR(p) vreinterpretq_u8_u32(vld1q_u32(p))
    for (int i = 0; i < n; i += 4) {
        uint8x16_t p = MIX(MIX(FOUR(top + i), l, FOUR(top + i + 1), r), u, MIX(FOUR(bot + i), l, FOUR(bot + i + 1), r), d);
        if (over && vminvq_u32(vreinterpretq_u32_u8(p)) < 0xff000000) { /* composition_source_over() */
            const uint8x16_t was = FOUR(out + i), left = vmvnq_u8(vreinterpretq_u8_u32(vmulq_n_u32(vshrq_n_u32(vreinterpretq_u32_u8(p), 24), 0x01010101)));
            const uint16x8_t lo = vmull_u8(vget_low_u8(was), vget_low_u8(left)), hi = vmull_high_u8(was, left);
            p = vreinterpretq_u8_u32(vaddq_u32(vreinterpretq_u32_u8(p), vreinterpretq_u32_u8(vcombine_u8(HALF(lo), HALF(hi)))));
        }
        vst1q_u32(out + i, vreinterpretq_u32_u8(p));
    }
#undef HALF
#undef MIX
#undef FOUR
}

"""
    at = text.find(begin)
    if text.count(old) != 1 or text.count(begin) != 1 or text.count(over) != 1 or text[at:].count(row) < 1:
        sys.exit("plutovg changed")
    text = text[:at] + helper + text[at:].replace(row, straight, 1).replace(old, new)
    text = text.replace(over, solid)
    return "#include <arm_neon.h>\n" + re.sub(r'#include "(plutovg[^"]*)"', lambda m: f'#include "{source.parent}/{m[1]}"', text)


def main():
    out = Path(sys.argv[1])
    reference()
    notices(out)
    module = WEST / "reference/work" / MODULE
    stamp = out / "engine.txt"
    key = hashlib.sha256(module.read_bytes() + (HERE.parent / "game-kit/wasm/wasm2c.py").read_bytes() + Path(__file__).read_bytes()).hexdigest()
    if not stamp.exists() or stamp.read_text() != key:
        sp.run([sys.executable, HERE.parent / "game-kit/wasm/wasm2c.py", module, out, "west", "8"], check=True)
        check_reads(out)
        quicken(out)
        stamp.write_text(key)
    m = wasm2c.Module(module.read_bytes())
    names, calls, run = [], [], []
    for name, (kind, index) in m.exports.items():
        if kind:
            continue
        args, results = m.types[m.funcs[index]]
        n, floats = len(names), [a == "f32" for a in args]
        def call(memory, value):
            return f"west_{name}({', '.join([memory] + [f'real_of({value}[{i}])' if f else f'{value}[{i}]' for i, f in enumerate(floats)])})"
        take = f"uint32_t a[] = {{{', '.join(f'bits_of(F({i}))' if f else f'I({i})' for i, f in enumerate(floats)) or '0'}}}; (void)a; "
        answer = f"RETURN_{results[0].upper() if results else 'VOID'}"
        if name in CHANGES:
            take += ("engine_open(m); quick_forget(m); " if name == "begin" else "") + f"engine_note({n}, a, {len(args)}); "
        if name == "crop_rows":
            take += "canvas_field(); "
        if name == "advance":
            take += "canvas_width(real_of(a[2])); "
        result = f"engine_picture({n}, a, {len(args)})" if name in PICTURES else "canvas_eyes(m)" if name == "eye_count" else "WEST_EYES" if name == "eye_pixels" else call("m", "a")
        if name == "packet":
            result = f"canvas_packet(m, {result})"
        calls.append(f"case {n}: {{ {take}{answer}({result}); }}")
        if name in CHANGES | PICTURES or name in ("eye_count", "eye_pixels"):
            run.append((n, name, ("quick_forget(m); " if name == "begin" else "") + ("return " if results == ["i32"] else "") + call("m", "a") + ";" + ("" if results == ["i32"] else " return 0;")))
        names.append(name)
    missing = (CHANGES | PICTURES) - set(names)
    if missing:
        sys.exit(f"the engine lost {missing}")
    put(out / "west_calls.h", "\n".join(calls) + "\n")
    put(out / "west_run.h", "/* Generated by prepare.py: the engine's calls by number. */\n#pragma once\n#include \"west.h\"\n#include \"workers.h\"\n#include \"quick.h\"\n"
        + "enum { " + ", ".join(f"CALL_{name.upper()} = {n}" for n, name, _ in run) + " };\n"
        + "static inline uint32_t west_run(uint8_t *m, int call, const uint32_t *a) {\n  switch (call) {\n"
        + "".join(f"    case {n}: {text}\n" for n, _, text in run) + "  }\n  return 0;\n}\n")
    game = out / "game.js"
    sp.run(["node", HERE / "bundle.cjs", WEST / "reference", game, ESBUILD], check=True)
    pictures = json.loads((WEST / "port/art/art.json").read_text())
    put(out / "art.h", "#include <stdint.h>\n" + "".join(f"extern const uint8_t art_{n}[], art_{n}_end[];\n" for n in pictures)
        + "static const struct { const char *name; int w, h; const uint8_t *data, *end; } west_art[] = {"
        + ", ".join(f'{{"{n}", {p["w"]}, {p["h"]}, art_{n}, art_{n}_end}}' for n, p in pictures.items()) + "};\n"
        + f"enum {{ WEST_CALLS = {len(names)} }};\nstatic const char *const west_call_names[] = {{" + ", ".join(f'"{n}"' for n in names) + "};\n")
    put(out / "blobs.c", """#ifdef __APPLE__
#define DATA ".section __DATA,__const\\n"
#define TEXT ".text\\n"
#define GLOBL(s) ".globl _" #s "\\n_" #s ":\\n"
#else
#define DATA ".section .rodata\\n"
#define TEXT ".text\\n"
#define GLOBL(s) ".globl " #s "\\n" #s ":\\n"
#endif
""" + blob("west_platform", HERE / "platform.js") + blob("west_game", game) + blob("west_samples", WEST / "port/sound/samples.z") + "".join(blob(f"art_{n}", WEST / f"port/art/{n}.z") for n in pictures))
    demo = os.environ.get("WEST_DEMO")  # a session file (test.c has the format), for the measuring build
    if not demo:
        put(out / "demo.c", "/* Only the measuring build has a session here. */\n")
    else:
        (out / "demo.c").write_text((out / "blobs.c").read_text().split("/* ")[0] + blob("west_demo", Path(demo)))
    link = out / "vendor"
    if not link.is_symlink():
        link.symlink_to(VENDOR)
    put(out / "plutovg-blend.c", quicken_sampler(VENDOR / "plutovg-1.2.0/source/plutovg-blend.c"))
    put(out / "quickjs.c", quicken_script(VENDOR / "quickjs-2025-09-13/quickjs.c"))


if __name__ == "__main__":
    main()
