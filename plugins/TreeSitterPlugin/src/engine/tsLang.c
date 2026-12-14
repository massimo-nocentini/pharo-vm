/* tsLang.c -- bundled language registry for TreeSitterPlugin. */

#include <string.h>

#include "tsInternal.h"
#include "ts_highlights_gen.h"

extern const TSLanguage *tree_sitter_json(void);
extern const TSLanguage *tree_sitter_c(void);
extern const TSLanguage *tree_sitter_javascript(void);
extern const TSLanguage *tree_sitter_python(void);

static const ts_lang_desc g_langs[] = {
	{ "json",       tree_sitter_json,       ts_highlights_json,       0u },
	{ "c",          tree_sitter_c,          ts_highlights_c,          0u },
	{ "javascript", tree_sitter_javascript, ts_highlights_javascript, 0u },
	{ "python",     tree_sitter_python,     ts_highlights_python,     0u },
};

static ts_lang_desc g_runtime_langs[sizeof(g_langs) / sizeof(g_langs[0])];
static int g_langs_inited = 0;

TS_ENG_API void
ts_lang_init(void)
{
	if (g_langs_inited) {
		return;
	}
	g_runtime_langs[0] = g_langs[0];
	g_runtime_langs[0].highlights_len = ts_highlights_json_len;
	g_runtime_langs[1] = g_langs[1];
	g_runtime_langs[1].highlights_len = ts_highlights_c_len;
	g_runtime_langs[2] = g_langs[2];
	g_runtime_langs[2].highlights_len = ts_highlights_javascript_len;
	g_runtime_langs[3] = g_langs[3];
	g_runtime_langs[3].highlights_len = ts_highlights_python_len;
	g_langs_inited = 1;
}

TS_ENG_API uint32_t
ts_lang_count(void)
{
	ts_lang_init();
	return (uint32_t)(sizeof(g_runtime_langs) / sizeof(g_runtime_langs[0]));
}

TS_ENG_API const ts_lang_desc *
ts_lang_at(uint32_t id)
{
	ts_lang_init();
	if (id >= ts_lang_count()) {
		return NULL;
	}
	return &g_runtime_langs[id];
}

TS_ENG_API int
ts_lang_find(const char *name, size_t len, uint32_t *out_id)
{
	uint32_t i;
	uint32_t count = ts_lang_count();

	if (name == NULL || len == 0) {
		return TS_E_NOT_FOUND;
	}
	for (i = 0; i < count; i++) {
		size_t nlen = strlen(g_runtime_langs[i].name);
		if (nlen == len && memcmp(g_runtime_langs[i].name, name, len) == 0) {
			*out_id = i;
			return 0;
		}
	}
	return TS_E_NOT_FOUND;
}
