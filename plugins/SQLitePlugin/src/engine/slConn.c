/* slConn.c -- connections of the SQLitePlugin's engine.  Work package 2 adds
 * open, hardening, the URI checks, the clamps, the limits and db-config
 * tables' use, the sl_conn block, the busy and progress handlers and the close
 * cascade (SPEC 3.3, 3.5, 3.6, 3.8).
 *
 * Here already: the plugin's limit indices mapped to SQLite's by name (SPEC
 * 3.10.3, 3.10.4), with the cap each value is clamped to and the value set
 * at every open (SPEC 2.5; section 10: LIKE_PATTERN_LENGTH 200 natively, 100
 * on Emscripten; ATTACHED 0 at open, raised only by allowAttach:, cap 10).
 * The caps not lowered by the plugin are SQLite's compile-time maxima.
 */

#include "slPrivate.h"

SL_API const sl_limit_row sl_limit_table[SL_LIMIT_COUNT] = {
	/* SL_LIMIT_LENGTH */              { SQLITE_LIMIT_LENGTH, SL_CAP_LENGTH, SL_CAP_LENGTH },
	/* SL_LIMIT_SQL_LENGTH */          { SQLITE_LIMIT_SQL_LENGTH, SL_CAP_SQL_LENGTH, SL_CAP_SQL_LENGTH },
	/* SL_LIMIT_COLUMN */              { SQLITE_LIMIT_COLUMN, 2000, 2000 },
	/* SL_LIMIT_EXPR_DEPTH */          { SQLITE_LIMIT_EXPR_DEPTH, SL_CAP_EXPR_DEPTH, SL_CAP_EXPR_DEPTH },
	/* SL_LIMIT_COMPOUND_SELECT */     { SQLITE_LIMIT_COMPOUND_SELECT, 500, 500 },
	/* SL_LIMIT_VDBE_OP */             { SQLITE_LIMIT_VDBE_OP, 250000000, 250000000 },
	/* SL_LIMIT_FUNCTION_ARG */        { SQLITE_LIMIT_FUNCTION_ARG, 1000, 1000 },
	/* SL_LIMIT_ATTACHED */            { SQLITE_LIMIT_ATTACHED, 10, 0 },
	/* SL_LIMIT_LIKE_PATTERN_LENGTH */ { SQLITE_LIMIT_LIKE_PATTERN_LENGTH, SL_CAP_LIKE_PATTERN, SL_CAP_LIKE_PATTERN },
	/* SL_LIMIT_VARIABLE_NUMBER */     { SQLITE_LIMIT_VARIABLE_NUMBER, 32766, 32766 },
	/* SL_LIMIT_TRIGGER_DEPTH */       { SQLITE_LIMIT_TRIGGER_DEPTH, 1000, 1000 },
	/* SL_LIMIT_SCHEMA */              { SQLITE_LIMIT_SCHEMA, 10000000, 10000000 },
	/* SL_LIMIT_TRIGGER_STEPS */       { SQLITE_LIMIT_TRIGGER_STEPS, 65000, 65000 },
	/* SL_LIMIT_PARSER_DEPTH */        { SQLITE_LIMIT_PARSER_DEPTH, 2500, 2500 }
};
