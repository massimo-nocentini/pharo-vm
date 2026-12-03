/* slEngine.c -- the SQLitePlugin's engine: the module's life cycle (sl_init,
 * sl_shutdown) and what primitiveInfo answers (sl_info).  Statistics, the
 * heap limit primitive and the typed configuration wrappers of SPEC 3.4
 * (rule R10: the only file that names sqlite3_db_config, sqlite3_config and
 * sqlite3session_object_config) come with work packages 2 to 6.
 *
 * sl_init, once per load: sqlite3_initialize(), then the process-wide hard
 * heap limit at its cap (1 GiB natively, 64 MiB on Emscripten, SPEC 3.9:
 * over it SQLite answers SQLITE_NOMEM), and the host of the build that the
 * glue detected (SPEC 3.13).  No signal handler is installed (SPEC section
 * 10, Q5).  sqlite3_config is never called after sqlite3_initialize.
 *
 * sl_shutdown, at unload only (it never runs at exit): sqlite3_shutdown(),
 * which the next load undoes with sqlite3_initialize.  The close cascade of
 * every open connection (SPEC 3.5) comes before it from work package 2 on.
 */

#include <string.h>

#include "slPrivate.h"

#ifndef PHARO_SQLITE_VERSION	/* cmake/plugins.cmake gives the pin */
# define PHARO_SQLITE_VERSION "3.54.1"
#endif

SL_API int sl_host = SL_HOST_NATIVE;

static int initialised;
static uint64_t loadSeed;	/* the handle nonce and generations of slTable.c (work package 2) */

SL_API int
sl_init(uint64_t seed, int host)
{
	int rc;

	if (initialised) {
		return 0;
	}
	if ((rc = sqlite3_initialize()) != SQLITE_OK) {
		return rc;
	}
	sqlite3_hard_heap_limit64(SL_HEAP_CAP);
	sl_host = host == SL_HOST_NODE || host == SL_HOST_WEB ? host : SL_HOST_NATIVE;
	loadSeed = seed;
	initialised = 1;
	return 0;
}

SL_API void
sl_shutdown(void)
{
	if (!initialised) {
		return;
	}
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
	(void)loadSeed;
}
