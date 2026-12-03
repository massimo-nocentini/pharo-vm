/* speedtest1-shim.c -- links SQLite 3.54.1's test/speedtest1.c against the
 * plugin's sqlite3.c (lane speedtest1 of tests/run-c-tests.sh): speedtest1
 * calls the deprecated sqlite3_trace() for --trace only, which
 * SQLITE_OMIT_DEPRECATED leaves out of the plugin's build.  The lane never
 * passes --trace; this stub only satisfies the linker.
 */

#include "sqlite3.h"

void *
sqlite3_trace(sqlite3 *db, void (*callback)(void *, const char *), void *arg)
{
	(void)db;
	(void)callback;
	(void)arg;
	return 0;
}
