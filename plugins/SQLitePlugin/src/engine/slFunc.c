/* slFunc.c -- the C authorizer of the SQLitePlugin's engine (SPEC 3.15),
 * and its SQL functions instr and replace, registered on every connection at
 * open; none calls the image.
 *
 * The authorizer answers SQLITE_OK for every action except:
 *   - PRAGMA hard_heap_limit, soft_heap_limit, mmap_size and writable_schema
 *     (any value, any schema; names compared without case): SQLITE_DENY, so
 *     the statement fails to prepare with 23 SQLITE_AUTH.  SQL could
 *     otherwise lower the process-wide heap limit for every connection
 *     (CS-M13); mmap is compiled out (SQLITE_MAX_MMAP_SIZE=0) and DEFENSIVE
 *     guards the schema, so the last two are belt and braces.
 *   - PRAGMA temp_store_directory and data_store_directory (any value):
 *     they set process-global directories (sqlite3_temp_directory, and on
 *     Windows the base of relative paths) for every connection.
 *   - PRAGMA busy_timeout with a value: sqlite3_busy_timeout would replace
 *     the plugin's busy handler (which answers at once, SPEC 3.8) by
 *     SQLite's, which sleeps inside the step, where no deadline cuts it;
 *     reading it stays allowed.
 *   - ATTACH while the connection's ATTACHED value is 0 (the default at
 *     open, section 10 Q2), unless the filename is '' (a temporary database:
 *     plain VACUUM attaches one internally, so VACUUM keeps working while
 *     ATTACH of a file and VACUUM INTO are refused; slConn.c keeps SQLite's
 *     own limit at >= 1 for that) or sqlite3_deserialize is running its own
 *     "ATTACH x AS <schema>", which only reopens an existing schema in
 *     memory (slBlob.c sets the connection's internalAttach around it);
 *   - ATTACH of a file: URI whose vfs= is not one of the VFS of SPEC 3.6 or
 *     that sets nolock (CS-M12: the same checks as at open; immutable=1 is
 *     allowed).  The URI is parsed as sqlite3ParseUri does (%HH escapes,
 *     %00 skipping to the next delimiter, # ending it), and a nolock value
 *     counts as false only when it is plainly false ("0", "00", "no",
 *     "off", "false", empty), so a value SQLite might read as true is
 *     refused.  A filename that is not a string literal (ATTACH ? AS x)
 *     reaches the authorizer as NULL: refused on a connection opened with
 *     the URI flag, where it could be a URI, allowed otherwise.
 * The cost is one call per authorized action at prepare time, none at step.
 *
 * instr(X,Y) and replace(X,Y,Z) (SPEC 3.15, CS-M10) replace SQLite's
 * built-ins, whose search compares the pattern at every position: with
 * X = 2,000,000 'a' and Y = 1,000,000 'a' then 'b', both took over 70 s in
 * one VM opcode, where no progress callback (and so no timeout) can stop
 * them.  These use the Two-Way algorithm of Crochemore and Perrin (1991):
 * linear time, constant space, no allocation for the search.  The answers
 * are SQLite's (sqlite3.c instrFunc and replaceFunc, 3.54.1), which
 * enginetest compares on random inputs against a connection without the
 * plugin's functions:
 *   - instr: NULL if either argument is NULL; 1 for an empty Y; two BLOBs
 *     are searched as bytes (the answer is 1 + the bytes before the match),
 *     anything else as UTF-8 text (1 + the characters before the match,
 *     counted as SQLite counts them: every byte that is not 10xxxxxx; a Y
 *     that starts with such a byte matches only at the first byte); a BLOB
 *     and a non-BLOB are both converted to text (copies, as SQLite does);
 *   - replace: NULL if any argument is NULL; X unchanged when Y's first
 *     byte is 0 (an empty Y); else every leftmost non-overlapping
 *     occurrence of Y's bytes in X's is replaced by Z's; TEXT always;
 *     SQLITE_TOOBIG past the connection's LENGTH limit (also for X of
 *     exactly LENGTH bytes, as SQLite).
 * Registered with SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS, as
 * the built-ins behave: usable in indexes, views and triggers under
 * TRUSTED_SCHEMA off.  LIKE and GLOB stay SQLite's (section 10, Q6): their
 * time is bounded by the value's length times the LIKE_PATTERN_LENGTH cap
 * (200 natively, 100 on Emscripten), not by the deadline.
 */

#include <string.h>

#include "slPrivate.h"

static int
hexValue(int c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

static int
plainlyFalse(const char *v, size_t n)
{
	size_t i;

	if (n == 0) {
		return 1;
	}
	for (i = 0; i < n && v[i] == '0'; i++) {
	}
	if (i == n) {
		return 1;
	}
	return (n == 2 && sqlite3_strnicmp(v, "no", 2) == 0) || (n == 3 && sqlite3_strnicmp(v, "off", 3) == 0)
	       || (n == 5 && sqlite3_strnicmp(v, "false", 5) == 0);
}

/* checks one decoded name=value parameter: 1 when it is refused */
static int
refusedParameter(const char *name, size_t nameLength, const char *value, size_t valueLength)
{
	if (nameLength == 3 && memcmp(name, "vfs", 3) == 0) {
		return !sl_vfs_allowed(value, valueLength);
	}
	if (nameLength == 6 && memcmp(name, "nolock", 6) == 0) {
		return !plainlyFalse(value, valueLength);
	}
	return 0;
}

SL_API int
sl_uri_refused(const char *uri)
{
	/* the decoded name and value of the parameter being read */
	char name[16], value[64];
	size_t nameLength = 0, valueLength = 0, i = 5;
	int state = 0, overlong = 0;     /* 0 path, 1 name, 2 value */

	if (strncmp(uri, "file:", 5) != 0) {
		return 0;
	}
	for (;;) {
		int c = (unsigned char)uri[i];

		if (c == 0 || c == '#') {
			break;
		}
		i++;
		if (c == '%' && hexValue((unsigned char)uri[i]) >= 0 && hexValue((unsigned char)uri[i + 1]) >= 0) {
			c = hexValue((unsigned char)uri[i]) * 16 + hexValue((unsigned char)uri[i + 1]);
			i += 2;
			if (c == 0) {
				/* %00: SQLite ignores the rest of the current path, name or value */
				while (uri[i] != 0 && uri[i] != '#' && (state != 0 || uri[i] != '?')
				       && (state != 1 || (uri[i] != '=' && uri[i] != '&')) && (state != 2 || uri[i] != '&')) {
					i++;
				}
				continue;
			}
		} else if (state == 0 && c == '?') {
			state = 1;
			nameLength = valueLength = 0;
			overlong = 0;
			continue;
		} else if (state == 1 && (c == '&' || c == '=')) {
			if (c == '=') {
				state = 2;
				continue;
			}
			if (!overlong && nameLength > 0 && refusedParameter(name, nameLength, "", 0)) {
				return 1;
			}
			nameLength = valueLength = 0;
			overlong = 0;
			continue;
		} else if (state == 2 && c == '&') {
			if (overlong ? (nameLength == 3 || nameLength == 6) : refusedParameter(name, nameLength, value,
			                                                                        valueLength)) {
				return 1;
			}
			state = 1;
			nameLength = valueLength = 0;
			overlong = 0;
			continue;
		}
		if (state == 1) {
			if (nameLength < sizeof name) {
				name[nameLength++] = (char)c;
			} else {
				overlong = 1;
			}
		} else if (state == 2) {
			if (valueLength < sizeof value) {
				value[valueLength++] = (char)c;
			} else {
				overlong = 1;     /* a value of 64 bytes or more names no VFS of the list */
			}
		}
	}
	if (state == 1 && !overlong && nameLength > 0) {
		return refusedParameter(name, nameLength, "", 0);
	}
	if (state == 2) {
		return overlong ? (nameLength == 3 || nameLength == 6) : refusedParameter(name, nameLength, value,
		                                                                          valueLength);
	}
	return 0;
}

SL_API int
sl_authorize(void *conn, int action, const char *arg1, const char *arg2, const char *dbName, const char *trigger)
{
	const sl_conn *c = conn;

	(void)dbName;
	(void)trigger;
	switch (action) {
	case SQLITE_PRAGMA:
		/* process-wide state (the heap limits, the temporary and data
		   directories), memory-mapped I/O, schema edits, and a busy timeout
		   that would replace sl_busy by SQLite's sleeping handler (the sleep
		   runs inside the step, where no deadline can cut it); reading
		   busy_timeout stays allowed */
		if (arg1 != NULL
		    && (sqlite3_stricmp(arg1, "hard_heap_limit") == 0 || sqlite3_stricmp(arg1, "soft_heap_limit") == 0
		        || sqlite3_stricmp(arg1, "mmap_size") == 0 || sqlite3_stricmp(arg1, "writable_schema") == 0
		        || sqlite3_stricmp(arg1, "temp_store_directory") == 0
		        || sqlite3_stricmp(arg1, "data_store_directory") == 0
		        || (arg2 != NULL && sqlite3_stricmp(arg1, "busy_timeout") == 0))) {
			return SQLITE_DENY;
		}
		return SQLITE_OK;
	case SQLITE_ATTACH:
		if ((arg1 != NULL && arg1[0] == 0) || c->internalAttach) {
			return SQLITE_OK;          /* a temporary database (VACUUM's own), or sqlite3_deserialize's */
		}
		if (c->attached == 0) {
			return SQLITE_DENY;
		}
		if (arg1 == NULL) {
			return c->uri ? SQLITE_DENY : SQLITE_OK;
		}
		return sl_uri_refused(arg1) ? SQLITE_DENY : SQLITE_OK;
	default:
		return SQLITE_OK;
	}
}


/*** instr and replace: the Two-Way search (Crochemore and Perrin) ***/

/* A needle factorised as u v at its critical position: `left' bytes of u,
   the period of v (and of the needle when `periodic'), the shift of the
   non-periodic case */
typedef struct {
	const uint8_t *needle;
	size_t length;
	size_t left;
	size_t period;
	int periodic;
} sl_needle;

/* The maximal suffix of x (for the order of bytes, or its reverse): the
   length of the prefix before it and the period of the suffix (the
   function maximal-suffix of the paper, with 0-based indices) */
static void
maximalSuffix(const uint8_t *x, size_t m, int reverse, size_t *prefix, size_t *period)
{
	size_t i = 0, j = 1, k = 1, p = 1;

	while (j + k <= m) {
		uint8_t candidate = x[j + k - 1], best = x[i + k - 1];

		if (reverse ? candidate > best : candidate < best) {
			j += k;          /* the candidate suffix is smaller: skip past it */
			k = 1;
			p = j - i;
		} else if (candidate == best) {
			if (k == p) {
				j += p;
				k = 1;
			} else {
				k++;
			}
		} else {
			i = j;           /* a larger suffix starts at j */
			j = i + 1;
			k = 1;
			p = 1;
		}
	}
	*prefix = i;
	*period = p;
}

static void
needleInit(sl_needle *nd, const uint8_t *needle, size_t m)
{
	size_t l1, p1, l2, p2;

	maximalSuffix(needle, m, 0, &l1, &p1);
	maximalSuffix(needle, m, 1, &l2, &p2);
	nd->needle = needle;
	nd->length = m;
	if (l1 >= l2) {
		nd->left = l1;
		nd->period = p1;
	} else {
		nd->left = l2;
		nd->period = p2;
	}
	/* periodic when u is a suffix of v's first period (left + period <= m) */
	nd->periodic = nd->left + nd->period <= m && memcmp(needle, needle + nd->period, nd->left) == 0;
	if (!nd->periodic) {
		nd->period = (nd->left > m - nd->left ? nd->left : m - nd->left) + 1;
	}
}

/* the offset of the first occurrence of the needle in t[0, n), or n */
static size_t
needleFind(const sl_needle *nd, const uint8_t *t, size_t n)
{
	const uint8_t *x = nd->needle;
	size_t m = nd->length, l = nd->left, pos = 0, memory = 0;

	if (m == 0) {
		return 0;
	}
	if (m > n) {
		return n;
	}
	if (m == 1) {
		const uint8_t *hit = memchr(t, x[0], n);

		return hit == NULL ? n : (size_t)(hit - t);
	}
	while (pos <= n - m) {
		size_t i = l > memory ? l : memory, j;

		/* the right part v, left to right */
		while (i < m && x[i] == t[pos + i]) {
			i++;
		}
		if (i < m) {
			pos += i - l + 1;
			memory = 0;
			continue;
		}
		/* then u, right to left (down to what is known to match) */
		j = l;
		while (j > memory && x[j - 1] == t[pos + j - 1]) {
			j--;
		}
		if (j <= memory) {
			return pos;
		}
		pos += nd->period;
		memory = nd->periodic ? m - nd->period : 0;
	}
	return n;
}

static void
instrFunction(sqlite3_context *context, int argc, sqlite3_value **argv)
{
	sqlite3_value *copy0 = NULL, *copy1 = NULL;
	const uint8_t *haystack, *needle;
	int typeHaystack, typeNeedle, nHaystack, nNeedle, isText, answer = 1;

	(void)argc;
	typeHaystack = sqlite3_value_type(argv[0]);
	typeNeedle = sqlite3_value_type(argv[1]);
	if (typeHaystack == SQLITE_NULL || typeNeedle == SQLITE_NULL) {
		return;
	}
	nHaystack = sqlite3_value_bytes(argv[0]);
	nNeedle = sqlite3_value_bytes(argv[1]);
	if (nNeedle > 0) {
		size_t at;

		if (typeHaystack == SQLITE_BLOB && typeNeedle == SQLITE_BLOB) {
			haystack = sqlite3_value_blob(argv[0]);
			needle = sqlite3_value_blob(argv[1]);
			isText = 0;
		} else if (typeHaystack != SQLITE_BLOB && typeNeedle != SQLITE_BLOB) {
			haystack = sqlite3_value_text(argv[0]);
			needle = sqlite3_value_text(argv[1]);
			isText = 1;
		} else {
			/* a BLOB and a non-BLOB: both as text, on copies (SQLite's way) */
			copy0 = sqlite3_value_dup(argv[0]);
			haystack = sqlite3_value_text(copy0);
			if (haystack == NULL) {
				goto noMemory;
			}
			nHaystack = sqlite3_value_bytes(copy0);
			copy1 = sqlite3_value_dup(argv[1]);
			needle = sqlite3_value_text(copy1);
			if (needle == NULL) {
				goto noMemory;
			}
			nNeedle = sqlite3_value_bytes(copy1);
			isText = 1;
		}
		if (needle == NULL || (nHaystack != 0 && haystack == NULL)) {
			goto noMemory;
		}
		if (nNeedle > nHaystack) {
			answer = 0;
		} else if (isText && (needle[0] & 0xC0) == 0x80) {
			/* SQLite compares at the first byte, then only at bytes that
			   start a character: such a needle matches at the first byte or
			   nowhere */
			answer = memcmp(haystack, needle, (size_t)nNeedle) == 0;
		} else {
			sl_needle nd;

			needleInit(&nd, needle, (size_t)nNeedle);
			at = needleFind(&nd, haystack, (size_t)nHaystack);
			if (at == (size_t)nHaystack) {
				answer = 0;
			} else if (!isText) {
				answer = (int)at + 1;
			} else {
				size_t i;

				for (i = 1; i <= at; i++) {
					answer += (haystack[i] & 0xC0) != 0x80;
				}
			}
		}
	}
	sqlite3_result_int(context, answer);
done:
	sqlite3_value_free(copy0);
	sqlite3_value_free(copy1);
	return;
noMemory:
	sqlite3_result_error_nomem(context);
	goto done;
}

static void
replaceFunction(sqlite3_context *context, int argc, sqlite3_value **argv)
{
	const uint8_t *s, *pattern, *replacement;
	size_t ns, np, nr, at, from, matches = 0, j = 0;
	int64_t limit, outBytes;
	uint8_t *out;
	sl_needle nd;

	(void)argc;
	s = sqlite3_value_text(argv[0]);
	if (s == NULL) {
		return;
	}
	ns = (size_t)sqlite3_value_bytes(argv[0]);
	pattern = sqlite3_value_text(argv[1]);
	if (pattern == NULL) {
		return;          /* NULL (or no memory, which SQLite has recorded) */
	}
	if (pattern[0] == 0) {
		sqlite3_result_text64(context, (const char *)s, (sqlite3_uint64)ns, SQLITE_TRANSIENT, SQLITE_UTF8);
		return;
	}
	np = (size_t)sqlite3_value_bytes(argv[1]);
	replacement = sqlite3_value_text(argv[2]);
	if (replacement == NULL) {
		return;
	}
	nr = (size_t)sqlite3_value_bytes(argv[2]);
	limit = sqlite3_limit(sqlite3_context_db_handle(context), SQLITE_LIMIT_LENGTH, -1);
	if ((int64_t)ns + 1 > limit) {           /* SQLite's first allocation is ns + 1 bytes */
		sqlite3_result_error_toobig(context);
		return;
	}
	needleInit(&nd, pattern, np);
	for (from = 0; (at = from + needleFind(&nd, s + from, ns - from)) < ns; from = at + np) {
		matches++;
	}
	outBytes = (int64_t)ns + (int64_t)matches * ((int64_t)nr - (int64_t)np);
	if (nr > np && outBytes > limit) {
		sqlite3_result_error_toobig(context);
		return;
	}
	out = sqlite3_malloc64((sqlite3_uint64)outBytes + 1);
	if (out == NULL) {
		sqlite3_result_error_nomem(context);
		return;
	}
	for (from = 0; matches > 0 && (at = from + needleFind(&nd, s + from, ns - from)) < ns; from = at + np) {
		memcpy(out + j, s + from, at - from);
		j += at - from;
		memcpy(out + j, replacement, nr);
		j += nr;
	}
	memcpy(out + j, s + from, ns - from);
	j += ns - from;
	out[j] = 0;
	sqlite3_result_text64(context, (const char *)out, (sqlite3_uint64)j, sqlite3_free, SQLITE_UTF8);
}

SL_API int
sl_register_functions(sqlite3 *db)
{
	const int flags = SQLITE_UTF8 | SQLITE_DETERMINISTIC | SQLITE_INNOCUOUS;
	int rc = sqlite3_create_function_v2(db, "instr", 2, flags, NULL, instrFunction, NULL, NULL, NULL);

	if (rc == SQLITE_OK) {
		rc = sqlite3_create_function_v2(db, "replace", 3, flags, NULL, replaceFunction, NULL, NULL, NULL);
	}
	return rc;
}
