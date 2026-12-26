/* WebAssembly operations whose C counterparts have undefined or different corners. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#define W_INLINE static inline __attribute__((always_inline, unused))
#define w_trap() __builtin_trap()
W_INLINE uint32_t w_clz32(uint32_t a) { return a ? (uint32_t)__builtin_clz(a) : 32; }
W_INLINE uint32_t w_ctz32(uint32_t a) { return a ? (uint32_t)__builtin_ctz(a) : 32; }
W_INLINE uint32_t w_popcnt32(uint32_t a) { return (uint32_t)__builtin_popcount(a); }
W_INLINE uint64_t w_clz64(uint64_t a) { return a ? (uint64_t)__builtin_clzll(a) : 64; }
W_INLINE uint64_t w_ctz64(uint64_t a) { return a ? (uint64_t)__builtin_ctzll(a) : 64; }
W_INLINE uint64_t w_popcnt64(uint64_t a) { return (uint64_t)__builtin_popcountll(a); }
#define W_DIVIDE(N, S) \
  W_INLINE uint##N##_t w_div_u##N(uint##N##_t a, uint##N##_t b) { if (!b) w_trap(); return a / b; } \
  W_INLINE uint##N##_t w_rem_u##N(uint##N##_t a, uint##N##_t b) { if (!b) w_trap(); return a % b; } \
  W_INLINE uint##N##_t w_div_s##N(uint##N##_t a, uint##N##_t b) { if (!b || (a == (uint##N##_t)1 << (N - 1) && b == (uint##N##_t)-1)) w_trap(); return (uint##N##_t)((int##N##_t)a / (int##N##_t)b); } \
  W_INLINE uint##N##_t w_rem_s##N(uint##N##_t a, uint##N##_t b) { if (!b) w_trap(); return b == (uint##N##_t)-1 ? 0 : (uint##N##_t)((int##N##_t)a % (int##N##_t)b); } \
  W_INLINE uint##N##_t w_rotl##N(uint##N##_t a, uint##N##_t b) { b &= N - 1; return b ? a << b | a >> (N - b) : a; } \
  W_INLINE uint##N##_t w_rotr##N(uint##N##_t a, uint##N##_t b) { b &= N - 1; return b ? a >> b | a << (N - b) : a; }
W_DIVIDE(32, int32_t)
W_DIVIDE(64, int64_t)
#define W_BITS(T, F, name) W_INLINE T name(F a) { T r; memcpy(&r, &a, sizeof r); return r; }
W_BITS(uint32_t, float, w_bits_i32)
W_BITS(uint64_t, double, w_bits_i64)
W_BITS(float, uint32_t, w_bits_f32)
W_BITS(double, uint64_t, w_bits_f64)
#ifdef __aarch64__ /* The same rules: NaN spreads and -0 is below +0. */
W_INLINE float w_min32(float a, float b) { float r; __asm__("fmin %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(b)); return r; }
W_INLINE float w_max32(float a, float b) { float r; __asm__("fmax %s0, %s1, %s2" : "=w"(r) : "w"(a), "w"(b)); return r; }
W_INLINE double w_min64(double a, double b) { double r; __asm__("fmin %d0, %d1, %d2" : "=w"(r) : "w"(a), "w"(b)); return r; }
W_INLINE double w_max64(double a, double b) { double r; __asm__("fmax %d0, %d1, %d2" : "=w"(r) : "w"(a), "w"(b)); return r; }
#else
#define W_MINMAX(T, N) \
  W_INLINE T w_min##N(T a, T b) { return a != a || b != b ? (T)NAN : a == b ? (signbit(a) ? a : b) : a < b ? a : b; } \
  W_INLINE T w_max##N(T a, T b) { return a != a || b != b ? (T)NAN : a == b ? (signbit(a) ? b : a) : a > b ? a : b; }
W_MINMAX(float, 32)
W_MINMAX(double, 64)
#endif
W_INLINE uint32_t w_sat_s32(double a) { return a != a ? 0 : a <= -2147483648. ? 0x80000000u : a >= 2147483647. ? 0x7fffffffu : (uint32_t)(int32_t)a; }
W_INLINE uint32_t w_sat_u32(double a) { return !(a > 0) ? 0 : a >= 4294967295. ? 0xffffffffu : (uint32_t)a; }
W_INLINE uint64_t w_sat_s64(double a) { return a != a ? 0 : a < -9223372036854775808. ? 1ull << 63 : a >= 9223372036854775808. ? ~0ull >> 1 : (uint64_t)(int64_t)a; }
W_INLINE uint64_t w_sat_u64(double a) { return !(a > 0) ? 0 : a >= 18446744073709551616. ? ~0ull : (uint64_t)a; }
W_INLINE uint32_t w_trunc_s32(double a) { if (!(a > -2147483649. && a < 2147483648.)) w_trap(); return (uint32_t)(int32_t)a; }
W_INLINE uint32_t w_trunc_u32(double a) { if (!(a > -1. && a < 4294967296.)) w_trap(); return (uint32_t)a; }
W_INLINE uint64_t w_trunc_s64(double a) { if (!(a >= -9223372036854775808. && a < 9223372036854775808.)) w_trap(); return (uint64_t)(int64_t)a; }
W_INLINE uint64_t w_trunc_u64(double a) { if (!(a > -1. && a < 18446744073709551616.)) w_trap(); return (uint64_t)a; }
/* Memory never moves: the owner reserves the limit up front, zeroed. */
#define w_grow(m, n) ({ WasmState *s_ = W_STATE(m); uint32_t old_ = s_->pages, n_ = (n); n_ > s_->limit - old_ ? (uint32_t)-1 : (s_->pages += n_, old_); })
