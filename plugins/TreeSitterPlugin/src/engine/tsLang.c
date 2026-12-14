/* tsLang.c -- bundled language registry for TreeSitterPlugin (17 languages). */

#include <string.h>

#include "tsInternal.h"
#include "ts_highlights_gen.h"

extern const TSLanguage *tree_sitter_json(void);
extern const TSLanguage *tree_sitter_c(void);
extern const TSLanguage *tree_sitter_javascript(void);
extern const TSLanguage *tree_sitter_python(void);
extern const TSLanguage *tree_sitter_smalltalk(void);
extern const TSLanguage *tree_sitter_pharo_smalltalk(void);
extern const TSLanguage *tree_sitter_html(void);
extern const TSLanguage *tree_sitter_css(void);
extern const TSLanguage *tree_sitter_rust(void);
extern const TSLanguage *tree_sitter_sql(void);
extern const TSLanguage *tree_sitter_toml(void);
extern const TSLanguage *tree_sitter_yaml(void);
extern const TSLanguage *tree_sitter_bash(void);
extern const TSLanguage *tree_sitter_markdown(void);
extern const TSLanguage *tree_sitter_markdown_inline(void);
extern const TSLanguage *tree_sitter_typescript(void);
extern const TSLanguage *tree_sitter_tsx(void);

static ts_lang_desc g_runtime_langs[17];
static int g_langs_inited = 0;

TS_ENG_API void
ts_lang_init(void)
{
	uint32_t i = 0;
	if (g_langs_inited) {
		return;
	}
#define TS_REG(lname, cfn, hl) do { \
	g_runtime_langs[i].name = (lname); \
	g_runtime_langs[i].fn = (cfn); \
	g_runtime_langs[i].highlights = (ts_highlights_##hl); \
	g_runtime_langs[i].highlights_len = (ts_highlights_##hl##_len); \
	i++; \
} while (0)

	TS_REG("json",            tree_sitter_json,            json);
	TS_REG("c",               tree_sitter_c,               c);
	TS_REG("javascript",      tree_sitter_javascript,      javascript);
	TS_REG("python",          tree_sitter_python,          python);
	TS_REG("smalltalk",       tree_sitter_smalltalk,       smalltalk);
	TS_REG("tonel",           tree_sitter_pharo_smalltalk, tonel);
	TS_REG("html",            tree_sitter_html,            html);
	TS_REG("css",             tree_sitter_css,             css);
	TS_REG("rust",            tree_sitter_rust,            rust);
	TS_REG("sql",             tree_sitter_sql,             sql);
	TS_REG("toml",            tree_sitter_toml,            toml);
	TS_REG("yaml",            tree_sitter_yaml,            yaml);
	TS_REG("bash",            tree_sitter_bash,            bash);
	TS_REG("markdown",        tree_sitter_markdown,        markdown);
	TS_REG("markdown_inline", tree_sitter_markdown_inline, markdown_inline);
	TS_REG("typescript",      tree_sitter_typescript,      typescript);
	TS_REG("tsx",             tree_sitter_tsx,             tsx);
#undef TS_REG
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
