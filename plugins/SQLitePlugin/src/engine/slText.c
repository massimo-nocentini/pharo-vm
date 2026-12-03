/* slText.c -- UTF-8 of the SQLitePlugin's engine (SPEC 3.11): scan,
 * decode (to Latin-1 bytes or to 32-bit code points), encode (from Latin-1
 * bytes or 32-bit code points), validate and count.  Pure functions.
 *
 * Validity is Unicode's Table 3-7 (CS-m11): no overlong form, no surrogate
 * (ED A0..BF xx), nothing above U+10FFFF, no truncated sequence:
 *
 *   00..7F
 *   C2..DF  80..BF
 *   E0      A0..BF  80..BF
 *   E1..EC  80..BF  80..BF
 *   ED      80..9F  80..BF
 *   EE..EF  80..BF  80..BF
 *   F0      90..BF  80..BF  80..BF
 *   F1..F3  80..BF  80..BF  80..BF
 *   F4      80..8F  80..BF  80..BF
 *
 * Anything else is invalid, and each of its bytes decodes to one U+FFFD and
 * counts as one character (DEFAULT-12): the decoder then moves on by one
 * byte.  SQLite itself counts characters by lead bytes, so for invalid text
 * the plugin's counts differ from SQLite's length() (documented).
 */

#include "slPrivate.h"

/* The length of the valid sequence at p (n >= 1 bytes left) and its code
   point, or 0 when the byte at p starts no valid sequence */
static size_t
sequence(const uint8_t *p, size_t n, uint32_t *code)
{
	uint32_t b = p[0];
	uint8_t lo = 0x80, hi = 0xBF;

	if (b < 0x80) {
		*code = b;
		return 1;
	}
	if (b < 0xC2 || b > 0xF4) {
		return 0;
	}
	if (b < 0xE0) {
		if (n < 2 || (p[1] & 0xC0) != 0x80) {
			return 0;
		}
		*code = (b & 0x1F) << 6 | (uint32_t)(p[1] & 0x3F);
		return 2;
	}
	if (b < 0xF0) {
		if (b == 0xE0) {
			lo = 0xA0;
		} else if (b == 0xED) {
			hi = 0x9F;
		}
		if (n < 3 || p[1] < lo || p[1] > hi || (p[2] & 0xC0) != 0x80) {
			return 0;
		}
		*code = (b & 0x0F) << 12 | (uint32_t)(p[1] & 0x3F) << 6 | (uint32_t)(p[2] & 0x3F);
		return 3;
	}
	if (b == 0xF0) {
		lo = 0x90;
	} else if (b == 0xF4) {
		hi = 0x8F;
	}
	if (n < 4 || p[1] < lo || p[1] > hi || (p[2] & 0xC0) != 0x80 || (p[3] & 0xC0) != 0x80) {
		return 0;
	}
	*code = (b & 0x07) << 18 | (uint32_t)(p[1] & 0x3F) << 12 | (uint32_t)(p[2] & 0x3F) << 6 | (uint32_t)(p[3] & 0x3F);
	return 4;
}

SL_API int
sl_utf8_scan(const uint8_t *p, size_t n, sl_utf8_scan_t *out)
{
	size_t i = 0, chars = 0, invalid = 0;
	uint32_t max = 0, code = 0;

	while (i < n && p[i] < 0x80) {    /* the ASCII prefix: most text */
		i++;
	}
	chars = i;
	while (i < n) {
		size_t k = sequence(p + i, n - i, &code);

		if (k == 0) {
			invalid++;
			k = 1;
		} else if (code > max) {
			max = code;
		}
		i += k;
		chars++;
	}
	out->chars = chars;
	out->invalid = invalid;
	if (invalid != 0) {
		return SL_UTF8_INVALID;
	}
	return max < 0x80 ? SL_UTF8_ASCII : max <= 0xFF ? SL_UTF8_LATIN1 : SL_UTF8_WIDE;
}

SL_API size_t
sl_utf8_decode_latin1(const uint8_t *p, size_t n, uint8_t *dst)
{
	size_t i = 0, w = 0;

	while (i < n) {
		if (p[i] < 0x80) {
			dst[w++] = p[i++];
		} else {        /* C2 or C3 lead: code points 0x80..0xFF */
			dst[w++] = (uint8_t)((p[i] & 0x03) << 6 | (p[i + 1] & 0x3F));
			i += 2;
		}
	}
	return w;
}

SL_API size_t
sl_utf8_decode_wide(const uint8_t *p, size_t n, uint32_t *dst)
{
	size_t i = 0, w = 0;
	uint32_t code = 0;

	while (i < n) {
		size_t k = sequence(p + i, n - i, &code);

		if (k == 0) {
			code = 0xFFFD;
			k = 1;
		}
		dst[w++] = code;
		i += k;
	}
	return w;
}

SL_API size_t
sl_utf8_size_latin1(const uint8_t *s, size_t n)
{
	size_t i, bytes = n;

	for (i = 0; i < n; i++) {
		bytes += s[i] >> 7;
	}
	return bytes;
}

SL_API size_t
sl_utf8_encode_latin1(const uint8_t *s, size_t n, uint8_t *dst)
{
	size_t i, w = 0;

	for (i = 0; i < n; i++) {
		if (s[i] < 0x80) {
			dst[w++] = s[i];
		} else {
			dst[w++] = (uint8_t)(0xC0 | s[i] >> 6);
			dst[w++] = (uint8_t)(0x80 | (s[i] & 0x3F));
		}
	}
	return w;
}

SL_API int64_t
sl_utf8_size_wide(const uint32_t *s, size_t n, size_t *bad)
{
	size_t i;
	int64_t bytes = 0;

	for (i = 0; i < n; i++) {
		uint32_t c = s[i];

		if (c < 0x80) {
			bytes += 1;
		} else if (c < 0x800) {
			bytes += 2;
		} else if (c < 0x10000) {
			if (c >= 0xD800 && c <= 0xDFFF) {
				*bad = i;
				return -1;
			}
			bytes += 3;
		} else if (c <= 0x10FFFF) {
			bytes += 4;
		} else {
			*bad = i;
			return -1;
		}
	}
	return bytes;
}

SL_API size_t
sl_utf8_encode_wide(const uint32_t *s, size_t n, uint8_t *dst)
{
	size_t i, w = 0;

	for (i = 0; i < n; i++) {
		uint32_t c = s[i];

		if (c < 0x80) {
			dst[w++] = (uint8_t)c;
		} else if (c < 0x800) {
			dst[w++] = (uint8_t)(0xC0 | c >> 6);
			dst[w++] = (uint8_t)(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			dst[w++] = (uint8_t)(0xE0 | c >> 12);
			dst[w++] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
			dst[w++] = (uint8_t)(0x80 | (c & 0x3F));
		} else {
			dst[w++] = (uint8_t)(0xF0 | c >> 18);
			dst[w++] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
			dst[w++] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
			dst[w++] = (uint8_t)(0x80 | (c & 0x3F));
		}
	}
	return w;
}

SL_API size_t
sl_utf8_validate(const uint8_t *p, size_t n)
{
	size_t i = 0;
	uint32_t code;

	while (i < n) {
		size_t k = p[i] < 0x80 ? 1 : sequence(p + i, n - i, &code);

		if (k == 0) {
			return i;
		}
		i += k;
	}
	return n;
}

SL_API size_t
sl_utf8_count(const uint8_t *p, size_t n, size_t a, size_t b)
{
	size_t i = a, chars = 0;
	uint32_t code;

	while (i < b && i < n) {
		size_t k = p[i] < 0x80 ? 1 : sequence(p + i, n - i, &code);

		i += k == 0 ? 1 : k;
		chars++;
	}
	return chars;
}
