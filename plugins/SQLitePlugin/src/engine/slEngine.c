/* slEngine.c -- the SQLitePlugin's engine: the module's life cycle (sl_init,
 * sl_shutdown), what primitiveInfo and primitiveStatistics answer (sl_info,
 * sl_stats), the hard heap limit (sl_set_heap_limit) and the typed
 * configuration wrappers of SPEC 3.4: this is the only file that names
 * sqlite3_db_config, sqlite3_config and sqlite3session_object_config (rule
 * R10), so that no call passes a bare int where SQLite reads a pointer (in
 * wasm64 a variadic int takes 4 bytes and SQLite reads 8).
 *
 * sl_init, once per load: sqlite3_initialize(), then the process-wide hard
 * heap limit at its cap (1 GiB natively, 64 MiB on Emscripten, SPEC 3.9:
 * over it SQLite answers SQLITE_NOMEM), the host of the build that the glue
 * detected (SPEC 3.13), and the handle table's nonce from the seed.  No
 * signal handler is installed (SPEC section 10, Q5).  sqlite3_config is
 * never called after sqlite3_initialize (it would answer SQLITE_MISUSE);
 * test builds wrap SQLite's allocator before it, to force failures.
 *
 * sl_shutdown, at unload only (it never runs at exit): every connection is
 * closed with its cascade (SPEC 3.5), the table is freed, then
 * sqlite3_shutdown(), which the next load undoes with sqlite3_initialize.
 */

#include <string.h>

#include "slPrivate.h"

#ifndef PHARO_SQLITE_VERSION	/* cmake/plugins.cmake gives the pin */
# define PHARO_SQLITE_VERSION "3.54.1"
#endif

SL_API int sl_host = SL_HOST_NATIVE;
SL_API uint64_t sl_stat[SL_STAT_SLOTS];
#ifdef SL_TESTING
SL_API unsigned sl_depth, sl_nested;
#endif

static int initialised;


/*** Typed wrappers (rule R10) ***/

SL_API int
sl_db_config_int(sqlite3 *db, int op, int value, int *out)
{
	return sqlite3_db_config(db, op, (int)value, (int *)out);
}

SL_API int
sl_session_config_int(sqlite3_session *session, int op, int *value)
{
	return sqlite3session_object_config(session, op, (void *)value);
}


#ifdef SL_TESTING
/*** A failing allocator for the tests: SQLite's own, with the n-th call
     of xMalloc or xRealloc answering NULL when armed ***/

static sqlite3_mem_methods original;
static int failCountdown, failSticky, failing;

static int
shouldFail(void)
{
	if (failing) {
		return 1;
	}
	if (failCountdown > 0 && --failCountdown == 0) {
		failing = failSticky;
		return 1;
	}
	return 0;
}

static void *
testMalloc(int n)
{
	return shouldFail() ? NULL : original.xMalloc(n);
}

static void *
testRealloc(void *p, int n)
{
	return shouldFail() ? NULL : original.xRealloc(p, n);
}

SL_API void
sl_test_force_alloc_failure(int n, int sticky)
{
	failCountdown = n;
	failSticky = sticky;
	failing = 0;
}

SL_API unsigned
sl_test_reentrancy_check(void)
{
	return sl_nested;
}

static void
installTestAllocator(void)
{
	static int installed;
	sqlite3_mem_methods m;

	if (installed) {
		return;
	}
	if (sqlite3_config(SQLITE_CONFIG_GETMALLOC, (sqlite3_mem_methods *)&original) != SQLITE_OK) {
		return;
	}
	m = original;
	m.xMalloc = testMalloc;
	m.xRealloc = testRealloc;
	if (sqlite3_config(SQLITE_CONFIG_MALLOC, (sqlite3_mem_methods *)&m) == SQLITE_OK) {
		installed = 1;
	}
}
#endif


/*** The module ***/

SL_API int
sl_init(uint64_t seed, int host)
{
	int rc;

	if (initialised) {
		return 0;
	}
#ifdef SL_TESTING
	installTestAllocator();
#endif
	if ((rc = sqlite3_initialize()) != SQLITE_OK) {
		return rc;
	}
	sqlite3_hard_heap_limit64(SL_HEAP_CAP);
	sl_host = host == SL_HOST_NODE || host == SL_HOST_WEB ? host : SL_HOST_NATIVE;
	sl_table_init(seed);
	initialised = 1;
	return 0;
}

SL_API void
sl_shutdown(void)
{
	if (!initialised) {
		return;
	}
	sl_release_all();
	sl_table_free();
	sl_stmt_shutdown();
	sqlite3_shutdown();
	initialised = 0;
}

SL_API const char *
sl_compile_option(int index)
{
	return index < 0 ? NULL : sqlite3_compileoption_get(index);
}

SL_API void
sl_info(sl_info_t *out)
{
	sqlite3_vfs *vfs;
	int i;

	if (!initialised) {
		sl_init(0, sl_host);
	}
	memset(out, 0, sizeof *out);
	out->protocol = SL_PROTOCOL;
	out->pluginVersion = SL_PLUGIN_VERSION;
	out->sqliteVersion = sqlite3_libversion();
	out->sourceId = sqlite3_sourceid();
	out->platform = SL_PLATFORM;
	switch (sl_host) {
	case SL_HOST_NODE: out->host = "node"; out->persistence = "noFsync"; break;
	case SL_HOST_WEB: out->host = "web"; out->persistence = "onImageSave"; break;
	default: out->host = "native"; out->persistence = "durable"; break;
	}
	out->threadsafe = sqlite3_threadsafe();
	for (i = 0; sqlite3_compileoption_get(i) != NULL; i++) {
	}
	out->compileOptions = i;
	out->progressPeriod = SL_PROGRESS_PERIOD;
	out->defaultRows = SL_DEFAULT_ROWS;
	out->maxRows = SL_MAX_ROWS;
	out->defaultByteCap = SL_DEFAULT_BYTE_CAP;
	out->timeSliceMs = SL_TIME_SLICE_MS;
	out->heapCap = SL_HEAP_CAP;
	out->heapLimit = sqlite3_hard_heap_limit64(-1);
	for (i = 0; i < SL_LIMIT_COUNT; i++) {
		out->limitCaps[i] = sl_limit_table[i].cap;
		out->limitsAtOpen[i] = sl_limit_table[i].atOpen;
	}
	out->maxHandles = SL_MAX_HANDLES;
	vfs = sqlite3_vfs_find(NULL);
	out->defaultVfs = vfs != NULL && vfs->zName != NULL ? vfs->zName : "";
}

SL_API void
sl_stats(uint64_t out[SL_STAT_SLOTS])
{
	uint32_t i;
	sqlite3_int64 used = sqlite3_memory_used(), high = sqlite3_memory_highwater(0);

	memcpy(out, sl_stat, sizeof sl_stat);
	for (i = 0; i < SL_KINDS; i++) {
		out[SL_STAT_CONNECTIONS + i] = 0;
	}
	for (i = 0; i < sl_slot_count; i++) {
		if (sl_slots[i].live) {
			out[SL_STAT_CONNECTIONS + sl_slots[i].kind]++;
		}
	}
	out[SL_STAT_MEMORY_USED] = (uint64_t)(used < 0 ? 0 : used);
	out[SL_STAT_MEMORY_HIGHWATER] = (uint64_t)(high < 0 ? 0 : high);
}

SL_API int64_t
sl_set_heap_limit(int64_t bytes)
{
	int64_t previous;

	if (bytes < 0) {       /* sqlite3_hard_heap_limit64(< 0) would only query */
		return SL_E_OPTION;
	}
	previous = sqlite3_hard_heap_limit64(-1);
	bytes = bytes == 0 || bytes > SL_HEAP_CAP ? SL_HEAP_CAP : bytes;
	sqlite3_hard_heap_limit64(bytes);
	/* the hard limit lowers SQLite's soft limit and never raises it again:
	   kept equal, else a lowered then restored limit leaves page caches
	   and the sorter at the lowered size for the rest of the process */
	sqlite3_soft_heap_limit64(bytes);
	return previous;
}


/*** The glue's C buffers (SPEC 3.9: they come from SQLite's allocator, so
     the hard heap limit counts them; the glue itself never calls malloc,
     rule R1).  sl_free (slStmt.c) gives them back. ***/

SL_API void *
sl_alloc(size_t n)
{
	return n > (size_t)INT64_MAX ? NULL : sqlite3_malloc64(n == 0 ? 1 : (sqlite3_uint64)n);
}

SL_API int
sl_text_utf8(const void *units, size_t n, int enc, uint8_t **out, size_t *bytes)
{
	int64_t size;
	size_t bad = 0;
	uint8_t *buffer;

	*out = NULL;
	*bytes = 0;
	if (units == NULL && n != 0) {
		return SL_E_OPTION;
	}
	switch (enc) {
	case SL_ENC_UTF8:
		size = (int64_t)n;
		break;
	case SL_ENC_LATIN1:
		size = (int64_t)sl_utf8_size_latin1(units, n);
		break;
	case SL_ENC_UTF32:
		if ((size = sl_utf8_size_wide(units, n, &bad)) < 0) {
			return SL_BAD_VALUE;
		}
		break;
	default:
		return SL_E_OPTION;
	}
	if ((buffer = sl_alloc((size_t)size + 1)) == NULL) {
		return SQLITE_NOMEM;
	}
	if (enc == SL_ENC_UTF8) {
		if (n != 0) {
			memcpy(buffer, units, n);
		}
	} else if (enc == SL_ENC_LATIN1) {
		sl_utf8_encode_latin1(units, n, buffer);
	} else {
		sl_utf8_encode_wide(units, n, buffer);
	}
	buffer[size] = 0;
	*out = buffer;
	*bytes = (size_t)size;
	return 0;
}
