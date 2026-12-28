/* zarc_rt.h - the Zarc runtime (header only, no hidden allocation machinery)
 *
 * Generated C includes this file. Compile with -DZARC_CHECKED for the debug
 * behavior of 'zc run' (integer overflow traps); without it integers wrap.
 */
#ifndef ZARC_RT_H
#define ZARC_RT_H

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ----------------------------------------------------------------- str */

typedef struct {
    const char *ptr;
    int64_t len;
} zstr;

#define ZSTR(p, n) ((zstr){(p), (n)})

static inline bool zarc_str_eq(zstr a, zstr b)
{
    return a.len == b.len && (a.len == 0 || memcmp(a.ptr, b.ptr, (size_t)a.len) == 0);
}

/* ---------------------------------------------------------------- traps */

static inline _Noreturn void zarc_trap(const char *msg)
{
    fflush(stdout);
    fprintf(stderr, "zarc: trap: %s\n", msg);
    exit(1);
}

/* ------------------------------------------------------- int arithmetic */

#ifdef ZARC_CHECKED
static inline int64_t zarc_add(int64_t a, int64_t b)
{
    int64_t r;
    if (__builtin_add_overflow(a, b, &r)) zarc_trap("integer overflow in '+'");
    return r;
}
static inline int64_t zarc_sub(int64_t a, int64_t b)
{
    int64_t r;
    if (__builtin_sub_overflow(a, b, &r)) zarc_trap("integer overflow in '-'");
    return r;
}
static inline int64_t zarc_mul(int64_t a, int64_t b)
{
    int64_t r;
    if (__builtin_mul_overflow(a, b, &r)) zarc_trap("integer overflow in '*'");
    return r;
}
static inline int64_t zarc_neg(int64_t a)
{
    if (a == INT64_MIN) zarc_trap("integer overflow in unary '-'");
    return -a;
}
#else
static inline int64_t zarc_add(int64_t a, int64_t b) { return (int64_t)((uint64_t)a + (uint64_t)b); }
static inline int64_t zarc_sub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }
static inline int64_t zarc_mul(int64_t a, int64_t b) { return (int64_t)((uint64_t)a * (uint64_t)b); }
static inline int64_t zarc_neg(int64_t a) { return (int64_t)(0 - (uint64_t)a); }
#endif

/* Division by zero always traps, in every build mode. */
static inline int64_t zarc_div(int64_t a, int64_t b)
{
    if (b == 0) zarc_trap("division by zero");
    if (b == -1) return zarc_neg(a);
    return a / b;
}

static inline int64_t zarc_mod(int64_t a, int64_t b)
{
    if (b == 0) zarc_trap("division by zero");
    if (b == -1) return 0;
    return a % b;
}

/* ----------------------------------------------- print and interpolation */

typedef struct {
    int kind; /* 0 literal text, 1 int, 2 float, 3 bool, 4 str */
    zstr s;
    int64_t i;
    double f;
    bool b;
} zpart;

#define ZP_LIT(p, n) ((zpart){.kind = 0, .s = {(p), (n)}})
#define ZP_INT(v) ((zpart){.kind = 1, .i = (v)})
#define ZP_FLT(v) ((zpart){.kind = 2, .f = (v)})
#define ZP_BOOL(v) ((zpart){.kind = 3, .b = (v)})
#define ZP_STR(v) ((zpart){.kind = 4, .s = (v)})

/* Shortest text that reads back as the same double, always showing a '.' or exponent. */
static void zarc_fmt_f64(char *buf, size_t cap, double x)
{
    if (isnan(x)) { snprintf(buf, cap, "nan"); return; }
    if (isinf(x)) { snprintf(buf, cap, x < 0 ? "-inf" : "inf"); return; }
    int n = snprintf(buf, cap, "%.15g", x);
    if (strtod(buf, NULL) != x) n = snprintf(buf, cap, "%.17g", x);
    if (!strpbrk(buf, ".eE") && (size_t)n + 2 < cap) {
        buf[n] = '.';
        buf[n + 1] = '0';
        buf[n + 2] = '\0';
    }
}

static void zarc_part_write(const zpart *p, FILE *f)
{
    char tmp[64];
    switch (p->kind) {
    case 0:
    case 4:
        if (p->s.len > 0) fwrite(p->s.ptr, 1, (size_t)p->s.len, f);
        break;
    case 1: fprintf(f, "%lld", (long long)p->i); break;
    case 2:
        zarc_fmt_f64(tmp, sizeof tmp, p->f);
        fputs(tmp, f);
        break;
    case 3: fputs(p->b ? "true" : "false", f); break;
    }
}

static void zarc_print(int n, const zpart *parts)
{
    for (int i = 0; i < n; i++) zarc_part_write(&parts[i], stdout);
    fputc('\n', stdout);
}

/* Builds a string from parts. The buffer is not freed yet: real allocators
 * (and freeing) arrive with the memory model in a later zc version. */
static zstr zarc_interp(int n, const zpart *parts)
{
    char *buf = NULL;
    size_t len = 0;
    FILE *f = open_memstream(&buf, &len);
    if (!f) zarc_trap("out of memory");
    for (int i = 0; i < n; i++) zarc_part_write(&parts[i], f);
    fclose(f);
    return (zstr){buf, (int64_t)len};
}

/* ----------------------------------------------------------------- taut */

static _Noreturn bool zarc_taut_fail(const char *expr, const char *file, int line, zstr msg)
{
    fflush(stdout);
    if (msg.len > 0)
        fprintf(stderr, "zarc: taut failed: %.*s (%s:%d)\n", (int)msg.len, msg.ptr, file, line);
    else
        fprintf(stderr, "zarc: taut failed: %s (%s:%d)\n", expr, file, line);
    exit(1);
}

#endif
