/* slPrivate.h -- declarations shared by the engine files of the SQLitePlugin
 * (src/engine/sl*.c).  The only header of the plugin that includes sqlite3.h
 * (rule R2): the amalgamation directory comes first on the include path
 * (cmake/sqlite.cmake), with the compile options of pharo_sqlite, so the
 * engine sees the API sqlite3.c was compiled with.
 */

#ifndef SL_PRIVATE_H
#define SL_PRIVATE_H

#include "slEngine.h"
#include "sqlite3.h"

/* Defaults and caps per platform (SPEC 2.5, 3.8, 3.9, 3.10.1; section 10) */
#define SL_PROGRESS_PERIOD    1000                       /* VM opcodes per progress callback */
#define SL_DEFAULT_ROWS       256u
#define SL_MAX_ROWS           4096u
#define SL_DEFAULT_BYTE_CAP   (UINT64_C(1) << 20)
#define SL_MAX_HANDLES        (UINT64_C(1) << 20)
#ifdef __EMSCRIPTEN__
# define SL_PLATFORM          "emscripten"
# define SL_TIME_SLICE_MS     20u
# define SL_HEAP_CAP          (INT64_C(64) << 20)        /* the C heap never shrinks there */
# define SL_CAP_LENGTH        (INT64_C(32) << 20)
# define SL_CAP_SQL_LENGTH    (INT64_C(4) << 20)
# define SL_CAP_EXPR_DEPTH    INT64_C(250)               /* 998 chained views need 800-850 KB of V8 stack */
# define SL_CAP_LIKE_PATTERN  INT64_C(100)               /* section 10, Q6 */
#else
# define SL_PLATFORM          "native"
# define SL_TIME_SLICE_MS     50u
# define SL_HEAP_CAP          (INT64_C(1) << 30)
# define SL_CAP_LENGTH        (INT64_C(256) << 20)
# define SL_CAP_SQL_LENGTH    (INT64_C(16) << 20)
# define SL_CAP_EXPR_DEPTH    INT64_C(1000)
# define SL_CAP_LIKE_PATTERN  INT64_C(200)               /* section 10, Q6 */
#endif

/* One row per plugin limit index (slEngine.h): SQLite's SQLITE_LIMIT_*, the
   cap the plugin clamps every value to, and the value set at every open
   (the cap, but ATTACHED 0: hardening, SPEC 3.6).  Defined in slConn.c. */
typedef struct {
	int sqliteId;
	int64_t cap;
	int64_t atOpen;
} sl_limit_row;
SL_API extern const sl_limit_row sl_limit_table[SL_LIMIT_COUNT];

/* The host given to sl_init (SL_HOST_*) */
SL_API extern int sl_host;

#endif /* SL_PRIVATE_H */
