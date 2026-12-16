// SPDX-License-Identifier: GPL-3.0-or-later
/* Bit-identity harness for the float and paired-single helpers of the
 * recompiled module (GXRuntime core + the helpers DolRecomp emits into
 * generated.h).
 *
 * run.py compiles this file twice, once against the reference sources and
 * once against the current ones, runs both with the same seed and compares
 * the per-group digests. Every output bit is hashed: result registers (both
 * lanes), FPSCR, CR, MSR/SRR0/SRR1/PC/exception state, return values, RAM,
 * and every external read/write and journal callback with its arguments.
 *
 *   harness [--seed N] [--scale K] [--only GROUP] [--dump N]
 *
 * --dump N prints the first N cases of each group as hex lines (for diffing
 * when a digest differs). Output: "group <name> <cases> <digest>" lines. */
#include "core/cpu.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

/* The helpers DolRecomp writes into generated.h (dolrecomp_f32_from_bits,
 * dolrecomp_f32_to_bits, ...), extracted from emitter.c by run.py. */
#include "emitted_helpers.h"

/* In the runtime's private header; used to build rounding-tie operands. */
f64 force_25bit_c(f64 d);

/* ---------------------------------------------------------------- hashing */

static u64 g_hash;
static u64 g_cases;
static long g_dump_left;
static long g_dump_limit;
static const char* g_group;

static void h_bytes(const void* data, size_t size) {
    const u8* p = (const u8*)data;
    for (size_t i = 0; i < size; ++i) {
        g_hash ^= p[i];
        g_hash *= 0x100000001B3ull;
    }
}
static void h_u64(u64 v) { h_bytes(&v, sizeof(v)); }
static void h_u32(u32 v) { h_bytes(&v, sizeof(v)); }
static void h_f64(f64 v) { u64 b; memcpy(&b, &v, 8); h_u64(b); }

static void group_begin(const char* name) {
    g_group = name;
    g_hash = 0xCBF29CE484222325ull;
    g_cases = 0;
    g_dump_left = g_dump_limit;
}
static void group_end(void) {
    printf("group %s %llu %016llx\n", g_group, (unsigned long long)g_cases,
           (unsigned long long)g_hash);
    fflush(stdout);
}

/* One case's observable output, also printed when dumping. */
static void case_out(const u64* words, int count) {
    for (int i = 0; i < count; ++i)
        h_u64(words[i]);
    ++g_cases;
    if (g_dump_left > 0) {
        --g_dump_left;
        printf("case %s %llu", g_group, (unsigned long long)(g_cases - 1));
        for (int i = 0; i < count; ++i)
            printf(" %016llx", (unsigned long long)words[i]);
        printf("\n");
    }
}

/* ---------------------------------------------------------------- random */

static u64 g_rng = 0x9E3779B97F4A7C15ull;
static u64 rnd(void) { /* splitmix64 */
    u64 z = (g_rng += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}
static f64 from_bits(u64 b) { f64 v; memcpy(&v, &b, 8); return v; }
static u64 bits_of(f64 v) { u64 b; memcpy(&b, &v, 8); return b; }

/* A double as the guest's FPRs hold them: mostly single-precision values
 * (the paired-single unit only produces those), plus raw doubles and edges. */
static const u64 k_edges[] = {
    0x0000000000000000ull, 0x8000000000000000ull, /* +-0 */
    0x3FF0000000000000ull, 0xBFF0000000000000ull, /* +-1 */
    0x7FF0000000000000ull, 0xFFF0000000000000ull, /* +-inf */
    0x7FF8000000000000ull, 0xFFF8000000000000ull, /* default qNaN */
    0x7FF8000000000123ull, 0xFFFC00000000ABCDull, /* qNaN payloads */
    0x7FF0000000000001ull, 0xFFF4000000000000ull, /* sNaN */
    0x7FF7FFFFFFFFFFFFull, 0x7FF0000020000000ull, /* sNaN, payload in single range */
    0x0000000000000001ull, 0x8000000000000001ull, /* smallest double denormal */
    0x000FFFFFFFFFFFFFull, 0x800FFFFFFFFFFFFFull, /* largest double denormal */
    0x0010000000000000ull, 0x8010000000000000ull, /* smallest double normal */
    0x3810000000000000ull, 0xB810000000000000ull, /* smallest single normal */
    0x380FFFFFE0000000ull, 0xB80FFFFFE0000000ull, /* largest single denormal */
    0x36A0000000000000ull, 0xB6A0000000000000ull, /* smallest single denormal */
    0x3690000000000000ull, 0x3680000000000000ull, /* below single denormals */
    0x47EFFFFFE0000000ull, 0xC7EFFFFFE0000000ull, /* largest single */
    0x47EFFFFFF0000000ull, 0x47F0000000000000ull, /* single overflow edge */
    0x7FEFFFFFFFFFFFFFull, 0xFFEFFFFFFFFFFFFFull, /* largest double */
    0x3FF0000010000000ull, 0x3FF0000030000000ull, /* single rounding ties */
    0x3FF000000FFFFFFFull, 0x3FF0000008000000ull, /* 25-bit rounding edges */
    0x3FEFFFFFF0000000ull, 0x4000000000000000ull,
    0x3E70000000000000ull, 0xC160000000000000ull,
};
#define EDGE_COUNT (sizeof(k_edges) / sizeof(k_edges[0]))

static f64 rnd_single_value(void) {
    u64 r = rnd();
    u32 bits = (u32)r;
    switch ((r >> 32) & 7u) {
    case 0: /* exponent near 1.0 so sums and products interact */
        bits = (bits & 0x807FFFFFu) | ((u32)(120 + ((r >> 40) % 16)) << 23);
        break;
    case 1: /* single denormals and tiny normals */
        bits = (bits & 0x80FFFFFFu);
        break;
    default:
        break;
    }
    f32 f; memcpy(&f, &bits, 4);
    if (isnan(f)) /* a float NaN converts with quieting; keep the raw pattern */
        return from_bits(convert_to_double(bits));
    return (f64)f;
}

static f64 rnd_operand(void) {
    u64 r = rnd();
    switch (r & 15u) {
    case 0: case 1:
        return from_bits(k_edges[(r >> 8) % EDGE_COUNT]);
    case 2: /* raw double */
        return from_bits(rnd());
    case 3: /* double near 1 with random low bits */
        return from_bits(0x3FF0000000000000ull | (rnd() & 0x000FFFFFFFFFFFFFull) |
                         ((r >> 20) & 1u ? 0x8000000000000000ull : 0));
    default:
        return rnd_single_value();
    }
}

/* ---------------------------------------------------------------- CPU */

#define RAM_SIZE (1u << 16)
static CPUState g_cpu;
static u8 g_ram[RAM_SIZE + 64];

static u64 ext_read(CPUState* cpu, u32 ea, u8 size) {
    (void)cpu;
    u64 v = ((u64)ea * 0x9E3779B97F4A7C15ull) ^ size;
    h_u32(0xE0E0E0E0u); h_u32(ea); h_u32(size);
    return v;
}
static void ext_write(CPUState* cpu, u32 ea, u64 value, u8 size) {
    (void)cpu;
    h_u32(0xE1E1E1E1u); h_u32(ea); h_u64(value); h_u32(size);
}
static void journal(u32 offset, u32 size, void* user) {
    (void)user;
    h_u32(0xE2E2E2E2u); h_u32(offset); h_u32(size);
}

static void cpu_setup(void) {
    memset(&g_cpu, 0, sizeof(g_cpu));
    g_cpu.ram = g_ram;
    g_cpu.ram_size = RAM_SIZE;
    g_cpu.external_read = ext_read;
    g_cpu.external_write = ext_write;
    g_cpu.msr = PPC_MSR_FP;
    g_cpu.hid2 = PPC_HID2_LSQE | PPC_HID2_PSE;
}

/* FPSCR with a rounding mode, NI and the enables, and the host FPU armed the
 * way the game's mtfsf would arm it. */
static void set_fpscr(u32 fpscr) {
    g_cpu.fpscr = fpscr;
    ppc_fpscr_control_updated(&g_cpu);
}

static u32 rnd_fpscr_status(void) {
    /* sticky bits, FPRF and FI/FR from an earlier instruction */
    return (u32)rnd() & 0xFFFFF000u & ~0x60000000u /* VX/FEX are summaries */;
}

/* ---------------------------------------------------------------- FPU groups */

typedef void (*PsOp)(int variant, u8 d, u8 a, u8 c, u8 b);

static void run_ps(int variant, u8 d, u8 a, u8 c, u8 b) {
    switch (variant) {
    case 0: ppc_ps_madd_op(&g_cpu, d, a, c, b, false, false); break;
    case 1: ppc_ps_madd_op(&g_cpu, d, a, c, b, true, false); break;
    case 2: ppc_ps_madd_op(&g_cpu, d, a, c, b, false, true); break;
    case 3: ppc_ps_madd_op(&g_cpu, d, a, c, b, true, true); break;
    case 4: ppc_ps_madds0(&g_cpu, d, a, c, b); break;
    case 5: ppc_ps_madds1(&g_cpu, d, a, c, b); break;
    case 6: ppc_fmadd_op(&g_cpu, d, a, c, b, true, false, false); break;
    case 7: ppc_fmadd_op(&g_cpu, d, a, c, b, false, true, true); break;
    }
}

/* Operands that make the fused result land on (or next to) the single
 * rounding tie ni_madd_msub corrects: a*c exact, b = tie - a*c. */
static void tie_operands(f64* a, f64* c, f64* b) {
    f64 x = rnd_single_value(), y = rnd_single_value();
    if (!isfinite(x) || !isfinite(y)) { *a = x; *c = y; *b = rnd_operand(); return; }
    f64 p = x * force_25bit_c(y);
    u64 t = bits_of(p) & ~0x1FFFFFFFull;
    t |= 0x10000000ull;
    t += (rnd() & 0xFFFFFFull) << 29; /* move the tie a few units away */
    f64 tie = from_bits(t);
    f64 diff = tie - p;
    switch (rnd() & 3u) {
    case 0: break;
    case 1: diff = from_bits(bits_of(diff) + 1); break;
    case 2: diff = from_bits(bits_of(diff) - 1); break;
    case 3: diff = (f64)(f32)diff; break;
    }
    *a = x; *c = y; *b = diff;
}

static void fpu_case_regs(u8* d, u8* a, u8* c, u8* b) {
    u64 r = rnd();
    *a = (u8)(r & 31u); *c = (u8)((r >> 5) & 31u); *b = (u8)((r >> 10) & 31u);
    *d = (r >> 15) & 3u ? (u8)((r >> 20) & 31u) : *a; /* sometimes d aliases a */
}

static void group_ps(const char* name, int variant, long count, bool ties) {
    group_begin(name);
    for (long i = 0; i < count; ++i) {
        u8 d, a, c, b;
        fpu_case_regs(&d, &a, &c, &b);
        f64 in[6];
        for (int k = 0; k < 6; ++k) in[k] = rnd_operand();
        if (ties) {
            tie_operands(&in[0], &in[1], &in[2]);
            tie_operands(&in[3], &in[4], &in[5]);
        }
        u32 status = rnd_fpscr_status();
        u32 enables = (u32)rnd() & 0xF8u; /* VE OE UE ZE XE */
        for (u32 mode = 0; mode < 8; ++mode) {
            g_cpu.fpr[a] = in[0]; g_cpu.fpr[c] = in[1]; g_cpu.fpr[b] = in[2];
            g_cpu.ps1[a] = in[3]; g_cpu.ps1[c] = in[4]; g_cpu.ps1[b] = in[5];
            g_cpu.fpr[d] = from_bits(0x1111111111111111ull);
            g_cpu.ps1[d] = from_bits(0x2222222222222222ull);
            if (d == a) { g_cpu.fpr[a] = in[0]; g_cpu.ps1[a] = in[3]; }
            set_fpscr(status | enables | (mode & 3u) | ((mode & 4u) ? 0x4u : 0u));
            run_ps(variant, d, a, c, b);
            u64 out[4] = {bits_of(g_cpu.fpr[d]), bits_of(g_cpu.ps1[d]), g_cpu.fpscr,
                          ((u64)d << 32) | ((u64)a << 24) | ((u64)c << 16) | ((u64)b << 8) | mode};
            case_out(out, 4);
        }
    }
    group_end();
}

static void group_fma(const char* name, bool single, long count, bool ties) {
    group_begin(name);
    for (long i = 0; i < count; ++i) {
        f64 a = rnd_operand(), c = rnd_operand(), b = rnd_operand();
        if (ties)
            tie_operands(&a, &c, &b);
        u32 status = rnd_fpscr_status();
        u32 enables = (u32)rnd() & 0xF8u;
        for (u32 form = 0; form < 4; ++form) {
            bool subtract = form & 1u, negative = (form >> 1) & 1u;
            for (u32 mode = 0; mode < 8; ++mode) {
                set_fpscr(status | enables | (mode & 3u) | ((mode & 4u) ? 0x4u : 0u));
                f64 result = from_bits(0x3333333333333333ull);
                bool ok = ppc_fma(&g_cpu, a, c, b, single, subtract, negative, &result);
                u64 out[3] = {bits_of(result), g_cpu.fpscr, ((u64)ok << 8) | (form << 4) | mode};
                case_out(out, 3);
            }
        }
    }
    group_end();
}

/* ---------------------------------------------------------------- conversions */

static void group_convert_exhaustive(const char* name, int which, u32 step) {
    group_begin(name);
    u64 acc = 0;
    u32 v = 0;
    do {
        u64 r = which == 0 ? convert_to_double(v) : bits_of(dolrecomp_f32_from_bits(v));
        /* hash every result cheaply: fold into a running mix, emit every 2^16 */
        acc = (acc ^ r) * 0x100000001B3ull + v;
        if ((v & 0xFFFFu) == 0xFFFFu) {
            u64 out[1] = {acc};
            case_out(out, 1);
            acc = 0;
        }
        v += step;
    } while (v != 0 && v >= step);
    group_end();
}

static void group_to_single(const char* name, int which, long count) {
    group_begin(name);
    for (long i = 0; i < count; ++i) {
        u64 x;
        u64 r = rnd();
        switch (r & 3u) {
        case 0: x = rnd(); break;
        case 1: x = k_edges[(r >> 8) % EDGE_COUNT]; break;
        case 2: x = bits_of(rnd_single_value()); break;
        default: /* exponents 860..910: the denormal-store window */
            x = (rnd() & 0x800FFFFFFFFFFFFFull) | ((u64)(860 + (r >> 8) % 51) << 52);
            break;
        }
        set_fpscr((u32)(r >> 60) & 7u); /* NI on: the host runs with DAZ/FTZ */
        u64 out[2];
        out[0] = x;
        out[1] = which == 0 ? convert_to_single_ftz(x)
               : which == 1 ? convert_to_single(x)
                            : dolrecomp_f32_to_bits(from_bits(x));
        case_out(out, 2);
    }
    group_end();
}

/* ---------------------------------------------------------------- psq */

static const u32 k_psq_addresses[] = {
    0x80000000u, 0x80000004u, 0x80000100u, 0x80000101u, 0x80000102u, 0x80000103u,
    0xC0000200u, 0xC0000205u, /* uncached mirror */
    0x80000000u + RAM_SIZE - 8u, 0x80000000u + RAM_SIZE - 7u, /* last 8 bytes */
    0x80000000u + RAM_SIZE - 4u, 0x80000000u + RAM_SIZE - 3u, /* straddles the end */
    0x80000000u + RAM_SIZE - 1u, 0x80000000u + RAM_SIZE,      /* outside */
    0xCC008000u, 0x7FFFFFFCu, 0xFFFFFFFCu, 0x00000010u, 0x40000000u, 0xBFFFFFFCu,
};
#define PSQ_ADDR_COUNT (sizeof(k_psq_addresses) / sizeof(k_psq_addresses[0]))

static u32 rnd_psq_address(void) {
    u64 r = rnd();
    if (r & 1u)
        return k_psq_addresses[(r >> 8) % PSQ_ADDR_COUNT];
    return 0x80000000u | ((r >> 16) & 0x40000000u) | (u32)((r >> 32) % (RAM_SIZE + 16u));
}

static void fill_ram(void) {
    for (u32 i = 0; i < RAM_SIZE; i += 4) {
        u32 w;
        u64 r = rnd();
        switch (r & 7u) {
        case 0: w = (u32)(k_edges[(r >> 8) % EDGE_COUNT] >> 32); break;
        case 1: w = (u32)(r >> 32) & 0x807FFFFFu; break; /* single denormal / zero */
        case 2: w = ((u32)(r >> 32) & 0x807FFFFFu) | 0x7F800000u; break; /* inf / NaN */
        default: w = (u32)(r >> 32); break;
        }
        memcpy(&g_ram[i], &w, 4);
    }
}

static u64 fnv_bytes(const u8* p, size_t n) {
    u64 h = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 0x100000001B3ull; }
    return h;
}

static void psq_state_out_ram(u8 reg, bool ok, u64 ram_hash) {
    u64 out[9] = {bits_of(g_cpu.fpr[reg]), bits_of(g_cpu.ps1[reg]), g_cpu.exception,
                  ((u64)g_cpu.srr0 << 32) | g_cpu.srr1, ((u64)g_cpu.msr << 32) | g_cpu.pc,
                  g_cpu.program_exception, ((u64)g_cpu.reserve_valid << 32) | g_cpu.reserve_addr,
                  ok, ram_hash};
    case_out(out, 9);
}

static void psq_state_out(u8 reg, bool ok) { psq_state_out_ram(reg, ok, 0); }

static void reset_exception_state(void) {
    g_cpu.exception = 0;
    g_cpu.program_exception = 0;
    g_cpu.srr0 = g_cpu.srr1 = 0;
    g_cpu.msr = PPC_MSR_FP;
    g_cpu.pc = 0;
}

static void group_psq_load(const char* name, long count) {
    group_begin(name);
    fill_ram();
    for (long i = 0; i < count; ++i) {
        u64 r = rnd();
        u8 reg = (u8)(r & 31u);
        u8 gi = (u8)((r >> 5) & 7u);
        bool w = (r >> 8) & 1u, indexed = (r >> 9) & 1u;
        u32 type = (r >> 10) & 7u;
        if ((r >> 13) & 1u) type = 0; /* weight the fast path */
        u32 scale = (u32)(r >> 16) & 0x3Fu;
        if ((r >> 22) & 1u) scale = 0;
        /* load fields: type bits 16-18, scale bits 24-29; random store fields */
        g_cpu.gqr[gi] = ((u32)rnd() & 0x00003F07u) | (scale << 24) | (type << 16);
        g_cpu.hid2 = ((r >> 40) & 7u) ? (PPC_HID2_LSQE | PPC_HID2_PSE) : PPC_HID2_PSE;
        g_cpu.exram = NULL;
        set_fpscr((u32)(r >> 50) & 7u);
        reset_exception_state();
        g_cpu.fpr[reg] = from_bits(0x4444444444444444ull);
        g_cpu.ps1[reg] = from_bits(0x5555555555555555ull);
        u32 ea = rnd_psq_address();
        bool ok = ppc_psq_load_inline(&g_cpu, reg, ea, w, gi, indexed, 0x80001234u);
        psq_state_out(reg, ok);
        if ((i & 4095) == 4095)
            fill_ram();
    }
    group_end();
}

/* Constant-argument call sites, as the generated code has them: the inlined
 * fast path folds w/indexed/gqr per site. */
#define PSQ_SITE(W, GI, IDX)                                                        \
    do {                                                                            \
        reset_exception_state();                                                    \
        g_cpu.fpr[7] = from_bits(0x4444444444444444ull);                            \
        g_cpu.ps1[7] = from_bits(0x5555555555555555ull);                            \
        bool ok_ = ppc_psq_load_inline(&g_cpu, 7, ea, W, GI, IDX, 0x80004321u);     \
        psq_state_out(7, ok_);                                                      \
        reset_exception_state();                                                    \
        ok_ = ppc_psq_store_inline(&g_cpu, 9, ea2, W, GI, IDX, 0x80004325u);        \
        psq_state_out_ram(9, ok_, fnv_bytes(g_ram, 64) ^ fnv_bytes(g_ram + RAM_SIZE - 64, 64) * 3u ^ \
                          fnv_bytes(g_ram + ((ea2 - 0x80000000u) & 0xFFC0u), 64) * 5u); \
    } while (0)

static void group_psq_sites(const char* name, long count) {
    group_begin(name);
    fill_ram();
    for (long i = 0; i < count; ++i) {
        u64 r = rnd();
        for (int k = 0; k < 8; ++k) {
            u32 type = (u32)(rnd() % 8u);
            if (rnd() & 1u) type = 0;
            u32 st = (rnd() & 1u) ? 0u : (u32)(rnd() % 8u);
            g_cpu.gqr[k] = ((u32)(rnd() & 0x3Fu) << 24) | (type << 16) | ((u32)(rnd() & 0x3Fu) << 8) | st;
            if (rnd() & 1u) g_cpu.gqr[k] &= 0x00070007u; /* scale 0 */
        }
        g_cpu.hid2 = (r & 7u) ? (PPC_HID2_LSQE | PPC_HID2_PSE) : PPC_HID2_PSE;
        set_fpscr((u32)(r >> 50) & 7u);
        g_mem_write_journal = (r >> 3) & 7u ? NULL : journal;
        g_cpu.reserve_valid = (r >> 6) & 1u;
        u32 ea = rnd_psq_address(), ea2 = rnd_psq_address();
        g_cpu.reserve_addr = (r >> 7) & 1u ? ea2 : (u32)rnd();
        g_cpu.fpr[9] = rnd_operand();
        g_cpu.ps1[9] = rnd_operand();
        PSQ_SITE(false, 0, false);
        PSQ_SITE(true, 0, false);
        PSQ_SITE(false, 0, true);
        PSQ_SITE(true, 0, true);
        PSQ_SITE(false, 3, false);
        PSQ_SITE(true, 5, true);
        PSQ_SITE(false, 7, true);
        PSQ_SITE(true, 6, false);
        if ((i & 1023) == 1023)
            fill_ram();
    }
    g_mem_write_journal = NULL;
    group_end();
}

static void group_psq_store(const char* name, long count) {
    group_begin(name);
    memset(g_ram, 0, sizeof(g_ram));
    for (long i = 0; i < count; ++i) {
        u64 r = rnd();
        u8 reg = (u8)(r & 31u);
        u8 gi = (u8)((r >> 5) & 7u);
        bool w = (r >> 8) & 1u, indexed = (r >> 9) & 1u;
        u32 type = (r >> 10) & 7u;
        if ((r >> 13) & 1u) type = 0;
        u32 scale = (u32)(r >> 16) & 0x3Fu;
        if ((r >> 22) & 1u) scale = 0;
        /* store fields: type bits 0-2, scale bits 8-13; random load fields */
        g_cpu.gqr[gi] = ((u32)rnd() & 0x3F070000u) | (scale << 8) | type;
        g_cpu.hid2 = ((r >> 40) & 7u) ? (PPC_HID2_LSQE | PPC_HID2_PSE) : PPC_HID2_PSE;
        g_mem_write_journal = ((r >> 43) & 7u) ? NULL : journal;
        g_cpu.exram = NULL;
        set_fpscr((u32)(r >> 50) & 7u);
        reset_exception_state();
        u32 ea = rnd_psq_address();
        g_cpu.reserve_valid = (r >> 46) & 1u;
        g_cpu.reserve_addr = ((r >> 47) & 1u) ? (ea + (u32)((r >> 48) & 63u) - 32u) : (u32)rnd();
        g_cpu.fpr[reg] = rnd_operand();
        g_cpu.ps1[reg] = rnd_operand();
        u64 in_words[4] = {((u64)ea << 32) | g_cpu.gqr[gi], bits_of(g_cpu.fpr[reg]),
                           bits_of(g_cpu.ps1[reg]),
                           ((u64)g_cpu.hid2 << 32) | ((u64)w << 1) | indexed |
                               ((u64)(g_mem_write_journal != NULL) << 2)};
        bool ok = ppc_psq_store_inline(&g_cpu, reg, ea, w, gi, indexed, 0x80005678u);
        u32 off = (ea & ~0x40000000u) - 0x80000000u;
        u64 ram_hash = 0;
        if (off < RAM_SIZE + 8u) {
            u32 lo = off >= 8u ? off - 8u : 0u;
            ram_hash = fnv_bytes(g_ram + lo, 24);
            if (g_dump_left > 0) {
                printf("ram");
                for (int k = 0; k < 24; ++k) printf(" %02x", g_ram[lo + k]);
                printf("\n");
            }
            memset(g_ram + lo, 0, 24);
        }
        h_bytes(in_words, sizeof(in_words));
        if (g_dump_left > 0)
            printf("in %016llx %016llx %016llx %016llx ram %016llx\n", (unsigned long long)in_words[0],
                   (unsigned long long)in_words[1], (unsigned long long)in_words[2],
                   (unsigned long long)in_words[3], (unsigned long long)fnv_bytes(g_ram, RAM_SIZE));
        psq_state_out_ram(reg, ok, ram_hash);
    }
    g_mem_write_journal = NULL;
    group_end();
}

/* ---------------------------------------------------------------- main */

int main(int argc, char** argv) {
    u64 seed = 1;
    long scale = 1;
    const char* only = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--seed") && i + 1 < argc) seed = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = strtol(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc) g_dump_limit = strtol(argv[++i], NULL, 0);
        else { fprintf(stderr, "unknown argument %s\n", argv[i]); return 2; }
    }
    cpu_setup();
#if defined(__x86_64__) || defined(_M_X64)
    {
        unsigned eax, ebx, ecx, edx;
        __asm__ __volatile__("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(1u), "c"(0u));
        const char* no_fma = getenv("GXRUNTIME_NO_FMA");
        printf("host_fma3 %d no_fma_env %s\n", (ecx >> 12) & 1, no_fma ? no_fma : "-");
    }
#endif
#define RUN(name, call) \
    if (!only || !strcmp(only, name)) { g_rng = seed * 0x9E3779B97F4A7C15ull + __LINE__; call; }

    RUN("convert_to_double_all", group_convert_exhaustive("convert_to_double_all", 0, 1u));
    RUN("f32_from_bits_all", group_convert_exhaustive("f32_from_bits_all", 1, 1u));
    RUN("convert_to_single_ftz", group_to_single("convert_to_single_ftz", 0, 2000000L * scale));
    RUN("convert_to_single", group_to_single("convert_to_single", 1, 2000000L * scale));
    RUN("f32_to_bits", group_to_single("f32_to_bits", 2, 2000000L * scale));
    RUN("ps_madd", group_ps("ps_madd", 0, 400000L * scale, false));
    RUN("ps_msub", group_ps("ps_msub", 1, 400000L * scale, false));
    RUN("ps_nmadd", group_ps("ps_nmadd", 2, 400000L * scale, false));
    RUN("ps_nmsub", group_ps("ps_nmsub", 3, 400000L * scale, false));
    RUN("ps_madds0", group_ps("ps_madds0", 4, 400000L * scale, false));
    RUN("ps_madds1", group_ps("ps_madds1", 5, 400000L * scale, false));
    RUN("fmadd_op_s", group_ps("fmadd_op_s", 6, 200000L * scale, false));
    RUN("fmadd_op_d", group_ps("fmadd_op_d", 7, 200000L * scale, false));
    RUN("ps_madd_ties", group_ps("ps_madd_ties", 0, 400000L * scale, true));
    RUN("ps_nmsub_ties", group_ps("ps_nmsub_ties", 3, 200000L * scale, true));
    RUN("ps_madds0_ties", group_ps("ps_madds0_ties", 4, 200000L * scale, true));
    RUN("ps_madds1_ties", group_ps("ps_madds1_ties", 5, 200000L * scale, true));
    RUN("fma_single", group_fma("fma_single", true, 300000L * scale, false));
    RUN("fma_double", group_fma("fma_double", false, 300000L * scale, false));
    RUN("fma_single_ties", group_fma("fma_single_ties", true, 300000L * scale, true));
    RUN("psq_load", group_psq_load("psq_load", 3000000L * scale));
    RUN("psq_store", group_psq_store("psq_store", 3000000L * scale));
    RUN("psq_sites", group_psq_sites("psq_sites", 300000L * scale));
#undef RUN
    return 0;
}
