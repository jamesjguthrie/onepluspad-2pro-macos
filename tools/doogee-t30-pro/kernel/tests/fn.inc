// SPDX-License-Identifier: APSL-2.0
static uint32_t
virt_compat_fjcvtzs(uint64_t d, bool *exact)
{
	const bool negative = d >> 63;
	const uint32_t biased = (uint32_t)(d >> 52) & 0x7FF;
	const uint64_t fraction = d & 0xFFFFFFFFFFFFFull;

	*exact = false;
	if (biased < 1023) {                                    /* |d| < 1 */
		*exact = d == 0;
		return 0;
	}
	const uint32_t exponent = biased - 1023;
	if (exponent > 83) {                                    /* a multiple of 2^32, infinite or not a number */
		return 0;
	}
	const uint64_t whole = fraction | (1ull << 52);
	const uint64_t magnitude = exponent <= 52 ? whole >> (52 - exponent) : whole << (exponent - 52);
	if (exponent <= 31 && (whole & ((1ull << (52 - exponent)) - 1)) == 0) {
		*exact = magnitude <= (negative ? 0x80000000ull : 0x7FFFFFFFull);
	}
	return negative ? 0u - (uint32_t)magnitude : (uint32_t)magnitude;
}
