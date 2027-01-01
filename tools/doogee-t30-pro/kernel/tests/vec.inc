// SPDX-License-Identifier: APSL-2.0
/*
 * One value of FRINT32Z/X and FRINT64Z/X (FEAT_FRINTTS): a float (23 fraction bits) or double (52) rounded to a whole number that fits an int32 or
 * int64; what does not fit, infinities and NaN give the smallest int. mode is FPCR.RMode, *fpsr collects the flags. Integers only.
 */
static uint64_t
virt_compat_frint(uint64_t d, unsigned fraction_bits, unsigned int_bits, unsigned mode, bool flush, uint32_t *fpsr)
{
	const unsigned top_exponent = fraction_bits == 52 ? 0x7FF : 0xFF;
	const int bias = (int)(top_exponent >> 1);
	const unsigned sign_bit = fraction_bits == 52 ? 63 : 31;
	const uint64_t sign = d & (1ull << sign_bit);
	const unsigned biased = (unsigned)(d >> fraction_bits) & top_exponent;
	const uint64_t fraction = d & ((1ull << fraction_bits) - 1);
	const uint64_t invalid = 1ull << sign_bit | (uint64_t)(bias + (int)int_bits - 1) << fraction_bits;

	if (biased == 0 && fraction == 0) {
		return sign;
	}
	if (biased == 0 && flush) {
		*fpsr |= 1u << 7;                               /* IDC */
		return sign;
	}
	const int exponent = (biased ? (int)biased : 1) - bias;
	if (biased == top_exponent || exponent >= 64) {
		*fpsr |= 1u << 0;                               /* IOC */
		return invalid;
	}
	const uint64_t whole = fraction | (biased ? 1ull << fraction_bits : 0);
	uint64_t magnitude;
	bool inexact = false;
	if (exponent >= (int)fraction_bits) {
		magnitude = whole << (exponent - (int)fraction_bits);
	} else {
		const unsigned shift = (unsigned)((int)fraction_bits - exponent);
		const uint64_t rest = shift > 63 ? whole : whole & ((1ull << shift) - 1);
		const uint64_t half = shift > 63 ? ~0ull : 1ull << (shift - 1);
		magnitude = shift > 63 ? 0 : whole >> shift;
		inexact = rest != 0;
		if (mode == 0 ? rest > half || (rest == half && (magnitude & 1)) : mode == 1 ? inexact && !sign : mode == 2 ? inexact && sign : false) {
			magnitude++;
		}
	}
	if (magnitude > (1ull << (int_bits - 1)) - (sign ? 0 : 1)) {
		*fpsr |= 1u << 0;
		return invalid;
	}
	if (inexact) {
		*fpsr |= 1u << 4;                               /* IXC */
	}
	if (magnitude == 0) {
		return sign;
	}
	const unsigned top = 63 - (unsigned)__builtin_clzll(magnitude);
	const uint64_t normal = top >= fraction_bits ? magnitude >> (top - fraction_bits) : magnitude << (fraction_bits - top);
	return sign | (uint64_t)(bias + (int)top) << fraction_bits | (normal & ((1ull << fraction_bits) - 1));
}

/*
 * What an M1 has and the A55 and A76 lack, on vector registers only: BCAX, XAR, RAX1 (FEAT_SHA3; clang makes them out of plain C for arm64e) and
 * FRINT32/64 (FEAT_FRINTTS; JavaScriptCore writes them into the code it makes). EOR3 has its own place. false: none of these.
 */
static bool
virt_compat_vector(uint32_t instr, __uint128_t *q, uint32_t fpcr, uint32_t *fpsr)
{
	const __uint128_t n = q[(instr >> 5) & 0x1F], m = q[(instr >> 16) & 0x1F];
	__uint128_t *d = &q[instr & 0x1F];

	if ((instr & 0xFFE08000) == 0xCE200000) {               /* BCAX Vd.16B, Vn.16B, Vm.16B, Va.16B */
		*d = n ^ (m & ~q[(instr >> 10) & 0x1F]);
		return true;
	}
	if ((instr & 0xFFE00000) == 0xCE800000) {               /* XAR Vd.2D, Vn.2D, Vm.2D, #imm6 */
		const __uint128_t x = n ^ m;
		const unsigned by = (instr >> 10) & 0x3F;
		uint64_t lo = (uint64_t)x, hi = (uint64_t)(x >> 64);
		if (by) {
			lo = lo >> by | lo << (64 - by);
			hi = hi >> by | hi << (64 - by);
		}
		*d = (__uint128_t)hi << 64 | lo;
		return true;
	}
	if ((instr & 0xFFE0FC00) == 0xCE608C00) {               /* RAX1 Vd.2D, Vn.2D, Vm.2D */
		const uint64_t lo = (uint64_t)m, hi = (uint64_t)(m >> 64);
		*d = n ^ ((__uint128_t)(hi << 1 | hi >> 63) << 64 | (lo << 1 | lo >> 63));
		return true;
	}
	const bool flush = fpcr & (1u << 24);
	const unsigned rounding = (fpcr >> 22) & 3;
	if ((instr & 0xFFBE7C00) == 0x1E284000) {               /* FRINT32Z/32X/64Z/64X Sd, Sn or Dd, Dn */
		const bool dbl = instr & (1u << 22);
		*d = virt_compat_frint(dbl ? (uint64_t)n : (uint32_t)n, dbl ? 52 : 23, instr & (1u << 16) ? 64 : 32, instr & (1u << 15) ? rounding : 3, flush, fpsr);
		return true;
	}
	if ((instr & 0x9FBFEC00) == 0x0E21E800) {               /* the same on Vd.2S, 4S, 2D */
		const bool dbl = instr & (1u << 22), full = instr & (1u << 30);
		const unsigned bits = dbl ? 64 : 32;
		__uint128_t r = 0;
		if (dbl && !full) {
			return false;
		}
		for (unsigned at = 0; at < (full ? 128u : 64u); at += bits) {
			const uint64_t e = dbl ? (uint64_t)(n >> at) : (uint32_t)(n >> at);
			r |= (__uint128_t)virt_compat_frint(e, dbl ? 52 : 23, instr & (1u << 12) ? 64 : 32, instr & (1u << 29) ? rounding : 3, flush, fpsr) << at;
		}
		*d = r;
		return true;
	}
	return false;
}

/* RMIF, SETF8, SETF16 (FEAT_FlagM): the new NZCV in *cpsr, from Xn. false: none of these. */
static bool
virt_compat_flags(uint32_t instr, uint64_t x, uint32_t *cpsr)
{
	if ((instr & 0xFFE07C10) == 0xBA000400) {               /* RMIF Xn, #shift, #mask */
		const unsigned by = (instr >> 15) & 0x3F;
		const uint32_t bits = (uint32_t)(by ? x >> by | x << (64 - by) : x) & 0xF, mask = instr & 0xF;
		*cpsr = (*cpsr & ~(mask << 28)) | (bits & mask) << 28;
		return true;
	}
	if ((instr & 0xFFFFBC1F) == 0x3A00080D) {               /* SETF8, SETF16 Wn: C stays */
		const unsigned sign = instr & (1u << 14) ? 15 : 7;
		const uint32_t w = (uint32_t)x, s = (w >> sign) & 1;
		*cpsr = (*cpsr & ~0xD0000000u) | s << 31 | ((w & ((2u << sign) - 1)) == 0 ? 1u << 30 : 0) | (((w >> (sign + 1)) & 1) ^ s) << 28;
		return true;
	}
	return false;
}

