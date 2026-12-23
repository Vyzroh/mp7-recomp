#!/usr/bin/env python3
"""Offline test of the floating-point code in the recompiled overlays.

Companion of test_overlays.py, which leaves out FPU and paired-single
arithmetic, quantized psq formats and FPSCR. Needs the same files: the extracted
game (setup.py) and the library made by tools/build_overlays.py --all.

The expected results come from a reference written for this test. It works on
integers only, so the host's floating-point unit has no part in it: every result
is computed exactly and then rounded once. It is written from

  - the PowerPC Programming Environments Manual and the 750CL manual (formats,
    exception bits, FPRF, compares, conversions, quantization),
  - behaviour known from hardware tests where the manuals are silent, as
    described in the reference emulator's interpreter: frC is rounded to 25 bits
    in single-precision multiplies, NaN operands win in the order A, B, C, with
    NI set a result below the smallest normal single is zero even if it would
    round up to it, the estimate tables, the upper word that fctiw leaves.

What runs:

  1. Operand decks. Every distinct FPU arithmetic, compare, convert, move and
     psq instruction in the library, at one address each, with pairs of edge
     values (zeros, denormals, infinities, NaNs, rounding and range limits),
     rounding ties and random values. The instructions of a form share its deck.
     psq runs with all integer formats and scales.
  2. Sweep. Every such instruction at its own address with ordinary values.
  3. Damage. Wrong instruction words, flipped result bits and a reference with a
     typical mistake in it all have to be noticed.

Both FPSCR[NI] settings are used. The game sets NI; the host then flushes
denormal results, and the test switches the host to the same mode.

How a result is observed. Native code has no stop after an FPU instruction, but
each access outside its RAM goes through a callback, and the CPUState is complete
at that point. The native code here gets 8 bytes of RAM, so the first load or
store after the instruction shows the registers. The reference runs the
instructions in between; integer ones only cost it the CR fields they change. At
a branch on such a field it tries both ways.

A result that differs from the reference is accepted only if it equals the
result of a known deviation (DEVIATIONS below), bit for bit. Those shared with
the reference emulator's interpreter are accuracy choices. Those that aren't are
listed as defects, and fail the test with --strict.

Not covered: rounding modes other than nearest, the OX, UX and XX bits (and FR
and FI outside frsp and fctiw), which the runtime doesn't maintain, the OE, UE
and XE enables, VE and ZE with paired singles, NaNs stored in an integer format,
and GQR types 1 to 3. FPU instructions that no overlay contains aren't in the
library. NI = 1 needs Windows; other systems test only NI = 0.

Usage:
    python tests/test_overlays_fpu.py
    python tests/test_overlays_fpu.py --library PATH --patched FOLDER
    python tests/test_overlays_fpu.py --rel m769Dll.rel --sweeps 3
"""
from __future__ import annotations

import argparse
import ctypes as C
import math
import os
import random
import shutil
import struct
import sys
import tempfile
import time
from bisect import bisect_right
from collections import Counter, defaultdict
from concurrent.futures import ProcessPoolExecutor, as_completed
from fractions import Fraction
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_overlays import CPUState, Linked, Machine, open_library, read_patches  # noqa: E402

REPO_ROOT = Path(__file__).resolve().parent.parent
REL_DIR = REPO_ROOT / "work" / "game" / "files" / "dll"
BUILD_DIR = REPO_ROOT / "build" / "overlays"
LIBRARY_SUFFIX = {"win32": ".dll", "darwin": ".dylib"}.get(sys.platform, ".so")

M32, M64 = 0xFFFFFFFF, 0xFFFFFFFFFFFFFFFF
RAM_BASE = 0x80000000
RETURN_SENTINEL = 0x80003100
MSR = 0x9032 | 0x2000  # with FP

SIGN, INF, QUIET, FRACTION = 1 << 63, 0x7FF << 52, 1 << 51, (1 << 52) - 1
BELOW_SINGLE = (1 << 29) - 1  # fraction bits that a single doesn't have
DEFAULT_NAN, ONE = INF | QUIET, 1023 << 52

# FPSCR
FX, FEX, VX, OX, UX, ZX, XX = (1 << n for n in range(31, 24, -1))
VXSNAN, VXISI, VXIDI, VXZDZ, VXIMZ, VXVC, FR, FI = (1 << n for n in range(24, 16, -1))
VXSQRT, VXCVI, VE, ZE, NI = 1 << 9, 1 << 8, 1 << 7, 1 << 4, 1 << 2
VX_ANY = VXSNAN | VXISI | VXIDI | VXZDZ | VXIMZ | VXVC | 1 << 10 | VXSQRT | VXCVI
FPRF_SHIFT = 12
UNMODELLED = OX | UX | XX | FR | FI

# name: (shared with the reference emulator's interpreter, description)
DEVIATIONS = {
    "rounded twice": (True, "a single-precision result from operands with more than single "
                            "precision is rounded to double first"),
    "fma rounded twice": (True, "so is a fused multiply-add if the single result is denormal, or "
                                "if what rounding to double cuts off is itself too small for a "
                                "double"),
    "frC limit": (True, "rounding frC to 25 bits turns the largest doubles into infinity and "
                        "changes NaNs that aren't single NaNs"),
    "infinity / 0": (True, "counts as a division by zero: sets ZX, and ZE suppresses it"),
    "fres NaN": (True, "fres keeps all 52 fraction bits of a NaN"),
    "psq rounds first": (True, "an integer psq store rounds a double operand to single before "
                               "it truncates"),
}


class Unspecified(Exception):
    """The manuals leave the result open, or the reference doesn't know it."""


class Lost(Exception):
    """The native code did something else."""


# -------------------------------------------------------------- exact numbers
# A finite number is (sign, m, e) with the value m * 2**e, m >= 0.

def is_nan(bits: int) -> bool:
    return bits & ~SIGN > INF


def is_snan(bits: int) -> bool:
    return bits & ~SIGN > INF and not bits & QUIET


def is_inf(bits: int) -> bool:
    return bits & ~SIGN == INF


def is_zero(bits: int) -> bool:
    return not bits & ~SIGN


def unpack(bits: int):
    exponent, fraction = bits >> 52 & 0x7FF, bits & FRACTION
    if exponent:
        return bits >> 63, fraction | 1 << 52, exponent - 1075
    return bits >> 63, fraction, -1074


def pack(sign: int, m: int, e: int) -> int:
    """The double m * 2**e, which has to be exact."""
    if not m:
        return sign << 63
    unit = max(e + m.bit_length() - 53, -1074)
    m = m << e - unit if e >= unit else m >> unit - e
    # The leading bit of a normal number adds one to the exponent field.
    return sign << 63 | (unit + 1074 << 52) + m


def round_at(m: int, e: int, unit: int) -> int:
    """m * 2**e in multiples of 2**unit, to nearest, ties to even."""
    shift = unit - e
    if shift <= 0:
        return m << -shift
    result, rest, half = m >> shift, m & (1 << shift) - 1, 1 << shift - 1
    return result + (rest > half or rest == half and result & 1)


def rounded(number, precision: int, lowest: int, highest: int, flush: str = ""):
    """`lowest` and `highest` are the exponents of the smallest and largest normal
    number. flush: "before" or "after" says when results are checked for being too
    small. Returns (bits of a double, exact, the absolute value grew)."""
    sign, m, e = number
    if not m:
        return sign << 63, True, False
    top = e + m.bit_length() - 1
    unit = top - precision + 1
    if flush and top < lowest and (flush == "before" or top < lowest - 1 or
                                   round_at(m, e, unit) < 1 << precision):
        return sign << 63, False, False
    unit = max(unit, lowest - precision + 1)
    result = round_at(m, e, unit)
    if result.bit_length() - 1 + unit > highest:
        return sign << 63 | INF, False, True
    delta = (result << unit - e) - m if unit > e else 0
    return pack(sign, result, unit), delta == 0, delta > 0


def to_double(number, flush: bool):
    return rounded(number, 53, -1022, 1023, "after" if flush else "")


def to_single(number, flush: bool, when: str = "before"):
    return rounded(number, 24, -126, 127, when if flush else "")


def exact_add(x, y):
    (sx, mx, ex), (sy, my, ey) = x, y
    if not mx and not my:
        return sx & sy, 0, 0
    low = min(ex, ey)
    total = ((-mx if sx else mx) << ex - low) + ((-my if sy else my) << ey - low)
    return int(total < 0), abs(total), low


def exact_multiply(x, y):
    return x[0] ^ y[0], x[1] * y[1], x[2] + y[2]


def exact_divide(x, y):
    """Enough quotient bits, and one more that is set if there is a rest."""
    quotient, rest = divmod(x[1] << 120, y[1])
    return x[0] ^ y[0], quotient << 1 | (rest != 0), x[2] - y[2] - 121


def round_frc(bits: int) -> int | None:
    """frC of a single-precision multiply as the bits of a double with 25 significant
    bits, halves away from zero. None if that is above the largest double."""
    sign, m, e = unpack(bits)
    extra = m.bit_length() - 25
    if extra <= 0:
        return bits
    number = (m >> extra) + (m >> extra - 1 & 1)
    if number.bit_length() + extra + e > 1024:
        return None
    return pack(sign, number, e + extra)


def round_frc_fields(bits: int) -> int:
    """The same as an operation on the bit pattern, without care for its limits."""
    if bits & INF or is_zero(bits):
        return (bits & ~0x7FFFFFF) + (bits & 0x8000000) & M64
    return round_frc(bits)


# Base and slope of the hardware's estimates. check_reference() compares the
# results with the accuracy in the manual.
FRES = (
    (0x7FF800, 0x3E1), (0x783800, 0x3A7), (0x70EA00, 0x371), (0x6A0800, 0x340),
    (0x638800, 0x313), (0x5D6200, 0x2EA), (0x579000, 0x2C4), (0x520800, 0x2A0),
    (0x4CC800, 0x27F), (0x47CA00, 0x261), (0x430800, 0x245), (0x3E8000, 0x22A),
    (0x3A2C00, 0x212), (0x360800, 0x1FB), (0x321400, 0x1E5), (0x2E4A00, 0x1D1),
    (0x2AA800, 0x1BE), (0x272C00, 0x1AC), (0x23D600, 0x19B), (0x209E00, 0x18B),
    (0x1D8800, 0x17C), (0x1A9000, 0x16E), (0x17AE00, 0x15B), (0x14F800, 0x15B),
    (0x124400, 0x143), (0x0FBE00, 0x143), (0x0D3800, 0x12D), (0x0ADE00, 0x12D),
    (0x088400, 0x11A), (0x065000, 0x11A), (0x041C00, 0x108), (0x020C00, 0x106))
FRSQRTE = (  # the first half is for even powers of two
    (0x3FFA000, 0x7A4), (0x3C29000, 0x700), (0x38AA000, 0x670), (0x3572000, 0x5F2),
    (0x3279000, 0x584), (0x2FB7000, 0x524), (0x2D26000, 0x4CC), (0x2AC0000, 0x47E),
    (0x2881000, 0x43A), (0x2665000, 0x3FA), (0x2468000, 0x3C2), (0x2287000, 0x38E),
    (0x20C1000, 0x35E), (0x1F12000, 0x332), (0x1D79000, 0x30A), (0x1BF4000, 0x2E6),
    (0x1A7E800, 0x568), (0x17CB800, 0x4F3), (0x1552800, 0x48D), (0x130C000, 0x435),
    (0x10F2000, 0x3E7), (0x0EFF000, 0x3A2), (0x0D2E000, 0x365), (0x0B7C000, 0x32E),
    (0x09E5000, 0x2FC), (0x0867000, 0x2D0), (0x06FF000, 0x2A8), (0x05AB800, 0x283),
    (0x046A000, 0x261), (0x0339800, 0x243), (0x0218800, 0x226), (0x0105800, 0x20B))
ESTIMATE_ERROR = Fraction(1, 4096)


def normalized(bits: int):
    """Power of two and 52-bit fraction of a nonzero number."""
    _, m, e = unpack(bits)
    top = m.bit_length() - 1
    return top + e, m << 52 - top & FRACTION


def reciprocal_estimate(bits: int) -> int:
    """fres of a nonzero finite number."""
    sign = bits & SIGN
    exponent, fraction = normalized(bits)
    if exponent < -128:
        return sign | 0x47EFFFFFE0000000  # largest single
    if exponent >= 126:
        return sign
    base, slope = FRES[fraction >> 47]
    place = fraction >> 37 & 0x3FF
    return sign | 1022 - exponent << 52 | base - (slope * place + 1) // 2 << 29


def root_estimate(bits: int) -> int:
    """frsqrte of a positive finite number."""
    exponent, fraction = normalized(bits)
    base, slope = FRSQRTE[(exponent & 1) * 16 + (fraction >> 48)]
    place = fraction >> 37 & 0x7FF
    return (2045 - exponent >> 1) << 52 | base - slope * place << 26


# ------------------------------------------------------------------ reference

class Reference:
    """FPU registers, CR and FPSCR. `soft` collects FPSCR bits that aren't compared.

    With `deviate` the known deviations apply; `fired` then names those that changed
    something. `mistake` puts an error into the model, to test the test."""

    mistake = ""

    def start(self, fpr, ps1, cr, fpscr, gqr, deviate=False, flips=0):
        self.fpr, self.ps1, self.cr, self.fpscr = list(fpr), list(ps1), cr, fpscr
        self.gqr = gqr
        self.cr_known, self.ctr_known, self.ctr = M32, True, 0x100
        self.soft = 0
        self.inexact = False
        self.deviate, self.fired = deviate, set()
        self.guesses, self.flips = 0, flips

    def guess(self, likely: bool) -> bool:
        """Outcome of a condition that isn't known. Bit n of `flips` turns the n-th."""
        self.guesses += 1
        return likely != bool(self.flips >> self.guesses - 1 & 1)

    # ---- FPSCR
    def raise_bits(self, bits: int):
        if bits & ~self.fpscr:
            self.fpscr |= FX
        value = (self.fpscr | bits) & ~(VX | FEX)
        if value & VX_ANY:
            value |= VX
        if value & VX and value & VE or value & ZX and value & ZE:
            value |= FEX
        self.fpscr = value

    def classify(self, bits: int, single: bool):
        """Sets FPRF for a result."""
        exponent, negative = bits >> 52 & 0x7FF, bits >> 63
        if exponent == 0x7FF:
            value = 0x11 if bits & FRACTION else 0x09 if negative else 0x05
        elif is_zero(bits):
            value = 0x12 if negative and self.mistake != "fprf" else 0x02
        elif exponent < (897 if single else 1):
            value = 0x18 if negative else 0x14
        else:
            value = 0x08 if negative else 0x04
        self.fpscr = self.fpscr & ~(0x1F << FPRF_SHIFT) | value << FPRF_SHIFT

    # ---- arithmetic. The methods return None if an enabled exception suppresses
    # the result.
    def pick(self, name: str, right: int, native: int) -> int:
        """`native` is the result with the deviation `name`."""
        if self.deviate and right != native:
            self.fired.add(name)
            return native
        return right

    def finish(self, number, single: bool, is_fused: bool = False) -> int:
        flush = bool(self.fpscr & NI) and self.mistake != "no flush"
        if single:
            result, exact, _ = to_single(number, flush)
            if self.deviate:
                result = self.single_deviations(number, result, flush, is_fused)
            if self.mistake == "truncate" and not exact and not is_inf(result):
                sign, m, e = number
                extra = max(m.bit_length() - 24, 0)
                result = to_single((sign, m >> extra, e + extra), flush)[0]
        else:
            result, exact, _ = to_double(number, flush)
        self.soft |= UNMODELLED
        if not exact:
            self.soft |= FX & ~self.fpscr
            self.inexact = True
        return result

    def single_deviations(self, number, result: int, flush: bool, is_fused: bool) -> int:
        twice, exact, _ = to_double(number, flush)
        if is_inf(twice):
            return self.pick("rounded twice", result, twice)
        if is_fused and twice & BELOW_SINGLE == 0x10000000 and not exact:
            # Not really a tie: one step towards the exact value.
            sign, m, e = unpack(twice)
            rest = exact_add(number, (1 - sign, m, e))
            if not is_zero(to_double(rest, flush)[0]):
                twice += 1 if rest[0] == sign else -1
        again = to_single(unpack(twice), flush)[0]
        return self.pick("fma rounded twice" if is_fused else "rounded twice", result, again)

    def invalid(self, bits: int) -> bool:
        """Sets exception bits. True if they suppress the result."""
        self.raise_bits(bits)
        self.soft |= FR | FI
        return bool(bits and self.fpscr & VE)

    def nan(self, operands, single: bool):
        """The result if an operand is a NaN."""
        if self.invalid(VXSNAN if any(map(is_snan, operands)) else 0):
            return None
        if self.mistake == "nan order":
            operands = operands[::-1]
        result = next(filter(is_nan, operands)) | QUIET
        return result & ~BELOW_SINGLE if single else result

    def no_result(self, bits: int):
        return None if self.invalid(bits) else DEFAULT_NAN

    def add(self, a: int, b: int, single: bool):
        if is_nan(a) or is_nan(b):
            return self.nan((a, b), single)
        if is_inf(a) or is_inf(b):
            if is_inf(a) and is_inf(b) and a != b:
                return self.no_result(VXISI)
            self.soft |= UNMODELLED
            return a if is_inf(a) else b
        return self.finish(exact_add(unpack(a), unpack(b)), single)

    def subtract(self, a: int, b: int, single: bool):
        """a + -b, but a NaN keeps its sign."""
        return self.add(a, b if is_nan(b) else b ^ SIGN, single)

    def operand_c(self, c: int, single: bool) -> int | None:
        """frC as the multiplier sees it; None: above the largest double."""
        if not single or self.mistake == "no frC rounding":
            return c
        right = c if c & INF == INF else round_frc(c)
        if self.deviate and round_frc_fields(c) != right:
            self.fired.add("frC limit")
            return round_frc_fields(c)
        return right

    def multiply(self, a: int, c: int, single: bool):
        sign = (a ^ c) & SIGN
        c = self.operand_c(c, single)
        if is_nan(a) or c is not None and is_nan(c):
            return self.nan((a, c or 0), single)
        if is_inf(a) or c is not None and is_inf(c):
            if is_zero(a) or c is not None and is_zero(c):
                return self.no_result(VXIMZ)
            self.soft |= UNMODELLED
            return INF | (a ^ c) & SIGN if c is not None else INF | sign
        if c is None:
            return self.finish((sign >> 63, unpack(a)[1], unpack(a)[2] + 1024), single)
        return self.finish(exact_multiply(unpack(a), unpack(c)), single)

    def divide(self, a: int, b: int, single: bool):
        if is_nan(a) or is_nan(b):
            return self.nan((a, b), single)
        sign = (a ^ b) & SIGN
        self.soft |= UNMODELLED
        if is_inf(a):
            if is_zero(b) and self.deviate:
                self.fired.add("infinity / 0")
                self.raise_bits(ZX)
                return None if self.fpscr & ZE else INF | sign
            return self.no_result(VXIDI) if is_inf(b) else INF | sign
        if is_inf(b):
            return sign
        if is_zero(b):
            if is_zero(a):
                return self.no_result(VXZDZ)
            self.raise_bits(ZX)
            return None if self.fpscr & ZE else INF | sign
        return self.finish(exact_divide(unpack(a), unpack(b)), single)

    def fused(self, a: int, c: int, b: int, single: bool, subtract: bool):
        """a * c + b."""
        operands = (a, b, c)
        if is_nan(a) or is_nan(b) or is_nan(c):
            if is_nan(b) and (is_inf(a) and is_zero(c) or is_zero(a) and is_inf(c)):
                raise Unspecified("infinity * 0 + NaN")
            if not (single and self.deviate) or is_nan(a) or is_nan(b) or \
                    is_nan(round_frc_fields(c)):
                return self.nan(operands, single)
        b ^= subtract << 63
        c = self.operand_c(c, single)
        if self.mistake == "unfused" and c is not None and \
                not any(x & INF == INF for x in (a, b, c)):
            product = exact_multiply(unpack(a), unpack(c))
            a, c = (to_single if single else to_double)(product, False)[0], ONE
        factor = (operands[2] >> 63, 1, 1024) if c is None else unpack(c)
        if is_inf(a) or c is not None and is_inf(c):
            infinity = INF | (a ^ (factor[0] << 63) if c is None else a ^ c) & SIGN
            bits = (VXIMZ if is_zero(a) or c is not None and is_zero(c) else
                    VXISI if is_inf(b) and b != infinity else 0)
            if bits:
                if bits == VXIMZ and not is_inf(a) and not is_inf(operands[2]):
                    bits = VXISI  # infinite only because of the "frC limit"
                return (self.nan(operands, single) if is_nan(operands[2]) else
                        self.no_result(bits))
            self.soft |= UNMODELLED
            return infinity
        if is_inf(b):
            self.soft |= UNMODELLED
            return b
        return self.finish(exact_add(exact_multiply(unpack(a), factor), unpack(b)), single, True)

    def estimate(self, b: int, root: bool):
        """fres and frsqrte. Returns (result, exception bits)."""
        self.soft |= UNMODELLED
        if is_nan(b):
            value = b | QUIET
            if not root:
                value = self.pick("fres NaN", value & ~BELOW_SINGLE, value)
            return value, VXSNAN if is_snan(b) else 0
        if is_zero(b):
            return b | INF, ZX
        if root and b & SIGN:
            return DEFAULT_NAN, VXSQRT
        if is_inf(b):
            return b & SIGN, 0
        result = root_estimate(b) if root else reciprocal_estimate(b)
        if self.mistake == "estimate" and b >> 48 & 15 == 7:
            result += 1 << (26 if root else 29)
        return result, 0

    def compare(self, field: int, a: int, b: int, ordered: bool):
        if is_nan(a) or is_nan(b):
            value = 1
            if is_snan(a) or is_snan(b):
                self.raise_bits(VXSNAN | (VXVC if ordered and not self.fpscr & VE else 0))
            elif ordered:
                self.raise_bits(VXVC)
        else:
            (sa, ma, ea), (sb, mb, eb) = (
                (x >> 63, 1, 4000) if is_inf(x) else unpack(x) for x in (a, b))
            sign, m, _ = exact_add((sa, ma, ea), (1 - sb, mb, eb))
            value = 2 if not m else 8 if sign else 4
        self.fpscr = self.fpscr & ~(15 << FPRF_SHIFT) | value << FPRF_SHIFT
        shift = 28 - 4 * field
        self.cr = self.cr & ~(15 << shift) | value << shift
        self.cr_known |= 15 << shift

    def conversion_status(self, exact: bool, grew: bool):
        """FR, FI and XX of frsp and fctiw, which do maintain them."""
        self.soft &= ~(FR | FI)
        self.fpscr &= ~(FR | FI)
        if not exact:
            self.soft &= ~XX
            self.raise_bits(XX)
            self.fpscr |= FI | (FR if grew else 0)

    def write(self, d: int, value: int | None, single: bool):
        """The result of a scalar instruction."""
        if value is not None:
            self.fpr[d] = value
            if single:
                self.ps1[d] = value
            self.classify(value, single)


# --------------------------------------------------------------- instructions
# An operation is called with the reference and the numbers of frD, frA, frB, frC.

def scalar(form: str, single: bool):
    def run(s, d, a, b, c):
        s.write(d, getattr(s, form)(s.fpr[a], s.fpr[c if form == "multiply" else b], single),
                single)
    return run


def negated(value):
    return value if value is None or is_nan(value) else value ^ SIGN


def scalar_fused(single: bool, sub: bool, negative: bool):
    def run(s, d, a, b, c):
        value = s.fused(s.fpr[a], s.fpr[c], s.fpr[b], single, sub)
        s.write(d, negated(value) if negative else value, single)
    return run


def scalar_estimate(root: bool):
    def run(s, d, a, b, c):
        value, bits = s.estimate(s.fpr[b], root)
        s.raise_bits(bits)
        if not (bits & ZX and s.fpscr & ZE or bits & VX_ANY and s.fpscr & VE):
            s.write(d, value, not root)
    return run


def frsp(s, d, a, b, c):
    value, snan = s.fpr[b], is_snan(s.fpr[b])
    if value & INF == INF:
        s.conversion_status(True, False)
        s.raise_bits(VXSNAN if snan else 0)
        if snan and s.fpscr & VE:
            return
        result = (value | QUIET) & ~BELOW_SINGLE if is_nan(value) else value
    else:
        result, exact, grew = to_single(unpack(value), bool(s.fpscr & NI))
        s.conversion_status(exact, grew)
        s.soft |= OX | UX
    s.write(d, result, True)


def fctiw(toward_zero: bool):
    def run(s, d, a, b, c):
        value, exact, grew, bits = s.fpr[b], True, False, 0
        sign = value >> 63
        if is_nan(value):
            result, bits = 0x80000000, VXCVI | (VXSNAN if is_snan(value) else 0)
        elif is_inf(value):
            result, bits = 0x7FFFFFFF + sign, VXCVI
        else:
            _, m, e = unpack(value)
            number = round_at(m, e, 0) if not toward_zero or e >= 0 else m >> -e
            delta = (number << -e) - m if e < 0 else 0
            exact, grew = delta == 0, delta > 0
            if number > 0x7FFFFFFF + sign:
                result, bits, exact = 0x7FFFFFFF + sign, VXCVI, True
            else:
                result = -number & M32 if sign else number
        s.conversion_status(exact, grew)
        if bits:
            s.raise_bits(bits)
            if s.fpscr & VE:
                return
        # The manual leaves the upper word open; this is what hardware has there.
        s.fpr[d] = 0xFFF80000 << 32 | (1 << 32 if not result and sign else 0) | result
    return run


def move(change):
    def run(s, d, a, b, c):
        s.fpr[d] = change(s.fpr[b])
    return run


def not_negative(bits: int) -> bool:
    """bits >= 0 as a number; -0 is."""
    return not is_nan(bits) and (not bits >> 63 or bits == SIGN)


def fsel(s, d, a, b, c):
    s.fpr[d] = s.fpr[c if not_negative(s.fpr[a]) else b]


def pair(lanes):
    """lanes(s, a0, a1, b0, b1, c0, c1) returns both results, and the one for FPRF if
    that isn't the first."""
    def run(s, d, a, b, c):
        f, p = s.fpr, s.ps1
        first, second, *third = lanes(s, f[a], p[a], f[b], p[b], f[c], p[c])
        if first is None or second is None:
            raise Unspecified("paired single with VE or ZE")
        s.classify(third[0] if third else first, True)
        f[d], p[d] = (second, first) if s.mistake == "lanes" else (first, second)
    run.paired = True
    return run


def pair_fused(sub: bool, negative: bool, lane_c: int | None = None):
    def lanes(s, a0, a1, b0, b1, c0, c1):
        if lane_c is not None:
            c0 = c1 = (c0, c1)[lane_c]
        results = [s.fused(a0, c0, b0, True, sub), s.fused(a1, c1, b1, True, sub)]
        return map(negated, results) if negative else results
    return pair(lanes)


def passed_on(s: Reference, bits: int) -> int:
    """The lane that ps_sum0 and ps_sum1 take from frC."""
    if is_nan(bits):
        return (bits | QUIET) & ~BELOW_SINGLE
    return bits if is_inf(bits) else s.finish(unpack(bits), True)


def ps_sum1(s, a0, a1, b0, b1, c0, c1):
    total = s.add(a0, b1, True)
    return passed_on(s, c0), total, total


def pair_estimate(root: bool):
    def lanes(s, a0, a1, b0, b1, c0, c1):
        (first, bits0), (second, bits1) = s.estimate(b0, root), s.estimate(b1, root)
        s.raise_bits(bits0 | bits1)
        return map(lambda x: passed_on(s, x), (first, second)) if root else (first, second)
    return pair(lanes)


def pair_move(change):
    def run(s, d, a, b, c):
        for bank in s.fpr, s.ps1:
            bank[d] = change(bank[b])
    run.paired = True
    return run


def merge(lane_a: int, lane_b: int):
    def run(s, d, a, b, c):
        s.fpr[d], s.ps1[d] = (s.fpr, s.ps1)[lane_a][a], (s.fpr, s.ps1)[lane_b][b]
    run.paired = True
    return run


def ps_sel(s, d, a, b, c):
    for bank in s.fpr, s.ps1:
        bank[d] = bank[c if not_negative(bank[a]) else b]


ps_sel.paired = True

A_FORM = {  # (primary opcode, 5-bit extended opcode): (name, operands, operation)
    **{(op, xo): (name + "s" * single, operands, scalar(form, single))
       for op, single in ((59, True), (63, False))
       for xo, name, operands, form in (
           (18, "fdiv", "ab", "divide"), (20, "fsub", "ab", "subtract"),
           (21, "fadd", "ab", "add"), (25, "fmul", "ac", "multiply"))},
    **{(op, xo): (name + "s" * single, "acb", scalar_fused(single, sub, negative))
       for op, single in ((59, True), (63, False))
       for xo, name, sub, negative in ((28, "fmsub", 1, 0), (29, "fmadd", 0, 0),
                                       (30, "fnmsub", 1, 1), (31, "fnmadd", 0, 1))},
    (59, 24): ("fres", "b", scalar_estimate(False)),
    (63, 26): ("frsqrte", "b", scalar_estimate(True)),
    (63, 23): ("fsel", "acb", fsel),
    (4, 10): ("ps_sum0", "acb", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.add(a0, b1, True), passed_on(s, c1)))),
    (4, 11): ("ps_sum1", "acb", pair(ps_sum1)),
    (4, 12): ("ps_muls0", "ac", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.multiply(a0, c0, True), s.multiply(a1, c0, True)))),
    (4, 13): ("ps_muls1", "ac", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.multiply(a0, c1, True), s.multiply(a1, c1, True)))),
    (4, 14): ("ps_madds0", "acb", pair_fused(0, 0, 0)),
    (4, 15): ("ps_madds1", "acb", pair_fused(0, 0, 1)),
    (4, 18): ("ps_div", "ab", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.divide(a0, b0, True), s.divide(a1, b1, True)))),
    (4, 20): ("ps_sub", "ab", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.subtract(a0, b0, True), s.subtract(a1, b1, True)))),
    (4, 21): ("ps_add", "ab", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.add(a0, b0, True), s.add(a1, b1, True)))),
    (4, 23): ("ps_sel", "acb", ps_sel),
    (4, 24): ("ps_res", "b", pair_estimate(False)),
    (4, 25): ("ps_mul", "ac", pair(lambda s, a0, a1, b0, b1, c0, c1: (
        s.multiply(a0, c0, True), s.multiply(a1, c1, True)))),
    (4, 26): ("ps_rsqrte", "b", pair_estimate(True)),
    (4, 28): ("ps_msub", "acb", pair_fused(1, 0)),
    (4, 29): ("ps_madd", "acb", pair_fused(0, 0)),
    (4, 30): ("ps_nmsub", "acb", pair_fused(1, 1)),
    (4, 31): ("ps_nmadd", "acb", pair_fused(0, 1)),
}
X_FORM = {  # (primary opcode, 10-bit extended opcode)
    (63, 12): ("frsp", "b", frsp),
    (63, 14): ("fctiw", "b", fctiw(False)),
    (63, 15): ("fctiwz", "b", fctiw(True)),
    (63, 40): ("fneg", "b", move(lambda x: x ^ SIGN)),
    (63, 72): ("fmr", "b", move(lambda x: x)),
    (63, 136): ("fnabs", "b", move(lambda x: x | SIGN)),
    (63, 264): ("fabs", "b", move(lambda x: x & ~SIGN)),
    (4, 40): ("ps_neg", "b", pair_move(lambda x: x ^ SIGN)),
    (4, 72): ("ps_mr", "b", pair_move(lambda x: x)),
    (4, 136): ("ps_nabs", "b", pair_move(lambda x: x | SIGN)),
    (4, 264): ("ps_abs", "b", pair_move(lambda x: x & ~SIGN)),
    (4, 528): ("ps_merge00", "ab", merge(0, 0)),
    (4, 560): ("ps_merge01", "ab", merge(0, 1)),
    (4, 592): ("ps_merge10", "ab", merge(1, 0)),
    (4, 624): ("ps_merge11", "ab", merge(1, 1)),
}
COMPARES = {  # (primary opcode, 10-bit extended opcode): (name, ordered, lane)
    (63, 0): ("fcmpu", False, 0), (63, 32): ("fcmpo", True, 0),
    (4, 0): ("ps_cmpu0", False, 0), (4, 32): ("ps_cmpo0", True, 0),
    (4, 64): ("ps_cmpu1", False, 1), (4, 96): ("ps_cmpo1", True, 1),
}


class Fpu:
    """One decoded FPU instruction. Without a name if it isn't known."""

    def __init__(self, word: int):
        self.word, self.name = word, ""
        op, xo = word >> 26, word >> 1 & 0x3FF
        self.d, self.a, self.b, self.c = (word >> n & 31 for n in (21, 16, 11, 6))
        self.is_compare = (op, xo) in COMPARES
        if self.is_compare:
            name, ordered, lane = COMPARES[op, xo]
            self.operands, self.paired, field = "ab", op == 4, self.d >> 2
            self.execute = lambda s: s.compare(
                field, *((s.ps1 if lane else s.fpr)[r] for r in (self.a, self.b)), ordered)
            self.name = "" if self.d & 3 or word & 1 else name
            return
        is_x = (op, xo) in X_FORM
        entry = X_FORM.get((op, xo)) or A_FORM.get((op, xo & 31))
        if not entry:
            return
        name, self.operands, operation = entry
        self.paired = hasattr(operation, "paired")
        numbers = self.d, self.a, self.b, self.c

        def execute(s):
            operation(s, *numbers)
            if word & 1:  # CR1 = FX FEX VX OX
                s.cr = s.cr & ~(15 << 24) | s.fpscr >> 28 << 24
                s.cr_known = s.cr_known & ~(15 << 24) | (~s.soft >> 28 & 15) << 24
        self.execute = execute
        # Reserved fields have to be zero.
        if not any(getattr(self, r) for r in ("ab" if is_x else "abc") if r not in self.operands):
            self.name = name

    def same_operands(self) -> bool:
        return len({getattr(self, r) for r in self.operands}) < len(self.operands)


def load_single(bits: int) -> int:
    """What lfs leaves in the register."""
    sign, exponent, fraction = bits >> 31, bits >> 23 & 0xFF, bits & 0x7FFFFF
    if exponent == 255:
        return sign << 63 | INF | fraction << 29
    return pack(sign, fraction | (1 << 23 if exponent else 0), max(exponent, 1) - 150)


def store_single(bits: int) -> int:
    """What stfs writes: the bits are cut off, not rounded."""
    exponent = bits >> 52 & 0x7FF
    if 874 <= exponent <= 896:
        return bits >> 63 << 31 | (bits & FRACTION | 1 << 52) >> 926 - exponent
    return bits >> 62 << 30 | bits >> 29 & 0x3FFFFFFF


class Psq:
    """A paired-single load or store with any format."""
    operands, paired, same_operands = "d", True, lambda self: False
    FORMATS = {4: (8, False), 5: (16, False), 6: (8, True), 7: (16, True)}  # bits, signed

    def __init__(self, word: int):
        self.word, op = word, word >> 26
        self.d, self.a, self.b = (word >> n & 31 for n in (21, 16, 11))
        self.indexed = op == 4
        if self.indexed:
            self.store, update, self.one, self.gqr = (word >> 1 & 1, word >> 6 & 1, word >> 10 & 1,
                                                      word >> 7 & 7)
        else:
            self.store, update, self.one, self.gqr = (int(op >= 60), op & 1, word >> 15 & 1,
                                                      word >> 12 & 7)
        self.offset = (word & 0xFFF ^ 0x800) - 0x800
        self.name = ("psq_st" if self.store else "psq_l") + "u" * update + "x" * self.indexed

    def address(self, gpr) -> int:
        return (gpr[self.a] if self.a else 0) + (gpr[self.b] if self.indexed else self.offset) & M32

    def format(self, gqr):
        value = gqr[self.gqr] >> (0 if self.store else 16)
        return value & 7, ((value >> 8 & 0x3F) ^ 0x20) - 0x20

    def width(self, gqr) -> int:
        return self.FORMATS.get(self.format(gqr)[0], (32,))[0] // 8

    def execute_with(self, s: Reference, data: list[int]):
        """data: the raw values that were loaded, or that the native code stored."""
        kind, scale = self.format(s.gqr)
        if not self.store:
            first, second = (*(self.dequantize(x, kind, scale) for x in data), ONE)[:2]
            s.fpr[self.d], s.ps1[self.d] = first, second
            return
        for lane, native in zip((s.fpr, s.ps1), data):
            expected = self.quantize(s, lane[self.d], kind, scale)
            if native != expected:
                raise Lost(f"stores {native:X}, expected {expected:X}")

    def dequantize(self, raw: int, kind: int, scale: int) -> int:
        if kind == 0:
            return load_single(raw)
        bits, signed = self.FORMATS[kind]
        negative = signed and raw >> bits - 1
        return pack(int(negative), (1 << bits) - raw if negative else raw, -scale)

    def quantize(self, s: Reference, value: int, kind: int, scale: int) -> int:
        if kind == 0:  # denormals become zero
            return store_single(value) if value >> 52 & 0x7FF > 896 else value >> 63 << 31
        if is_nan(value):
            raise Unspecified("NaN in an integer format")
        bits, signed = self.FORMATS[kind]
        low, high = (-(1 << bits - 1), (1 << bits - 1) - 1) if signed else (0, (1 << bits) - 1)
        high -= s.mistake == "psq limit"

        def convert(x):
            if is_inf(x):
                return low if x >> 63 else high
            sign, m, e = unpack(x)
            e += scale
            number = m << min(e, 64) if e >= 0 else m >> -e
            return min(max(-number if sign else number, low), high)
        result = convert(value)
        if s.deviate and not is_inf(value):
            result = s.pick("psq rounds first", result,
                            convert(to_single(unpack(value), bool(s.fpscr & NI), "after")[0]))
        return result & (1 << bits) - 1


# --------------------------------------------- everything else that the code has

INTEGER, MEMORY, BRANCH, CR_LOGIC, ARITHMETIC, QUANTIZED, UNKNOWN = range(7)
OP31_PLAIN = {0, 8, 10, 11, 19, 24, 26, 28, 32, 40, 60, 75, 104, 124, 136, 138, 144, 200, 202,
              232, 234, 235, 266, 284, 316, 339, 412, 444, 459, 467, 476, 491, 536, 598, 792, 824,
              922, 954}
OP31_MEMORY = {20, 23, 55, 87, 119, 150, 151, 183, 215, 247, 279, 311, 343, 375, 407, 439, 533, 534,
               535, 567, 597, 599, 631, 661, 662, 663, 695, 725, 727, 759, 790, 918, 983}
CR_OPERATIONS = {
    257: lambda x, y: x & y, 449: lambda x, y: x | y, 193: lambda x, y: x ^ y,
    225: lambda x, y: 1 - (x & y), 33: lambda x, y: 1 - (x | y), 289: lambda x, y: 1 - (x ^ y),
    129: lambda x, y: x & 1 - y, 417: lambda x, y: x | 1 - y}


def classify_word(word: int, cia: int):
    """Returns (kind, detail). INTEGER: (CR bits that change, CTR changes)."""
    op, xo = word >> 26, word >> 1 & 0x3FF
    cr0 = 0xF0000000 if word & 1 else 0
    if op in (56, 57, 60, 61) or op == 4 and xo & 31 in (6, 7):
        return QUANTIZED, Psq(word)
    if op in (4, 59, 63):
        instruction = Fpu(word)
        return (ARITHMETIC, instruction) if instruction.name else (UNKNOWN, None)
    if 32 <= op <= 55 or op == 31 and xo in OP31_MEMORY:
        return MEMORY, None
    if op in (7, 8, 12, 14, 15, 24, 25, 26, 27) or op == 19 and xo == 150:
        return INTEGER, (0, False)
    if op in (13, 28, 29):
        return INTEGER, (0xF0000000, False)
    if op in (20, 21, 23):
        return INTEGER, (cr0, False)
    if op in (10, 11) or op == 31 and xo in (0, 32):
        return INTEGER, (0xF0000000 >> (word >> 23 & 7) * 4, False)
    if op == 31 and xo in OP31_PLAIN:
        if xo == 144:
            return INTEGER, (M32, False)
        return INTEGER, (cr0, xo == 467 and word >> 11 & 0x3FF == 9 << 5)
    if op == 18:
        target = (word & 0x03FFFFFC ^ 0x02000000) - 0x02000000
        return BRANCH, (20, 0, target + (0 if word & 2 else cia) & M32)
    if op == 16:
        target = (word & 0xFFFC ^ 0x8000) - 0x8000
        return BRANCH, (word >> 21 & 31, word >> 16 & 31, target + (0 if word & 2 else cia) & M32)
    if op == 19 and xo in (16, 528):
        return BRANCH, (word >> 21 & 31, word >> 16 & 31, None)
    if op == 19 and xo in CR_OPERATIONS:
        return CR_LOGIC, (xo, *(31 - (word >> n & 31) for n in (21, 16, 11)))
    return UNKNOWN, None


def cr_logic(s: Reference, detail):
    xo, d, a, b = detail
    value = CR_OPERATIONS[xo](s.cr >> a & 1, s.cr >> b & 1)
    known = s.cr_known >> a & s.cr_known >> b & 1 or a == b and xo in (193, 289)
    s.cr = s.cr & ~(1 << d) | value << d
    s.cr_known = s.cr_known & ~(1 << d) | known << d


# -------------------------------------------------------------- native side

TYPES = dict(CPUState._fields_)
CHUNK = C.PYFUNCTYPE(None, C.c_void_p)
SNAPSHOT = struct.Struct("<64Q6I")  # fpr, ps1, pc, lr, ctr, cr, xer, fpscr
SNAPSHOT_AT = CPUState.fpr.offset
assert CPUState.fpscr.offset + 4 - SNAPSHOT_AT == SNAPSHOT.size


def host_flush(on: bool) -> bool:
    """Makes the host flush denormal results, like the emulator does while NI is set.
    Operands stay as they are. Returns False if this host can't."""
    if sys.platform != "win32":
        return not on
    mask, flush_results, current = 0x03000000, 0x03000000, C.c_uint()
    control = C.cdll.ucrtbase._controlfp_s
    control(C.byref(current), flush_results if on else 0, mask)
    control(C.byref(current), 0, 0)
    return current.value & mask == (flush_results if on else 0)


class Native:
    """Runs native code and records the registers at each memory access."""

    def __init__(self, library: str, seed):
        self.machine = Machine(library, seed)
        self.state = self.machine.state
        self.pointer = C.addressof(self.state)
        self.log, self.feed = [], []
        self.callbacks = (TYPES["external_read"](self.on_read),
                          TYPES["external_write"](self.on_write))
        self.state.external_read, self.state.external_write = self.callbacks
        self.state.ram_size = 8
        self.noise = random.Random(f"{seed}:noise")

    def snapshot(self) -> bytes:
        return C.string_at(self.pointer + SNAPSHOT_AT, SNAPSHOT.size)

    def on_read(self, _cpu, ea, size):
        value = self.feed.pop(0) if self.feed else self.noise.getrandbits(8 * size) & ~3
        if len(self.log) < 4:
            self.log.append((0, ea, size, value, self.snapshot()))
        return value

    def on_write(self, _cpu, ea, value, size):
        if len(self.log) < 4:
            self.log.append((1, ea, size, value & (1 << 8 * size) - 1, self.snapshot()))


class Code:
    """One linked REL with its native functions."""

    def __init__(self, native: Native, linked: Linked, overlay):
        self.native = native
        self.text, self.count = linked.text, linked.text_size // 4
        self.words = struct.unpack_from(f">{self.count}I", native.machine.ram,
                                        linked.text - RAM_BASE)
        self.kinds = [classify_word(w, self.text + i * 4) for i, w in enumerate(self.words)]
        chunks = overlay.chunks[:overlay.num_chunks]
        self.starts = [chunk.start // 4 for chunk in chunks]
        self.boundaries = {*self.starts[1:], self.count}
        section_table, self.functions = native.machine.bind_overlay(overlay)
        # The runtime's table: distance from the linked address, then the sections.
        for i, address in enumerate(linked.sections):
            section_table[i] = address
        section_table[0] = linked.text - overlay.linked_text & M32

    def execute(self, index: int, inputs, feed=()):
        native, state = self.native, self.native.state
        native.log.clear()
        native.feed[:] = feed
        (state.fpr[:], state.ps1[:], state.cr, state.fpscr, state.gqr[:],
         state.gpr[:]) = inputs
        state.xer, state.lr, state.ctr, state.msr = 0, RETURN_SENTINEL, 0x100, MSR
        state.exception = state.program_exception = state.srr0 = 0
        state.downcount = -(1 << 40)  # no cycles left: return at the first backward branch
        state.pc = self.text + index * 4
        self.functions[bisect_right(self.starts, index) - 1](native.pointer)
        self.final = native.snapshot()
        self.final_pc, self.exception = state.pc, state.exception

    def follow(self, s: Reference, index: int, gpr, first=None) -> bytes:
        """Runs the reference from `index` to the point where the native registers were
        recorded, and returns that record. `first` replaces the first instruction."""
        log, position, kinds = self.native.log, 0, self.kinds
        kind, detail = kinds[index]
        if kind == QUANTIZED:
            width, ea = detail.width(s.gqr), detail.address(gpr)
            wanted = [(detail.store, ea + width * i & M32, width)
                      for i in range(1 if detail.one else 2)]
            position = len(wanted)
            if [entry[:3] for entry in log[:position]] != wanted:
                raise Lost(f"accesses {[entry[:3] for entry in log[:position]]}, "
                           f"expected {wanted}")
            detail.execute_with(s, [entry[3] for entry in log[:position]])
        else:
            (first or detail).execute(s)
        quiet = len(log) == position  # no access after the instruction
        record = self.final if quiet else log[position][4]
        jumped = False
        for _ in range(400):
            if not jumped:
                index += 1
                if index in self.boundaries:
                    if quiet and self.final_pc == self.text + index * 4:
                        return record
                    raise Lost(f"gets to the end of the chunk, native pc {self.final_pc:08X}")
            jumped = False
            kind, detail = kinds[index]
            if kind == ARITHMETIC:
                detail.execute(s)
            elif kind in (MEMORY, QUANTIZED):
                if not quiet or self.exception:  # exception: a misaligned address
                    return record
                raise Lost(f"the memory access at +{index * 4:X} is missing, "
                           f"native pc {self.final_pc:08X}")
            elif kind == INTEGER:
                s.cr_known &= ~detail[0]
                s.ctr_known = s.ctr_known and not detail[1]
            elif kind == CR_LOGIC:
                cr_logic(s, detail)
            elif kind == UNKNOWN:
                raise Unspecified("another instruction in the way")
            elif self.taken(s, *detail[:2], record):
                target = detail[2]
                if quiet and (target is None or self.final_pc == target and not self.exception):
                    return record
                if target is None:
                    raise Lost("an unexpected memory access before a blr or bctr")
                index, jumped = target - self.text >> 2, True
                if not 0 <= index < self.count:
                    raise Lost(f"leaves the REL for {target:08X}, native pc {self.final_pc:08X}")
        raise Lost("too many instructions")

    @staticmethod
    def taken(s: Reference, bo: int, bi: int, record: bytes) -> bool:
        if not bo & 4:
            s.ctr -= 1
            if (s.ctr != 0 if s.ctr_known else s.guess(True)) == bool(bo & 2):
                return False
        if bo & 16:
            return True
        if not s.cr_known >> 31 - bi & 1:  # probably still the same in the record
            return s.guess(struct.unpack_from("<I", record, 64 * 8 + 12)[0] >> 31 - bi & 1 ==
                           bo >> 3 & 1)
        return s.cr >> 31 - bi & 1 == bo >> 3 & 1


def difference(s: Reference, record: bytes) -> str:
    values = SNAPSHOT.unpack(record)
    found = []
    for name, ours, at in (("f", s.fpr, 0), ("ps1_", s.ps1, 32)):
        theirs = values[at:at + 32]
        if tuple(ours) != theirs:
            found += [f"{name}{r} expected {x:016X}, native {y:016X}"
                      for r, (x, y) in enumerate(zip(ours, theirs)) if x != y]
    cr, fpscr = values[67], values[69]
    if (s.cr ^ cr) & s.cr_known:
        found.append(f"cr expected {s.cr:08X} (mask {s.cr_known:08X}), native {cr:08X}")
    if (s.fpscr ^ fpscr) & ~s.soft:
        found.append(f"fpscr expected {s.fpscr:08X} (mask {~s.soft & M32:08X}), "
                     f"native {fpscr:08X}")
    return "; ".join(found)


# ------------------------------------------------------------ operand values

def double(number: float) -> int:
    return struct.unpack("<Q", struct.pack("<d", number))[0]


EDGES = [
    0, INF, ONE, *map(double, (0.5, 1.5, 2.5, 3.0, 10.0)),
    0x7FF8000000000000, 0x7FFC123440000000, 0x7FF4000000000000, 0x7FF0000020000000,  # single NaNs
    0x7FF8000000000001, 0x7FF0000000000001, 0x7FFFFFFFFFFFFFFF,  # NaNs with more bits
    0x3FF0000020000000, 0x3FEFFFFFE0000000,  # neighbours of 1 as single
    0x3FD5555560000000, 0x3FD5555555555555,  # 1/3
    0x3FF0000010000000, 0x3FF0000030000000, 0x3FF0000010000001, 0x3FF000000FFFFFFF,  # ties
    0x3FF0000008000000, 0x3FF0000007FFFFFF, 0x3FF0000018000000, 0x3FFFFFFFFFFFFFFF,  # for frC
    0x47EFFFFFE0000000, 0x47EFFFFFF0000000, 0x47EFFFFFEFFFFFFF, 0x47F0000000000000,  # 2**128
    0x7FEFFFFFFFFFFFFF, 0x7FEFFFFFF8000000, 0x7FE0000000000000,  # largest double
    0x3810000000000000, 0x380FFFFFF0000000, 0x380FFFFFE0000000, 0x380FFFFFFFFFFFFF,  # 2**-126
    0x36A0000000000000, 0x3690000000000000, 0x3690000000000001, 0x36B8000000000000,  # 2**-149
    0x3700000000000000, 0x3800000020000000,
    0x0010000000000000, 0x000FFFFFFFFFFFFF, 0x0000000000000001, 0x0008000010000000,  # 2**-1022
    0x0000000012345678, 0x1FF0000000000000, 0x1E60000020000000,
    0x41DFFFFFFFC00000, 0x41DFFFFFFFE00000, 0x41E0000000000000, 0x41E0000000100000,  # 2**31
    0x41E0000000200000, 0x4330000000000001, 0x40DFFFC000000000,
    0x37E0000000000000, 0x37F0000000000000, 0x47D0000000000000, 0x47CFFFFFE0000000]  # fres
EDGES = sorted({*EDGES, *(x | SIGN for x in EDGES)})


def random_single(rng, low: int = -12, high: int = 13) -> int:
    """24 significant bits and an exponent in a range."""
    bits = rng.getrandbits(24)
    return bits >> 23 << 63 | 1023 + rng.randrange(low, high) << 52 | (bits & 0x7FFFFF) << 29


def random_double(rng) -> int:
    kind = rng.random()
    if kind < 0.4:
        return random_single(rng)
    if kind < 0.6:
        return random_single(rng, -149, 128)
    if kind < 0.8:
        return random_single(rng) | rng.getrandbits(29)
    if kind < 0.9:
        return rng.getrandbits(64)
    return rng.choice(EDGES)


def related(rng, count: int) -> tuple[int, ...]:
    """Operands that give ties and near-ties, cancellation or results at the limits."""
    sign, kind = rng.getrandbits(1) << 63, rng.randrange(6)
    if kind == 0:  # a product with 25 bits, the last one set, and a tiny addend
        x, y = rng.randrange(5793, 8192, 2), rng.randrange(2897, 4096, 2)
        tiny = rng.choice((0, random_single(rng, -100, -60), random_single(rng, -149, -110)))
        values = [pack(0, x, rng.choice((0, 0, -20, -140)) - 12) | sign, pack(0, y, -12), tiny]
    elif kind == 1:  # a sum that is a tie, or almost one
        rest = rng.choice((0x10000000, 0xFFFFFFF, 0x10000001))
        values = [random_single(rng, 0, 1) | rest, random_single(rng, -70, -52),
                  random_single(rng, -70, -52)]
    elif kind == 2:  # cancellation
        x = random_single(rng)
        values = [x, x ^ SIGN ^ rng.getrandbits(3) << 29, x ^ rng.getrandbits(2) << 63 & M64]
    elif kind == 3:  # around the smallest singles
        values = [random_single(rng, -80, -60), random_single(rng, -80, -60),
                  random_single(rng, -152, -120)]
    elif kind == 4:  # around the largest single
        values = [random_single(rng, 60, 66), random_single(rng, 60, 66),
                  random_single(rng, 124, 128)]
    else:  # just below the smallest normal single
        bits = 0x380FFFFFE0000000 + rng.randrange(1 << 29)
        values = [bits & ~rng.choice((0, 0xFFFFFFF)) | sign, ONE,
                  rng.choice((0, 0, pack(0, 1, -200)))]
    if rng.random() < 0.2:
        rng.shuffle(values)
    return tuple(values[:count])


def operand_deck(seed: str, count: int, size: int) -> list[tuple[int, ...]]:
    """Operand sets for a form with `count` operands."""
    rng = random.Random(f"{seed}:{count}")
    if count == 1:
        deck = [(x,) for x in EDGES]
        # Both ends and the middle of every piece of the estimate tables.
        deck += [(exponent << 52 | piece << 47 | x,) for exponent in (1023, 1024)
                 for piece in range(32)
                 for x in (0, 1 << 37, 0x1FF << 37, 0x200 << 37, 0x3FF << 37, (1 << 47) - 1)]
    elif count == 2:
        deck = [(x, y) for x in EDGES for y in EDGES]
    else:
        deck = [tuple(rng.choice(EDGES) for _ in range(count)) for _ in range(size // 2)]
    deck += [related(rng, count) if rng.random() < 0.5 else
             tuple(random_double(rng) for _ in range(count))
             for _ in range(max(size - len(deck), size // 3))]
    rng.shuffle(deck)
    return deck


SINGLES = {"fadds", "fsubs", "fmuls", "fdivs", "fmadds", "fmsubs", "fnmadds", "fnmsubs"}
DOUBLES = {"fadd", "fsub", "fmul", "fdiv", "fmadd", "fmsub", "fnmadd", "fnmsub"}
PAIR_FUSED = {"ps_madd", "ps_msub", "ps_nmadd", "ps_nmsub", "ps_madds0", "ps_madds1"}
PAIRS = PAIR_FUSED | {"ps_add", "ps_sub", "ps_mul", "ps_div", "ps_muls0", "ps_muls1", "ps_sum0",
                      "ps_sum1"}
FUSED = PAIR_FUSED | {name for name in SINGLES | DOUBLES if name[-4:].strip("s") in ("madd", "msub")
                      or "madd" in name or "msub" in name}
MISTAKES = {  # mistake in the model: forms that have to show it
    "truncate": SINGLES | PAIRS,
    "no flush": SINGLES | PAIRS,
    "no frC rounding": (SINGLES & FUSED) | PAIR_FUSED | {"fmuls", "ps_mul", "ps_muls0", "ps_muls1"},
    "unfused": FUSED,
    "nan order": SINGLES | DOUBLES | PAIRS - {"ps_sum0", "ps_sum1"},
    "fprf": SINGLES | DOUBLES | {"frsp"},
    "lanes": PAIRS,
    "estimate": {"fres", "frsqrte"},
}


# ------------------------------------------------------------- running a file

class Runner:
    def __init__(self, native: Native, code: Code, rng, name: str, details: int):
        self.native, self.code, self.rng, self.name = native, code, rng, name
        self.reference = Reference()
        self.stats, self.errors, self.details = Counter(), [], details
        self.deviations, self.decks_made = defaultdict(list), {}
        self.pool = [random_single(rng) for _ in range(512)]
        self.addresses = [rng.randrange(0x80800000, 0x81000000, 32) for _ in range(128)]

    def inputs(self, fpscr: int, gqr=(0,) * 8):
        """fpr, ps1, cr, fpscr, gqr and gpr: ordinary values."""
        rng = self.rng
        at, base = rng.randrange(448), rng.randrange(96)
        return (self.pool[at:at + 32], self.pool[at + 32:at + 64], rng.getrandbits(32), fpscr,
                gqr, self.addresses[base:base + 32])

    def outcome(self, index: int, inputs, deviate: bool, first=None) -> str:
        """Difference between the last execution and the reference."""
        s, result, deepest = self.reference, "", 0
        for flips in range(256):
            s.start(*inputs[:5], deviate, flips)
            try:
                found = difference(s, self.code.follow(s, index, inputs[5], first))
            except Lost as error:
                found = str(error)
            if not found:
                return ""
            result = result or found
            deepest = max(deepest, s.guesses)  # other paths can have fewer
            if flips + 1 >= 1 << deepest:
                break
        return result

    def describe(self, index: int, inputs, found: str) -> str:
        instruction = self.code.kinds[index][1]
        registers = []
        if isinstance(instruction, Psq):
            registers.append(f"GQR{instruction.gqr} {inputs[4][instruction.gqr]:08X}")
            if not instruction.store:
                loads = self.native.log[:2 - instruction.one]
                registers.append("loaded " + " ".join(f"{entry[3]:X}" for entry in loads))
        if not isinstance(instruction, Psq) or instruction.store:
            for letter in instruction.operands:
                r = getattr(instruction, letter)
                registers.append(f"f{r} {inputs[0][r]:016X}" +
                                 (f"/{inputs[1][r]:016X}" if instruction.paired else ""))
        return (f"{self.name} +{index * 4:X} {self.code.words[index]:08X} {instruction.name}, "
                f"fpscr {inputs[3]:08X}, {', '.join(registers)}: {found}")

    def check(self, index: int, inputs, feed=()) -> bool | None:
        """One execution. None if the reference couldn't follow it."""
        stats, s = self.stats, self.reference
        self.code.execute(index, inputs, feed)
        stats["runs"] += 1
        try:
            found = self.outcome(index, inputs, False)
            stats["inexact"] += s.inexact
            if found and not self.outcome(index, inputs, True) and s.fired:
                for name in s.fired:
                    stats[f"deviation {name}"] += 1
                    examples = self.deviations[name]
                    if len(s.fired) == 1 and (len(examples) < 2 or len(found) < examples[-1][0]):
                        # Keep the two with the fewest registers involved.
                        examples.append((len(found), self.describe(index, inputs, found)))
                        examples.sort()
                        del examples[2:]
                found = ""
        except Unspecified as reason:
            stats[f"unspecified {reason}"] += 1
            return None
        stats["compared"] += 1
        if found:
            stats["mismatches"] += 1
            if stats["mismatches"] <= self.details:
                self.errors.append(self.describe(index, inputs, found))
        return not found

    @staticmethod
    def set_operands(inputs, instruction, first, second):
        for letter, x, y in zip(instruction.operands, first, second):
            r = getattr(instruction, letter)
            inputs[0][r], inputs[1][r] = x, y

    def deck(self, seed: str, count: int, size: int, keep=None):
        key = seed, count, size
        if key not in self.decks_made:
            deck = operand_deck(seed, count, size)
            self.decks_made[key] = [x for x in deck if keep(x)] if keep else deck
        return self.decks_made[key]

    # ---- the three parts
    def decks(self, jobs, flush: bool):
        """jobs: (instruction index, number of operand sets, the first one, deck size)."""
        for index, amount, start, size in jobs:
            instruction = self.code.kinds[index][1]
            reached = False
            if isinstance(instruction, Psq):
                for number in range(start, start + amount):
                    self.quantized(index, instruction, number, flush)
                reached = True  # only a NaN can't be compared, and the sweep has none
            else:
                deck = self.deck("values", len(instruction.operands), size)
                for number in range(start, start + amount):
                    inputs = self.inputs(self.status(flush, instruction.paired))
                    self.set_operands(inputs, instruction, deck[number % len(deck)],
                                      deck[(number * 7 + 3) % len(deck)])
                    reached |= self.check(index, inputs) is not None
            self.stats[f"form {instruction.name} sets"] += amount
            if not reached:
                self.errors.append(f"+{index * 4:X} {instruction.word:08X} {instruction.name}: "
                                   "no run could be compared")

    def status(self, flush: bool, paired: bool) -> int:
        """FPSCR: half of the time only NI, else with earlier exceptions and results, and
        sometimes VE and ZE."""
        rng = self.rng
        value, kind = NI if flush else 0, rng.randrange(8)
        if kind < 4:
            return value
        value |= rng.getrandbits(32) & (ZX | XX | VXSNAN | VXISI | VXCVI | VXVC | FR | FI | 0x1F000)
        if kind == 7 and not paired:
            value |= rng.choice((VE, ZE, VE | ZE))
        if value & VX_ANY:
            value |= VX | FX
        if value & VX and value & VE or value & ZX and value & ZE:
            value |= FEX
        return value

    def quantized(self, index: int, instruction: Psq, number: int, flush: bool):
        """`number` walks through the formats and scales."""
        rng = self.rng
        kind, scale = (0, 0) if number % 9 == 8 else (4 + number % 4, number // 4 & 63)
        other = rng.getrandbits(6) << 8 | rng.choice((0, 4, 5, 6, 7))
        gqr = [other << 16 | other] * 8
        mine = scale << 8 | kind
        gqr[instruction.gqr] = other << 16 | mine if instruction.store else mine << 16 | other
        inputs = self.inputs(NI if flush else 0, tuple(gqr))
        feed = []
        if instruction.store:
            signed = (scale ^ 32) - 32
            for bank in inputs[:2]:
                choice = rng.random()
                if choice < 0.3:
                    value = rng.choice(EDGES)
                elif choice < 0.5:  # at the limits of a format
                    limit = rng.choice((127, 128, 255, 256, 32767, 32768, 65535, 65536)) * 4
                    value = pack(rng.getrandbits(1), limit + rng.randrange(-5, 6), -2 - signed)
                else:
                    value = random_single(rng, -2 - signed, 18 - signed)
                    if choice < 0.6:
                        value |= rng.getrandbits(29)
                bank[instruction.d] = value
        else:
            bits = 8 * instruction.width(gqr)
            limits = [0, 1, (1 << bits) - 1, 1 << bits - 1, (1 << bits - 1) - 1]
            if kind == 0:
                limits += [0x7F800001, 0xFFC12345, 0x00000001, 0x807FFFFF, 0x7F800000]
            feed = [rng.choice(limits) if rng.random() < 0.3 else rng.getrandbits(bits)
                    for _ in range(2)]
        return self.check(index, inputs, feed)

    def sweep(self, flush: bool, reached: bytearray):
        """Every FPU instruction at its own address, with ordinary values."""
        for index, (kind, _) in enumerate(self.code.kinds):
            if kind in (ARITHMETIC, QUANTIZED):
                for _ in range(4):  # another CR can lead to a path that can be followed
                    if self.check(index, self.inputs(NI if flush else 0)) is not None:
                        reached[index] = 1
                        break

    def damage(self, jobs, flush: bool):
        """jobs: (instruction index, whether other FPU instructions hide it, deck size)."""
        for index, hidden, size in jobs:
            instruction = self.code.kinds[index][1]
            if isinstance(instruction, Psq):
                self.psq_damage(index, instruction, flush)
            else:
                self.fpu_damage(index, instruction, hidden, size, flush)

    def count_damage(self, kind: str, index: int, caught, hidden=False):
        if hidden and not caught:
            # The instructions before the next memory access overwrite the effect.
            self.stats[f"hidden {self.code.kinds[index][1].name}, {kind}"] += 1
            return
        self.stats[f"damage {kind}"] += 1
        self.stats["caught"] += bool(caught)
        if not caught:
            instruction = self.code.kinds[index][1]
            self.errors.append(f"damage not noticed: {kind} at +{index * 4:X} "
                               f"{instruction.word:08X} {instruction.name}")

    def notices(self, index: int, inputs, first=None, mistake: str = "") -> bool:
        """The last execution against a wrong reference. The difference must not look like
        a known deviation either."""
        self.reference.mistake = mistake
        try:
            return bool(self.outcome(index, inputs, False, first) and
                        self.outcome(index, inputs, True, first))
        except Unspecified:
            return False
        finally:
            self.reference.mistake = ""

    def fpu_damage(self, index: int, instruction: Fpu, hidden: bool, size: int, flush: bool):
        rng, code, s = self.rng, self.code, self.reference
        count = len(instruction.operands)

        def noticed(deck, **wrong) -> bool:
            for number, values in enumerate(deck):
                inputs = self.inputs(NI if flush else 0)
                self.set_operands(inputs, instruction, values,
                                  deck[(number * 7 + 3) % len(deck)])
                code.execute(index, inputs)
                if self.notices(index, inputs, **wrong):
                    return True
            return False

        ordinary = [tuple(random_single(rng) for _ in range(count)) for _ in range(40)]
        # Another register, or another operation.
        for letter, bit in zip("dabc", (23 if instruction.is_compare else 21, 16, 11, 6)):
            other = Fpu(instruction.word ^ 1 << bit)
            if (letter == "d" or letter in instruction.operands) and other.name:
                self.count_damage("register field", index, noticed(ordinary, first=other))
        mixed = self.deck("mixed", count, 2000)
        for bit in (1, 2, 3, 4, 28):
            other = Fpu(instruction.word ^ 1 << bit)
            if other.name and other.name != instruction.name:
                self.count_damage("operation", index, noticed(mixed, first=other))
        # A flipped bit in frD, in its second lane, in CR and in FPSCR.
        places = [(SNAPSHOT.size - 12, lambda: s.cr_known), (SNAPSHOT.size - 4, lambda: ~s.soft)]
        if not instruction.is_compare:
            places += [(instruction.d * 8 + 4 * half + lane, lambda: M32)
                       for half in (0, 1) for lane in (0, 256)]
        for place, mask in places:
            inputs = self.inputs(NI if flush else 0)
            code.execute(index, inputs)
            s.start(*inputs[:5])
            try:
                record = bytearray(code.follow(s, index, inputs[5]))
            except Unspecified:
                continue
            bit = rng.choice([n for n in range(32) if mask() >> n & 1])
            record[place + bit // 8] ^= 1 << bit % 8
            self.count_damage("result bit", index, difference(s, bytes(record)))
        # A typical mistake in the reference.
        for mistake, forms in MISTAKES.items():
            if instruction.same_operands() and mistake not in ("lanes", "fprf"):
                continue  # for example x - x doesn't show much
            if instruction.name in forms and (mistake != "no flush" or flush):
                deck = (self.deck("mistakes", count, size) if mistake == "nan order" else
                        self.deck("numbers", count, size, lambda x: not any(map(is_nan, x))))
                self.count_damage(f"model ({mistake})", index, noticed(deck, mistake=mistake),
                                  hidden)

    def psq_damage(self, index: int, instruction: Psq, flush: bool):
        """The reference gets another scale, another type or a wrong limit."""
        def noticed(change=0, **wrong) -> bool:
            for kind in (7, 6, 5, 4) * 20:
                half = 2 << 8 | kind
                inputs = self.inputs(NI if flush else 0, (half << 16 | half,) * 8)
                inputs[0][instruction.d] = pack(0, self.rng.choice((5, 1 << 20)), -3)
                self.code.execute(index, inputs, [0x80, 0x90])
                inputs = *inputs[:4], (half << 16 | half ^ (change << 16 | change),) * 8, inputs[5]
                if self.notices(index, inputs, **wrong):
                    return True
            return False
        self.count_damage("psq scale", index, noticed(0x0100))
        self.count_damage("psq type", index, noticed(2))
        if instruction.store:
            self.count_damage("model (psq limit)", index, noticed(mistake="psq limit"))


# ------------------------------------------------------------------- workers

NATIVE: Native | None = None


def start_worker(library: str, seed) -> None:
    global NATIVE
    NATIVE = Native(library, seed)


def library_files(library: str):
    """Names of the overlays, and of the patched overlays and code with a fixed address."""
    dll, _, overlays = open_library(library)
    patched, fixed = read_patches(dll)
    return [o.name.decode() for o in overlays.values()], [*patched, *fixed]


def find_overlay(machine: Machine, name: str, data: bytes):
    """(overlay, address for the REL). Patched parts of main.dol have a fixed address."""
    count, info = struct.unpack_from(">2I", data, 0x0C)
    if name in machine.fixed:
        overlay, address = machine.fixed[name]
        text, = struct.unpack_from(">I", data, info + 8)
        return overlay, address - (text & ~1)
    if name in machine.patched:
        return machine.patched[name][0], 0x80500000
    signature = tuple(struct.unpack_from(">I", data, info + i * 8 + 4)[0] for i in range(count))
    return machine.overlays[signature], 0x80500000


FPU_COST = 10


def scan(path: str) -> list[tuple[int, int, int]]:
    """Best address of each distinct FPU word in a file: (word, index, cost). The cost
    grows with the number of instructions up to the next memory access."""
    data = Path(path).read_bytes()
    count, info = struct.unpack_from(">2I", data, 0x0C)
    best: dict[int, tuple[int, int]] = {}
    known: dict[int, int] = {}
    for i in range(count):
        offset, size = struct.unpack_from(">2I", data, info + i * 8)
        if not offset & 1 or not size:
            continue
        words = struct.unpack_from(f">{size // 4}I", data, offset & ~1)
        cost = 1000
        for index in range(len(words) - 1, -1, -1):
            word = words[index]
            if word not in known:
                known[word] = classify_word(word, 0)[0]
            kind = known[word]
            if kind in (ARITHMETIC, QUANTIZED) and (word not in best or cost < best[word][1]):
                best[word] = index, cost
            cost = (0 if kind in (MEMORY, QUANTIZED) else 1000 if kind == UNKNOWN else
                    min(cost + {ARITHMETIC: FPU_COST, BRANCH: 3}.get(kind, 1), 1000))
    return [(word, *place) for word, place in best.items()]


def test_file(path: str, jobs, damage, options) -> dict:
    native, name, data = NATIVE, Path(path).name, Path(path).read_bytes()
    overlay, base = find_overlay(native.machine, name, data)
    native.machine.reset_ram()
    code = Code(native, Linked(native.machine.ram, data, base, 0x81400000), overlay)
    runner = Runner(native, code, random.Random(f"{options.seed}:{name}"), name, options.details)
    stats, reached = runner.stats, bytearray(code.count)
    for flush in (False, True):
        if not host_flush(flush):
            stats["no host flush"] += 1
            continue
        try:
            runner.decks(jobs, flush)
            for _ in range(options.sweeps):
                runner.sweep(flush, reached)
            runner.damage(damage, flush)
        finally:
            host_flush(False)
    for kind, detail in code.kinds:
        if kind in (ARITHMETIC, QUANTIZED):
            stats["instructions"] += 1
            stats[f"form {detail.name} sites"] += 1
    stats["instructions reached"] = sum(reached)
    unknown = Counter(word for word, (kind, _) in zip(code.words, code.kinds)
                      if kind == UNKNOWN and word >> 26 in (4, 59, 63))
    return {"name": name, "stats": stats, "errors": runner.errors, "unknown": unknown,
            "deviations": dict(runner.deviations)}


# ------------------------------------------------------- test of the reference

def check_reference(seed) -> list[str]:
    """The reference against the host's double arithmetic, and the estimates against
    the accuracy in the manual."""
    errors, rng, s = [], random.Random(f"{seed}:reference"), Reference()
    s.start([], [], 0, 0, ())

    def number(bits):
        return struct.unpack("<d", struct.pack("<Q", bits))[0]

    def expect(what, operands, ours, host):
        if ours != host:
            errors.append(f"{what} {' '.join(f'{x:016X}' for x in operands)}: "
                          f"reference {ours:016X}, host {host:016X}")
    for _ in range(20000):
        values = a, b, c = related(rng, 3) if rng.random() < 0.3 else [
            random_double(rng) for _ in range(3)]
        if any(x & INF == INF for x in values):
            continue
        x, y, z = map(number, values)
        expect("add", (a, b), s.add(a, b, False), double(x + y))
        expect("subtract", (a, b), s.subtract(a, b, False), double(x - y))
        expect("multiply", (a, b), s.multiply(a, b, False), double(x * y))
        if y:
            expect("divide", (a, b), s.divide(a, b, False), double(x / y))
        try:
            if hasattr(math, "fma"):
                expect("fused", values, s.fused(a, b, c, False, False),
                       double(math.fma(x, y, z)))
            single, = struct.unpack("<I", struct.pack("<f", x))
        except OverflowError:
            continue
        expect("to single", (a,), to_single(unpack(a), False)[0], load_single(single))
        expect("store single", (a,), store_single(load_single(single)), single)
    worst = {"fres": Fraction(0), "frsqrte": Fraction(0)}
    for step in range(0, 1 << 15, 3):
        for exponent in (1023, 1024):
            bits = exponent << 52 | step << 37 | rng.getrandbits(37)
            x = Fraction(number(bits))
            error = abs(Fraction(number(reciprocal_estimate(bits))) * x - 1)
            worst["fres"] = max(worst["fres"], error)
            # The relative error of y is half of that of y * y.
            error = abs(Fraction(number(root_estimate(bits))) ** 2 * x - 1) / 2
            worst["frsqrte"] = max(worst["frsqrte"], error)
    for name, error in worst.items():
        if error > ESTIMATE_ERROR:
            errors.append(f"{name} estimates are off by up to 1/{float(1 / error):.0f}")
    return errors


# ---------------------------------------------------------------------- main

def plan(files: list[Path], scans, options):
    """Gives each distinct word to one file and shares the deck of a form between its
    words. Returns {file: (deck jobs, damage jobs)} and {form: words}."""
    best: dict[int, tuple[int, int, Path]] = {}
    for path, found in zip(files, scans):
        for word, index, cost in found:
            if word not in best or cost < best[word][0]:
                best[word] = cost, index, path
    forms = defaultdict(list)
    for word, place in sorted(best.items()):
        instruction = classify_word(word, 0)[1]
        forms[instruction.name].append((instruction.same_operands(), *place))
        operands = len(instruction.operands)
        if isinstance(instruction, Psq):
            size = 9 * 256
        else:
            size = {1: 1500, 2: len(EDGES) ** 2 * 4 // 3, 3: 12000}[operands]
        forms[instruction.name, "size"] = int(size * options.scale)
    work = {path: ([], []) for path in files}
    words_of = {name: words for name, words in forms.items() if isinstance(name, str)}
    for name, words in words_of.items():
        size = forms[name, "size"]
        amount = max(options.vectors, -(-size // len(words)))
        for number, (_, _, index, path) in enumerate(words):
            work[path][0].append((index, amount, number * amount, size))
        # Those that are easiest to observe.
        for _, cost, index, path in sorted(words, key=lambda w: w[:2])[:options.damage]:
            work[path][1].append((index, cost >= FPU_COST, 8000))
    return work, words_of


def report(total: Counter, forms, deviations, elapsed: float) -> None:
    print("\nOperand decks, with both NI settings:")
    print("  form         distinct   in the code   operand sets")
    for name in sorted(forms):
        print(f"  {name:<11}{len(forms[name]):>10,}{total[f'form {name} sites']:>14,}"
              f"{total[f'form {name} sets']:>15,}")
    print(f"Sweep: {total['instructions reached']:,} of {total['instructions']:,} FPU instructions "
          "compared at their own address")
    print(f"All: {total['runs']:,} native runs, {total['compared']:,} compared")
    for key in sorted(key for key in total if key.startswith("unspecified")):
        print(f"  not compared, {key[12:]}: {total[key]:,}")
    print(f"  with an inexact arithmetic result, where hardware also sets FPSCR[XX]: "
          f"{total['inexact']:,}; that isn't compared")
    for shared, title in ((True, "Known deviations, the same as in the reference emulator"),
                          (False, "Known defects, which the reference emulator doesn't have")):
        names = [n for n, (kind, _) in DEVIATIONS.items()
                 if kind == shared and total[f"deviation {n}"]]
        print(f"{title}: {len(names) or 'none'}")
        for name in names:
            print(f"  {name}, {total[f'deviation {name}']:,} runs: {DEVIATIONS[name][1]}")
            for _, example in sorted(deviations[name])[:1 if shared else 2]:
                print(f"    {example}")
    damage = {key[7:]: value for key, value in total.items() if key.startswith("damage ")}
    print(f"Damage: {total['caught']:,} of {sum(damage.values()):,} noticed "
          f"({', '.join(f'{key}: {value}' for key, value in sorted(damage.items()))})")
    hidden = {key[7:]: value for key, value in total.items() if key.startswith("hidden ")}
    if hidden:
        print("Damage that the next FPU instructions overwrite: " +
              ", ".join(f"{key}: {value}" for key, value in sorted(hidden.items())))
    print(f"Mismatches: {total['mismatches']:,}. Time: {elapsed:.0f} s")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--rel", action="append", help="test only this file; can be repeated")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--sweeps", type=int, default=1,
                        help="passes over all instructions per NI setting (default 1)")
    parser.add_argument("--vectors", type=int, default=40,
                        help="least number of operand sets per distinct instruction (default 40)")
    parser.add_argument("--scale", type=float, default=1, help="factor for the size of the decks")
    parser.add_argument("--damage", type=int, default=2,
                        help="instructions per form for the damage part (default 2)")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument("--details", type=int, default=5, help="mismatches to print per file")
    parser.add_argument("--strict", action="store_true", help="fail on the known defects too")
    parser.add_argument("--library", type=Path,
                        help="test this file instead of the one in build/overlays/native; "
                             "it may contain only some of the overlays")
    parser.add_argument("--patched", type=Path, default=BUILD_DIR / "patched", metavar="FOLDER",
                        help="where the build left the files of the library's patched code")
    options = parser.parse_args()
    whole = options.library is None
    if whole:
        options.library = BUILD_DIR / "native" / f"gGP7E01_overlays_index{LIBRARY_SUFFIX}"
    if not options.library.is_file():
        print(f"error: {options.library} is missing; run tools/build_overlays.py", file=sys.stderr)
        return 2

    started, failed = time.time(), False
    errors = check_reference(options.seed)
    for error in errors[:10]:
        print(f"reference: {error}")
    if errors:
        return 1
    total, deviations, unknown = Counter(), defaultdict(list), Counter()
    with tempfile.TemporaryDirectory(prefix="overlay-fpu-", ignore_cleanup_errors=True) as folder:
        # A loaded library can't be replaced by a build, so use a copy.
        os.environ["MP7_TEST_PACKS_ROOT"] = str(options.library.parent.resolve())
        library = str(shutil.copy2(options.library, folder))
        with ProcessPoolExecutor(1) as pool:
            overlays, patched = pool.submit(library_files, library).result()
        every = sorted(REL_DIR.glob("*.rel"), key=lambda p: p.name.lower())
        files = [p for p in every if p.name in overlays]
        print(f"The library has {len(files)} of {len(every)} RELs and {len(patched)} pieces of "
              "patched code")
        if whole and len(files) < len(every):
            print("error: it should have all of them", file=sys.stderr)
            return 2
        files += [options.patched / name for name in patched]
        if options.rel:
            wanted = {name.lower() for name in options.rel}
            files = [p for p in files if p.name.removeprefix("patched_").lower() in wanted]
        absent = [str(path) for path in files if not path.is_file()]
        if not files or absent:
            print(f"error: missing {', '.join(absent) or 'RELs'}", file=sys.stderr)
            return 2
        with ProcessPoolExecutor(options.jobs, initializer=start_worker,
                                 initargs=(library, options.seed)) as pool:
            work, forms = plan(files, list(pool.map(scan, map(str, files))), options)
            futures = [pool.submit(test_file, str(path), *work[path], options)
                       for path in sorted(files, key=lambda p: -p.stat().st_size)]
            for future in as_completed(futures):
                result = future.result()
                stats = result["stats"]
                total += stats
                unknown += result["unknown"]
                for name, examples in result["deviations"].items():
                    deviations[name] += examples
                bad = bool(result["errors"] or stats["mismatches"])
                failed |= bad
                print(f"{'FAIL' if bad else 'ok':<5}{result['name']:<28}"
                      f"{stats['instructions reached']:>6} of {stats['instructions']:>6} FPU "
                      f"instructions in place, {stats['compared']:>8} comparisons, "
                      f"{stats['mismatches']} mismatches", flush=True)
                for error in result["errors"][:options.details + 10]:
                    print(f"      {error}")
    report(total, forms, deviations, time.time() - started)
    if unknown:
        failed = True
        print("FPU instructions that the reference doesn't know: " +
              ", ".join(f"{word:08X} ({count})" for word, count in unknown.most_common(20)))
    if total["no host flush"]:
        print("NI = 1, the game's setting, wasn't tested: the test can set the host's denormal "
              "mode only on Windows")
    defects = sum(not shared and bool(total[f"deviation {name}"])
                  for name, (shared, _) in DEVIATIONS.items())
    failed |= options.strict and bool(defects)
    print("FAILED" if failed else f"Passed, with {defects} known defects" if defects else "Passed")
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
