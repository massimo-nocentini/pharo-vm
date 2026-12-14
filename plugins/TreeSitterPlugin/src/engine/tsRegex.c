/* tsRegex.c -- bounded, linear-time Thompson NFA regex matcher for tree-sitter
 * query predicates (#match? / #not-match?).
 *
 * Zero dynamic allocation, zero backtracking (immune to ReDoS), bounded
 * recursion depth during compilation.  Supports:
 *   literals, '.', '^', '$', character classes '[a-z_]' / '[^...]',
 *   escapes (\d, \D, \w, \W, \s, \S, \n, \r, \t, and literal escapes),
 *   grouping '(...)' / '(?:...)', alternation '|', quantifiers '*', '+', '?'.
 *
 * Returns:
 *    1  if pattern matches anywhere in text
 *    0  if pattern does not match
 *   -1  if pattern is invalid or exceeds NFA state/class/depth bounds
 */

#include <string.h>

#include "tsInternal.h"

#define RX_MAX_STATES  2048u
#define RX_MAX_CLASSES 64u
#define RX_MAX_DEPTH   32u
#define RX_NONE        0xFFFFu

enum {
	RX_OP_MATCH = 0,
	RX_OP_SPLIT,
	RX_OP_LIT,
	RX_OP_ANY,
	RX_OP_CLASS,
	RX_OP_BOL,
	RX_OP_EOL
};

typedef struct rx_state {
	uint8_t op;
	uint8_t arg;     /* literal byte or class index */
	uint16_t out1;
	uint16_t out2;
} rx_state;

typedef struct rx_nfa {
	rx_state states[RX_MAX_STATES];
	uint32_t classes[RX_MAX_CLASSES][8]; /* 256-bit bitmap per class */
	uint16_t nstates;
	uint16_t nclasses;
	const char *pat;
	size_t pat_len;
	size_t pos;
	uint32_t depth;
	int err;
} rx_nfa;

typedef struct rx_frag {
	uint16_t start;
	uint16_t end;   /* single dangling exit state (always stitched via out1/out2 == RX_NONE) */
} rx_frag;

static void
cls_set(uint32_t bits[8], uint8_t ch)
{
	bits[ch >> 5] |= (1u << (ch & 31u));
}

static int
cls_test(const uint32_t bits[8], uint8_t ch)
{
	return (bits[ch >> 5] & (1u << (ch & 31u))) != 0u;
}

static void
cls_add_builtin(uint32_t bits[8], char code)
{
	int c;
	for (c = 0; c < 256; c++) {
		int m = 0;
		switch (code) {
		case 'd': m = (c >= '0' && c <= '9'); break;
		case 'D': m = !(c >= '0' && c <= '9'); break;
		case 'w': m = ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'); break;
		case 'W': m = !((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'); break;
		case 's': m = (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'); break;
		case 'S': m = !(c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v'); break;
		default: break;
		}
		if (m) cls_set(bits, (uint8_t)c);
	}
}

static uint16_t
emit_state(rx_nfa *r, uint8_t op, uint8_t arg, uint16_t out1, uint16_t out2)
{
	uint16_t id;
	if (r->err || r->nstates >= RX_MAX_STATES) {
		r->err = 1;
		return RX_NONE;
	}
	id = r->nstates++;
	r->states[id].op = op;
	r->states[id].arg = arg;
	r->states[id].out1 = out1;
	r->states[id].out2 = out2;
	return id;
}

static int
alloc_class(rx_nfa *r, uint32_t bits[8])
{
	uint16_t id;
	if (r->err || r->nclasses >= RX_MAX_CLASSES) {
		r->err = 1;
		return -1;
	}
	id = r->nclasses++;
	memcpy(r->classes[id], bits, sizeof(r->classes[id]));
	return (int)id;
}

/* Stitch all dangling RX_NONE exits of frag.end to target (every frag we build
 * has a single exit node `end` whose out1 == RX_NONE). */
static void
patch_end(rx_nfa *r, uint16_t end_id, uint16_t target)
{
	if (r->err || end_id == RX_NONE) return;
	r->states[end_id].out1 = target;
}

static rx_frag parse_alt(rx_nfa *r);

static int
parse_escape_char(rx_nfa *r, uint8_t *out_ch)
{
	char c;
	if (r->pos >= r->pat_len) {
		r->err = 1;
		return 0;
	}
	c = r->pat[r->pos++];
	switch (c) {
	case 'n': *out_ch = '\n'; return 1;
	case 'r': *out_ch = '\r'; return 1;
	case 't': *out_ch = '\t'; return 1;
	case 'f': *out_ch = '\f'; return 1;
	case 'v': *out_ch = '\v'; return 1;
	case 'd': case 'D': case 'w': case 'W': case 's': case 'S':
		return -c; /* builtin class code */
	default:
		/* Reject unsupported alphanumeric/backref escapes (\b, \x, \u, \p, \1...)
		 * rather than silently matching a literal ASCII letter. */
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
			r->err = 1;
			return 0;
		}
		*out_ch = (uint8_t)c;
		return 1;
	}
}

static rx_frag
parse_class(rx_nfa *r)
{
	uint32_t bits[8];
	int neg = 0;
	int first = 1;
	int cid;
	rx_frag f = { RX_NONE, RX_NONE };

	memset(bits, 0, sizeof(bits));
	if (r->pos < r->pat_len && r->pat[r->pos] == '^') {
		neg = 1;
		r->pos++;
	}
	while (r->pos < r->pat_len) {
		uint8_t lo = 0;
		char ch = r->pat[r->pos];
		if (ch == ']' && !first) {
			r->pos++;
			if (neg) {
				int i;
				for (i = 0; i < 8; i++) bits[i] = ~bits[i];
			}
			cid = alloc_class(r, bits);
			if (cid < 0) return f;
			f.start = emit_state(r, RX_OP_CLASS, (uint8_t)cid, RX_NONE, RX_NONE);
			f.end = f.start;
			return f;
		}
		first = 0;
		if (ch == '\\') {
			int kind;
			r->pos++;
			kind = parse_escape_char(r, &lo);
			if (kind == 0) return f;
			if (kind < 0) {
				cls_add_builtin(bits, (char)(-kind));
				continue;
			}
		} else {
			lo = (uint8_t)ch;
			r->pos++;
		}
		/* Check range a-z */
		if (r->pos + 1 < r->pat_len && r->pat[r->pos] == '-' && r->pat[r->pos + 1] != ']') {
			uint8_t hi = 0;
			int c;
			r->pos++; /* consume '-' */
			if (r->pat[r->pos] == '\\') {
				int kind;
				r->pos++;
				kind = parse_escape_char(r, &hi);
				if (kind <= 0) {
					r->err = 1;
					return f;
				}
			} else {
				hi = (uint8_t)r->pat[r->pos++];
			}
			if (hi < lo) {
				r->err = 1;
				return f;
			}
			for (c = (int)lo; c <= (int)hi; c++) {
				cls_set(bits, (uint8_t)c);
			}
		} else {
			cls_set(bits, lo);
		}
	}
	r->err = 1;
	return f;
}

static rx_frag
parse_atom(rx_nfa *r)
{
	rx_frag f = { RX_NONE, RX_NONE };
	char c;

	if (r->err || r->pos >= r->pat_len) {
		return f;
	}
	c = r->pat[r->pos];
	if (c == '(') {
		r->pos++;
		if (r->depth >= RX_MAX_DEPTH) {
			r->err = 1;
			return f;
		}
		if (r->pos + 1 < r->pat_len && r->pat[r->pos] == '?' && r->pat[r->pos + 1] == ':') {
			r->pos += 2;
		}
		r->depth++;
		f = parse_alt(r);
		r->depth--;
		if (r->err || r->pos >= r->pat_len || r->pat[r->pos] != ')') {
			r->err = 1;
			return f;
		}
		r->pos++;
		return f;
	}
	if (c == '[') {
		r->pos++;
		return parse_class(r);
	}
	if (c == '.') {
		r->pos++;
		f.start = emit_state(r, RX_OP_ANY, 0, RX_NONE, RX_NONE);
		f.end = f.start;
		return f;
	}
	if (c == '^') {
		r->pos++;
		f.start = emit_state(r, RX_OP_BOL, 0, RX_NONE, RX_NONE);
		f.end = f.start;
		return f;
	}
	if (c == '$') {
		r->pos++;
		f.start = emit_state(r, RX_OP_EOL, 0, RX_NONE, RX_NONE);
		f.end = f.start;
		return f;
	}
	if (c == '\\') {
		uint8_t ch = 0;
		int kind;
		r->pos++;
		kind = parse_escape_char(r, &ch);
		if (kind == 0) return f;
		if (kind < 0) {
			uint32_t bits[8];
			int cid;
			memset(bits, 0, sizeof(bits));
			cls_add_builtin(bits, (char)(-kind));
			cid = alloc_class(r, bits);
			if (cid < 0) return f;
			f.start = emit_state(r, RX_OP_CLASS, (uint8_t)cid, RX_NONE, RX_NONE);
			f.end = f.start;
			return f;
		}
		f.start = emit_state(r, RX_OP_LIT, ch, RX_NONE, RX_NONE);
		f.end = f.start;
		return f;
	}
	if (c == '*' || c == '+' || c == '?') {
		r->err = 1;
		return f;
	}
	r->pos++;
	f.start = emit_state(r, RX_OP_LIT, (uint8_t)c, RX_NONE, RX_NONE);
	f.end = f.start;
	return f;
}

static rx_frag
parse_quant(rx_nfa *r)
{
	rx_frag f = parse_atom(r);
	if (r->err || f.start == RX_NONE) return f;

	while (r->pos < r->pat_len) {
		char q = r->pat[r->pos];
		if (q != '*' && q != '+' && q != '?') {
			break;
		}
		r->pos++;
		/* Optional non-greedy '?' modifier (same match existence for search) */
		if (r->pos < r->pat_len && r->pat[r->pos] == '?') {
			r->pos++;
		}
		if (q == '?') {
			uint16_t join = emit_state(r, RX_OP_SPLIT, 0, RX_NONE, RX_NONE);
			uint16_t sp = emit_state(r, RX_OP_SPLIT, 0, f.start, join);
			patch_end(r, f.end, join);
			f.start = sp;
			f.end = join;
		} else if (q == '*') {
			uint16_t join = emit_state(r, RX_OP_SPLIT, 0, RX_NONE, RX_NONE);
			uint16_t sp = emit_state(r, RX_OP_SPLIT, 0, f.start, join);
			patch_end(r, f.end, sp);
			f.start = sp;
			f.end = join;
		} else { /* '+' */
			uint16_t join = emit_state(r, RX_OP_SPLIT, 0, RX_NONE, RX_NONE);
			uint16_t sp = emit_state(r, RX_OP_SPLIT, 0, f.start, join);
			patch_end(r, f.end, sp);
			f.end = join;
		}
	}
	return f;
}

static rx_frag
parse_seq(rx_nfa *r)
{
	rx_frag acc = { RX_NONE, RX_NONE };

	while (!r->err && r->pos < r->pat_len) {
		char c = r->pat[r->pos];
		rx_frag next;
		if (c == '|' || c == ')') {
			break;
		}
		next = parse_quant(r);
		if (r->err) return acc;
		if (acc.start == RX_NONE) {
			acc = next;
		} else {
			patch_end(r, acc.end, next.start);
			acc.end = next.end;
		}
	}
	if (acc.start == RX_NONE && !r->err) {
		/* Empty sequence -> epsilon node */
		uint16_t e = emit_state(r, RX_OP_SPLIT, 0, RX_NONE, RX_NONE);
		acc.start = e;
		acc.end = e;
	}
	return acc;
}

static rx_frag
parse_alt(rx_nfa *r)
{
	rx_frag left = parse_seq(r);
	if (r->err) return left;

	while (!r->err && r->pos < r->pat_len && r->pat[r->pos] == '|') {
		rx_frag right;
		uint16_t sp;
		uint16_t join;
		r->pos++;
		right = parse_seq(r);
		if (r->err) return left;
		join = emit_state(r, RX_OP_SPLIT, 0, RX_NONE, RX_NONE);
		sp = emit_state(r, RX_OP_SPLIT, 0, left.start, right.start);
		patch_end(r, left.end, join);
		patch_end(r, right.end, join);
		left.start = sp;
		left.end = join;
	}
	return left;
}

/* Single-threaded scratch buffers (keeps C stack frame < 256 bytes for Wasm). */
static rx_nfa   g_rx_nfa;
static uint16_t g_rx_cur[RX_MAX_STATES];
static uint16_t g_rx_nxt[RX_MAX_STATES];
static uint16_t g_rx_seen[RX_MAX_STATES];
static uint16_t g_rx_stack[RX_MAX_STATES];

static void
add_state(const rx_nfa *r, uint16_t id, size_t idx, size_t text_len,
          uint16_t *list, uint16_t *len, uint16_t *seen, uint16_t gen)
{
	uint16_t top = 0;

	if (id == RX_NONE) return;
	g_rx_stack[top++] = id;
	while (top > 0) {
		uint16_t s = g_rx_stack[--top];
		const rx_state *st;
		if (s == RX_NONE || s >= r->nstates || seen[s] == gen) {
			continue;
		}
		seen[s] = gen;
		st = &r->states[s];
		if (st->op == RX_OP_SPLIT) {
			if (st->out2 != RX_NONE && top < RX_MAX_STATES) g_rx_stack[top++] = st->out2;
			if (st->out1 != RX_NONE && top < RX_MAX_STATES) g_rx_stack[top++] = st->out1;
		} else if (st->op == RX_OP_BOL) {
			if (idx == 0 && st->out1 != RX_NONE && top < RX_MAX_STATES) {
				g_rx_stack[top++] = st->out1;
			}
		} else if (st->op == RX_OP_EOL) {
			if (idx == text_len && st->out1 != RX_NONE && top < RX_MAX_STATES) {
				g_rx_stack[top++] = st->out1;
			}
		} else {
			list[(*len)++] = s;
		}
	}
}

TS_ENG_API int
ts_regex_search_bounded(
	const char *pat, size_t pat_len, const char *text, size_t text_len,
	uint64_t *steps, uint64_t max_steps, uint64_t start_us, uint64_t timeout_us)
{
	rx_nfa *r = &g_rx_nfa;
	rx_frag root;
	uint16_t match_id;
	uint16_t cur_len = 0;
	uint16_t gen = 1;
	size_t i;

	if (pat == NULL || (text == NULL && text_len > 0)) {
		return -1;
	}
	r->nstates = 0;
	r->nclasses = 0;
	r->pat = pat;
	r->pat_len = pat_len;
	r->pos = 0;
	r->depth = 0;
	r->err = 0;

	root = parse_alt(r);
	if (r->err || r->pos != pat_len || root.start == RX_NONE) {
		return -1;
	}
	match_id = emit_state(r, RX_OP_MATCH, 0, RX_NONE, RX_NONE);
	if (r->err) {
		return -1;
	}
	patch_end(r, root.end, match_id);

	memset(g_rx_seen, 0, (size_t)r->nstates * sizeof(g_rx_seen[0]));

	/* Unanchored search: inject start state at every position i in [0..text_len] */
	for (i = 0; i <= text_len; i++) {
		uint16_t k;
		uint16_t nxt_len = 0;

		if (steps != NULL) {
			*steps += (uint64_t)cur_len + 1ULL;
			if (max_steps > 0 && *steps > max_steps) {
				return -2;
			}
		}
		if (timeout_us > 0 && (i & 4095u) == 0u && i > 0u) {
			uint64_t now = ts_clock_now_us();
			if (now >= start_us && (now - start_us) > timeout_us) {
				return -3;
			}
		}

		if (++gen == 0) {
			memset(g_rx_seen, 0, (size_t)r->nstates * sizeof(g_rx_seen[0]));
			gen = 1;
		}
		for (k = 0; k < cur_len; k++) {
			uint16_t s = g_rx_cur[k];
			if (s < r->nstates) {
				g_rx_seen[s] = gen;
			}
		}
		add_state(r, root.start, i, text_len, g_rx_cur, &cur_len, g_rx_seen, gen);

		for (k = 0; k < cur_len; k++) {
			if (r->states[g_rx_cur[k]].op == RX_OP_MATCH) {
				return 1;
			}
		}
		if (i == text_len) {
			break;
		}
		if (++gen == 0) {
			memset(g_rx_seen, 0, (size_t)r->nstates * sizeof(g_rx_seen[0]));
			gen = 1;
		}
		{
			uint8_t ch = (uint8_t)text[i];
			for (k = 0; k < cur_len; k++) {
				const rx_state *st = &r->states[g_rx_cur[k]];
				int matched = 0;
				if (st->op == RX_OP_LIT) {
					matched = (ch == st->arg);
				} else if (st->op == RX_OP_ANY) {
					matched = (ch != '\n');
				} else if (st->op == RX_OP_CLASS) {
					matched = cls_test(r->classes[st->arg], ch);
				}
				if (matched && st->out1 != RX_NONE) {
					add_state(r, st->out1, i + 1, text_len, g_rx_nxt, &nxt_len, g_rx_seen, gen);
				}
			}
		}
		memcpy(g_rx_cur, g_rx_nxt, (size_t)nxt_len * sizeof(g_rx_cur[0]));
		cur_len = nxt_len;
	}
	return 0;
}

TS_ENG_API int
ts_regex_search(const char *pat, size_t pat_len, const char *text, size_t text_len)
{
	return ts_regex_search_bounded(pat, pat_len, text, text_len, NULL, 0, 0, 0);
}
