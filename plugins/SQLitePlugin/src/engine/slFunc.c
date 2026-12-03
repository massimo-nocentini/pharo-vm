/* slFunc.c -- the C authorizer of the SQLitePlugin's engine (SPEC 3.15),
 * registered on every connection at open; it never calls the image.
 * Section 10 (Q6) keeps SQLite's built-in LIKE and GLOB; the linear-time
 * instr and replace of SPEC 3.15 come with work package 4.
 *
 * SQLITE_OK for every action except:
 *   - PRAGMA hard_heap_limit, soft_heap_limit, mmap_size and writable_schema
 *     (any value, any schema; names compared without case): SQLITE_DENY, so
 *     the statement fails to prepare with 23 SQLITE_AUTH.  SQL could
 *     otherwise lower the process-wide heap limit for every connection
 *     (CS-M13); mmap is compiled out (SQLITE_MAX_MMAP_SIZE=0) and DEFENSIVE
 *     guards the schema, so the last two are belt and braces.
 *   - ATTACH while the connection's ATTACHED value is 0 (the default at
 *     open, section 10 Q2), unless the filename is '' (a temporary database:
 *     plain VACUUM attaches one internally, so VACUUM keeps working while
 *     ATTACH of a file and VACUUM INTO are refused; slConn.c keeps SQLite's
 *     own limit at >= 1 for that);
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

	(void)arg2;
	(void)dbName;
	(void)trigger;
	switch (action) {
	case SQLITE_PRAGMA:
		if (arg1 != NULL
		    && (sqlite3_stricmp(arg1, "hard_heap_limit") == 0 || sqlite3_stricmp(arg1, "soft_heap_limit") == 0
		        || sqlite3_stricmp(arg1, "mmap_size") == 0 || sqlite3_stricmp(arg1, "writable_schema") == 0)) {
			return SQLITE_DENY;
		}
		return SQLITE_OK;
	case SQLITE_ATTACH:
		if (arg1 != NULL && arg1[0] == 0) {
			return SQLITE_OK;          /* a temporary database (VACUUM's own) */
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
