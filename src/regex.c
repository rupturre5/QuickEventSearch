// A small backtracking regular-expression engine for regex: and Search > Enable regex (Windows has none built in).
// Supports what searches use: literals and escapes, ., [...] and [^...] with ranges, \d \D \w \W \s \S \b \B, ^ $,
// groups (...) and (?:...), alternation |, quantifiers * + ? {n} {n,} {n,m} and their lazy forms (*? etc.).
// Matching is "is there a match anywhere" (Regex.IsMatch), optionally ignoring case.
#include "regex.h"
#include <stdio.h>
#include <string.h>
#include <wctype.h>

typedef enum { R_CHAR, R_ANY, R_CLASS, R_BOL, R_EOL, R_WORDB, R_NWORDB, R_GROUP, R_ALT } RType;

typedef struct RNode RNode;
typedef struct { wchar_t lo, hi; } Range;
struct RNode {
    RType type;
    wchar_t c;                     // R_CHAR
    Range *ranges; int nranges;    // R_CLASS
    bool negate;
    RNode **alts; int nalts;       // R_GROUP: alternatives, each a sequence (R_ALT)
    RNode **seq; int nseq;         // R_ALT: a sequence of atoms
    int min, max;                  // repetition of this atom (max -1 = unbounded)
    bool lazy;
};

struct Regex { RNode *root; bool icase; void **allocs; int nalloc, cap; volatile LONG64 spent; };

// Steps one search may spend on all its texts together: a pattern such as (.*)*x uses each text's whole budget, and
// tens of thousands of texts would take minutes. Past it every match fails at once and regex_exhausted says so.
#define SEARCH_STEPS 150000000LL

static void *ralloc(Regex *re, size_t n)
{
    void *p = xcalloc(1, n);
    if (re->nalloc == re->cap) { re->cap = re->cap ? re->cap * 2 : 32; re->allocs = xrealloc(re->allocs, (size_t)re->cap * sizeof(void *)); }
    re->allocs[re->nalloc++] = p;
    return p;
}

void regex_free(Regex *re)
{
    if (!re) return;
    for (int i = 0; i < re->nalloc; i++) xfree(re->allocs[i]);
    xfree(re->allocs); xfree(re);
}

typedef struct { Regex *re; const wchar_t *p; int i, n; const wchar_t *err; int nest; } RP;

static void add_range(Regex *re, RNode *c, wchar_t lo, wchar_t hi)
{
    Range *r = ralloc(re, ((size_t)c->nranges + 1) * sizeof(Range));
    if (c->nranges) memcpy(r, c->ranges, (size_t)c->nranges * sizeof(Range));
    r[c->nranges].lo = lo; r[c->nranges].hi = hi;
    c->ranges = r; c->nranges++;
}

// \d \w \s as ranges (ASCII digits/letters/underscore, white space); \D \W \S negate a nested class.
static void class_escape(Regex *re, RNode *c, wchar_t e)
{
    switch (towlower(e))
    {
    case 'd': add_range(re, c, '0', '9'); break;
    case 'w': add_range(re, c, 'a', 'z'); add_range(re, c, 'A', 'Z'); add_range(re, c, '0', '9'); add_range(re, c, '_', '_'); add_range(re, c, 0xC0, 0x24F); break;
    case 's': add_range(re, c, ' ', ' '); add_range(re, c, '\t', '\r'); add_range(re, c, 0xA0, 0xA0); break;
    }
}

// An escape this engine does not know (\p{L}, \x41, \u00e9, \1, \k…): an error, not a silent literal letter.
static bool unknown_escape(wchar_t e)
{
    return ((e >= 'a' && e <= 'z') || (e >= 'A' && e <= 'Z') || (e >= '1' && e <= '9')) && !wcschr(L"bBdDwWsSnrtfv", e);
}

static wchar_t simple_escape(wchar_t e)
{
    switch (e) { case 'n': return '\n'; case 't': return '\t'; case 'r': return '\r'; case 'f': return '\f'; case 'v': return '\v'; case '0': return 0; }
    return e;
}

static RNode *parse_alt(RP *p);

static RNode *new_node(RP *p, RType t) { RNode *n = ralloc(p->re, sizeof(RNode)); n->type = t; n->min = n->max = 1; return n; }

static RNode *parse_class(RP *p)
{
    RNode *c = new_node(p, R_CLASS);
    p->i++;   // [
    if (p->i < p->n && p->p[p->i] == '^') { c->negate = true; p->i++; }
    bool first = true;
    while (p->i < p->n && (p->p[p->i] != ']' || first))
    {
        first = false;
        wchar_t a = p->p[p->i++];
        if (a == '[' && p->i < p->n && (p->p[p->i] == ':' || p->p[p->i] == '=' || p->p[p->i] == '.'))
        { p->err = L"[:alpha:] classes are not supported (use \\w, \\d, \\s or a range such as a-z)"; return c; }
        if (a == '\\' && p->i < p->n)
        {
            wchar_t e = p->p[p->i++];
            if (e == 'b') { add_range(p->re, c, 8, 8); continue; }   // [\b] is the backspace character, as in other engines
            if (unknown_escape(e) && e != 'B') { p->err = L"this \\ escape is not supported (supported inside [ ]: \\d \\w \\s \\n \\t \\r \\f \\v \\0 and \\ before a symbol)"; return c; }
            if (wcschr(L"dwsDWS", e))
            {
                if (iswupper(e)) { p->err = L"\\D, \\W and \\S are not supported inside [ ]"; return c; }
                class_escape(p->re, c, e);
                continue;
            }
            a = simple_escape(e);
        }
        wchar_t b = a;
        if (p->i + 1 < p->n && p->p[p->i] == '-' && p->p[p->i + 1] != ']')
        {
            p->i++;
            b = p->p[p->i++];
            if (b == '\\' && p->i < p->n) b = simple_escape(p->p[p->i++]);
            if (b < a) { p->err = L"a range is reversed (z-a)"; return c; }
        }
        add_range(p->re, c, a, b);
    }
    if (p->i >= p->n) { p->err = L"a [ has no ]"; return c; }
    p->i++;   // ]
    return c;
}

static RNode *parse_atom(RP *p)
{
    wchar_t ch = p->p[p->i];
    if (ch == '(')
    {
        p->i++;
        // groups inside groups: at most 50 deep (a deeper one cannot match within the matcher's depth, and the
        // search would retry it on every text without end)
        if (++p->nest > 50) { p->err = L"the groups are nested too deeply (50 at most)"; return NULL; }
        if (p->i + 1 < p->n && p->p[p->i] == '?' && p->p[p->i + 1] == ':') p->i += 2;
        else if (p->i < p->n && p->p[p->i] == '?') { p->err = L"(? groups other than (?: are not supported"; return NULL; }
        RNode *g = parse_alt(p);
        if (p->err) return g;
        if (p->i >= p->n || p->p[p->i] != ')') { p->err = L"a ( has no )"; return g; }
        p->i++;
        p->nest--;
        return g;
    }
    if (ch == '[') return parse_class(p);
    p->i++;
    if (ch == '.') return new_node(p, R_ANY);
    if (ch == '^') return new_node(p, R_BOL);
    if (ch == '$') return new_node(p, R_EOL);
    if (ch == '\\')
    {
        if (p->i >= p->n) { p->err = L"the pattern ends with \\"; return NULL; }
        wchar_t e = p->p[p->i++];
        if (unknown_escape(e)) { p->err = L"this \\ escape is not supported (supported: \\d \\w \\s \\D \\W \\S \\b \\B \\n \\t \\r \\f \\v \\0 and \\ before a symbol)"; return NULL; }
        if (e == 'b') return new_node(p, R_WORDB);
        if (e == 'B') return new_node(p, R_NWORDB);
        if (wcschr(L"dwsDWS", e)) { RNode *c = new_node(p, R_CLASS); class_escape(p->re, c, e); c->negate = iswupper(e) != 0; return c; }
        RNode *n = new_node(p, R_CHAR); n->c = simple_escape(e);
        return n;
    }
    if (ch == ')' ) { p->err = L"a ) has no ("; return NULL; }
    if (ch == '*' || ch == '+' || ch == '?') { p->err = L"a quantifier follows nothing"; return NULL; }
    RNode *n = new_node(p, R_CHAR); n->c = ch;
    return n;
}

static bool parse_int(RP *p, int *v)
{
    int s = p->i, x = 0;
    while (p->i < p->n && iswdigit(p->p[p->i])) { if (x <= 100000) x = x * 10 + (p->p[p->i] - '0'); p->i++; }   // all its digits
    *v = x;
    return p->i > s;
}

static void parse_quant(RP *p, RNode *a)
{
    if (p->i >= p->n) return;
    wchar_t q = p->p[p->i];
    int lo, hi;
    if (q == '*') { lo = 0; hi = -1; p->i++; }
    else if (q == '+') { lo = 1; hi = -1; p->i++; }
    else if (q == '?') { lo = 0; hi = 1; p->i++; }
    else if (q == '{')
    {
        int save = p->i;
        p->i++;
        if (!parse_int(p, &lo)) { p->i = save; return; }   // a literal {
        hi = lo;
        if (p->i < p->n && p->p[p->i] == ',') { p->i++; if (!parse_int(p, &hi)) hi = -1; }
        if (p->i >= p->n || p->p[p->i] != '}') { p->i = save; return; }
        p->i++;
        if (lo > 100000 || hi > 100000) { p->err = L"a repeat count above 100000"; return; }   // it was read as text and found nothing
        if (hi >= 0 && hi < lo) { p->err = L"{n,m} with m < n"; return; }
    }
    else return;
    if (a->type == R_BOL || a->type == R_EOL || a->type == R_WORDB || a->type == R_NWORDB) { p->err = L"an anchor cannot be repeated"; return; }
    a->min = lo; a->max = hi;
    if (p->i < p->n && p->p[p->i] == '?') { a->lazy = true; p->i++; }
    if (p->i < p->n && (p->p[p->i] == '*' || p->p[p->i] == '+' || (p->p[p->i] == '?' && !a->lazy))) p->err = L"nested quantifier";
    else if (p->i + 1 < p->n && p->p[p->i] == '{' && (iswdigit(p->p[p->i + 1]) || p->p[p->i + 1] == ','))
        p->err = L"nested quantifier";   // a{1,2}{3}, a+{2}: as a{2}+ (it was read as text and found nothing)
}

static RNode *parse_seq(RP *p)
{
    RNode *s = new_node(p, R_ALT);
    int cap = 0;
    while (p->i < p->n && p->p[p->i] != '|' && p->p[p->i] != ')' && !p->err)
    {
        RNode *a = parse_atom(p);
        if (p->err) break;
        parse_quant(p, a);
        if (s->nseq == cap)
        {
            cap = cap ? cap * 2 : 8;
            RNode **ns = ralloc(p->re, (size_t)cap * sizeof(RNode *));
            if (s->nseq) memcpy(ns, s->seq, (size_t)s->nseq * sizeof(RNode *));
            s->seq = ns;
        }
        s->seq[s->nseq++] = a;
    }
    return s;
}

static RNode *parse_alt(RP *p)
{
    RNode *g = new_node(p, R_GROUP);
    int cap = 0;
    while (true)
    {
        RNode *s = parse_seq(p);
        if (g->nalts == cap)
        {
            cap = cap ? cap * 2 : 4;
            RNode **na = ralloc(p->re, (size_t)cap * sizeof(RNode *));
            if (g->nalts) memcpy(na, g->alts, (size_t)g->nalts * sizeof(RNode *));
            g->alts = na;
        }
        g->alts[g->nalts++] = s;
        if (p->err || p->i >= p->n || p->p[p->i] != '|') break;
        p->i++;
    }
    return g;
}

Regex *regex_compile(const wchar_t *pattern, bool icase, wchar_t *err, int errcap)
{
    Regex *re = xcalloc(1, sizeof(Regex));
    re->icase = icase;
    RP p = { re, pattern, 0, (int)wcslen(pattern), NULL };
    re->root = parse_alt(&p);
    if (!p.err && p.i < p.n) p.err = L"a ) has no (";
    if (p.err) { swprintf(err, errcap, L"Bad regex: %ls", p.err); regex_free(re); return NULL; }
    return re;
}

// ------------------------------------------------------------------ matching (backtracking with continuations)

typedef struct Cont { const RNode *seq; int pos; const struct Cont *next; const RNode *rep; int count, start; } Cont;
typedef struct { const wchar_t *s; int n; bool icase; int steps; int depth; int64_t chars; int cap; } M;   // cap: the steps one text may take

static bool word(wchar_t c) { return c == '_' || IsCharAlphaNumericW(c); }

static wchar_t fold(const M *m, wchar_t c)
{
    if (!m->icase) return c;
    if (c < 128) return (wchar_t)(c >= 'A' && c <= 'Z' ? c + 32 : c);
    wchar_t r = c; CharLowerBuffW(&r, 1); return r;
}

static bool in_class(M *m, const RNode *c, wchar_t ch)
{
    bool hit = false;
    if (c->nranges > 64) m->steps += c->nranges >> 4;   // a class of thousands of ranges costs its size (an ordinary one nothing)
    wchar_t l = ch, u = ch;
    if (m->icase) { l = fold(m, ch); u = (wchar_t)towupper(ch); }   // once, not once per range
    for (int k = 0; k < c->nranges && !hit; k++)
    {
        const Range *r = &c->ranges[k];
        hit = (ch >= r->lo && ch <= r->hi) || (m->icase && ((l >= r->lo && l <= r->hi) || (u >= r->lo && u <= r->hi)));
    }
    return hit != c->negate;
}

static bool match_cont(M *m, const Cont *k, int i);

// One occurrence of a single-character atom at i: the position after it, or -1.
static int one(M *m, const RNode *a, int i)
{
    if (i >= m->n) return -1;
    // Character budget: greedy/lazy scans and continuation atoms examine O(n) characters per start
    // without bumping steps -- cap the total so pathological patterns fail fast instead of hanging.
    if (++m->chars > (int64_t)m->n * 6 + 4000000) return -1;
    switch (a->type)
    {
    case R_CHAR: return fold(m, m->s[i]) == fold(m, a->c) ? i + 1 : -1;
    case R_ANY: return m->s[i] != '\n' ? i + 1 : -1;
    case R_CLASS: return in_class(m, a, m->s[i]) ? i + 1 : -1;
    default: return -1;
    }
}

static bool match_group(M *m, const RNode *g, int i, const Cont *after)
{
    // A repeated group recurses one frame per character consumed: cap the depth so (a|b)* on long
    // content cannot blow the 256 KB worker stack -- it fails the match instead of crashing.
    if (++m->depth > 1000) { m->depth--; return false; }
    // a long list of alternatives is work at every position: a | of a thousand words is counted (a short one, as
    // (denied|timeout|refused), costs no more than it did)
    if (g->nalts > 16) { m->steps += g->nalts >> 2; if (m->steps > m->cap) { m->depth--; return false; } }
    bool ok = false;
    for (int k = 0; k < g->nalts; k++)
    {
        Cont c = { g->alts[k], 0, after, NULL, 0, 0 };
        if (match_cont(m, &c, i)) { ok = true; break; }
    }
    m->depth--;
    return ok;
}

// Repetition of atom a (count done so far) at i, then the rest (after).
static bool match_rep(M *m, const RNode *a, int count, int i, const Cont *after, int last)
{
    if (++m->steps > m->cap) return false;   // a pathological pattern: give up rather than hang
    bool more = a->max < 0 || count < a->max;
    bool enough = count >= a->min;
    // a pass that matched nothing can be made again as often as it takes: (?:a?){3}b needs no a (the passes still
    // missing were refused, as the guard against looping on an empty pass stops them)
    if (a->type == R_GROUP && count > 0 && i == last) enough = true;
    if (a->type == R_GROUP)
    {
        Cont again = { NULL, 0, after, a, count + 1, i };   // after one more pass, come back here
        // a pass may start where an empty one ended while passes are still missing ((?:\b|e){2}rror: \b, then e);
        // beyond the minimum it may not (an empty pass would repeat for ever)
        bool may = i != last || count < a->min;
        if (a->lazy)
        {
            if (enough && match_cont(m, after, i)) return true;
            return more && may && match_group(m, a, i, &again);
        }
        if (more && may && match_group(m, a, i, &again)) return true;
        return enough && match_cont(m, after, i);
    }
    if (a->lazy)
    {
        while (true)
        {
            if (count >= a->min && match_cont(m, after, i)) return true;
            if (a->max >= 0 && count >= a->max) return false;
            int j = one(m, a, i);
            if (j < 0) return false;
            i = j; count++;
        }
    }
    // greedy: take as many as possible, then give back one at a time
    int pos[1];
    int start = i, n = 0;
    int *stack = NULL; int cap = 0;
    (void)pos;
    while (a->max < 0 || count + n < a->max)
    {
        int j = one(m, a, i);
        if (j < 0) break;
        if (n == cap) { cap = cap ? cap * 2 : 64; stack = xrealloc(stack, (size_t)cap * sizeof(int)); }
        stack[n++] = i;
        i = j;
    }
    bool ok = false;
    while (true)
    {
        if (count + n >= a->min && match_cont(m, after, i)) { ok = true; break; }
        if (n == 0) break;
        i = stack[--n];
    }
    (void)start;
    xfree(stack);
    return ok;
}

static bool match_cont(M *m, const Cont *k, int i)
{
    if (!k) return true;
    if (k->rep) return match_rep(m, k->rep, k->count, i, k->next, k->start);
    if (k->pos >= k->seq->nseq) return match_cont(m, k->next, i);
    const RNode *a = k->seq->seq[k->pos];
    Cont rest = { k->seq, k->pos + 1, k->next, NULL, 0, 0 };
    switch (a->type)
    {
    case R_BOL: return i == 0 && match_cont(m, &rest, i);
    case R_EOL: return (i == m->n || (i == m->n - 1 && m->s[i] == '\n')) && match_cont(m, &rest, i);
    case R_WORDB: case R_NWORDB:
    {
        bool b = (i > 0 && word(m->s[i - 1])) != (i < m->n && word(m->s[i]));
        return (a->type == R_WORDB) == b && match_cont(m, &rest, i);
    }
    default: break;
    }
    if (a->min == 1 && a->max == 1)
    {
        if (a->type == R_GROUP) return match_group(m, a, i, &rest);
        int j = one(m, a, i);
        return j >= 0 && match_cont(m, &rest, j);
    }
    return match_rep(m, a, 0, i, &rest, -1);
}

bool regex_match(const Regex *re, const wchar_t *s, int n)
{
    Regex *w = (Regex *)re;   // the shared count only (the search's threads add to it)
    if (w->spent > SEARCH_STEPS) return false;
    M m = { s, n, re->icase, 0, 0, 0, 2000000 + (n > 1000000 ? 16000000 : n * 16) };   // a long text may take longer
    bool found = false;
    for (int start = 0; start <= n && !found; start++)
    {
        found = match_group(&m, re->root, start, NULL);
        if (m.steps > m.cap) break;
    }
    if (m.steps > m.cap) InterlockedExchange64(&w->spent, SEARCH_STEPS + 1);   // a text given up on: the results are incomplete (said in red)
    else
    {   // the characters the scans looked at count too (a [\w.-]+@ tried at every position of a long text)
        int64_t cost = m.steps + (m.chars >> 4);
        if (cost > 1000) InterlockedAdd64(&w->spent, cost);
    }
    return found;
}

bool regex_exhausted(const Regex *re) { return re->spent > SEARCH_STEPS; }
void regex_reset(Regex *re) { re->spent = 0; }

// ------------------------------------------------------------------ the required literal (a prefilter)

static int alt_literal(const Regex *re, const RNode *a, wchar_t *out, int cap)
{
    int best = 0, bstart = 0, run = 0, start = 0;
    for (int k = 0; k <= a->nseq; k++)
    {
        const RNode *x = k < a->nseq ? a->seq[k] : NULL;
        // a character that is there at least once; one that may repeat (a+, a{2,}) ends the run after itself
        bool lit = x && x->type == R_CHAR && x->min >= 1 && !(re->icase && x->c >= 128);
        if (lit) { if (!run) start = k; run++; }
        if (!lit || x->max != 1) { if (run > best) { best = run; bstart = start; } run = 0; }
    }
    if (best > cap - 1) best = cap - 1;
    for (int i = 0; i < best; i++)
    {
        wchar_t c = a->seq[bstart + i]->c;
        out[i] = re->icase && c >= 'A' && c <= 'Z' ? (wchar_t)(c + 32) : c;
    }
    out[best] = 0;
    return best;
}

int regex_literals(const Regex *re, wchar_t (*out)[64], int max)
{
    const RNode *g = re->root;
    if (!g || g->min < 1 || g->nalts < 1 || g->nalts > max) return 0;
    for (int k = 0; k < g->nalts; k++) if (alt_literal(re, g->alts[k], out[k], 64) < 2) return 0;
    return g->nalts;
}
