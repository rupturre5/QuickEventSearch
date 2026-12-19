// The search language, QuickSearch's adapted to events.
//   words             every word must be found (AND); in the message, source, log, task, data, computer or user;
//                     a number is also an event ID
//   a | b, a OR b     either (binds tighter than AND, as in QuickSearch: "a b|c" is a AND (b OR c))
//   !a, NOT a         not
//   < >  ( )          grouping
//   "two words"       a phrase
//   * ?               wildcards
//   fields            id: level: source: (provider:) log: (channel:) task: msg: (message:) data: computer: user:
//                     pid: record: date: (dm:, time:) — lists with ;  (id:4624;4625, level:error;critical)
//                     numbers: 4624, 4624-4634, >4000 ; dates: today, yesterday, last2hours, past3days, thisweek,
//                     2026-12-16, 2026-12-01..2026-12-16, >2026-12-16t14:00 (see ranges.c)
//   modifiers         case: nocase: ww: noww: regex: diacritics: before a term (case:Error, regex:"fail(ed|ure)")
//   count:<n>         at most n results
#include "qes.h"
#include "regex.h"
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_M_X64) || defined(_M_IX86)
#include <emmintrin.h>
#include <intrin.h>
#define QES_SSE2 1
#endif
#include <wchar.h>
#include <wctype.h>

// Text fields, as bits.
enum { T_MESSAGE = 1, T_SOURCE = 2, T_LOG = 4, T_TASK = 8, T_DATA = 16, T_COMPUTER = 32, T_USER = 64, T_ALL = 127 };
enum { N_ID, N_LEVEL, N_PID, N_RECORD, N_TIME };
// The level an event shows: 0 (LogAlways) and a provider's own levels above 5 show as Information (evt_level_name).
#define SHOWN_LEVEL(l) ((l) == 0 || (l) > 5 ? 4 : (l))
typedef enum { Q_AND, Q_OR, Q_NOT, Q_TEXT, Q_NUM, Q_TRUE } Kind;

typedef struct {
    wchar_t *pat; int len;          // as compared: folded when neither case nor diacritics count
    bool wild, ww, match_case, diacritics;
    Regex *re;
    wchar_t *need; int nneed;       // wildcards: a run of characters every match has (tested first)
    wchar_t (*needs)[64]; int nneeds;   // a regex: one run per alternative at its top; a match has one of them
    bool need_fold;                 // ... looked for in the folded text (a regex that ignores case)
    uint8_t *memo; int nmemo;       // per string id: 0 not known yet, 1 no, 2 yes
} Pat;

typedef struct Node {
    Kind kind;
    struct Node **kids; int nkids;
    int fields;                     // Q_TEXT
    bool also_id; uint16_t idval;   // Q_TEXT: a number is also an event ID
    int also_level;                 // Q_TEXT: a level's name (critical, error, warning, information, verbose) is also that level
    Pat pat;
    int num; int64_t lo, hi;        // Q_NUM: [lo, hi)
} Node;

struct Query { Node *root; int limit; };

typedef struct Parser {
    const wchar_t *s; int i, n;
    SearchOptions o;
    wchar_t *err; int errcap;
    bool failed;
    int depth;
    int limit;
    const Macro *macros; int nmacros;
    int macro_depth;          // macros inside macros, at most 8 deep (a macro that names itself ends there)
    int terms;                // words and fields read: at most MAX_TERMS
    bool empty;               // the last operand was nothing (the end, or a closing bracket): a NOT before it is dropped
    bool paren_word;          // the next word starts with a regex's ( (regex:<(ab)+>): its ) and | belong to the word
} Parser;

// With regex on, a ( that starts a pattern such as (ab)+, (a|b)* or (.*)*x is the pattern's, not a group of the search:
// it is when its ) is followed by more of the word (a quantifier or a character), with no space in between.
static bool regex_paren_word(const Parser *p, bool regex)
{
    if (!regex || p->i >= p->n || p->s[p->i] != '(') return false;
    bool q = p->i + 1 < p->n && p->s[p->i + 1] == '?';   // (?:disk): a group of a regex, never of the search
    int d = 0;
    for (int j = p->i; j < p->n; j++)
    {
        wchar_t c = p->s[j];
        if (c == '\\' && j + 1 < p->n) { j++; continue; }
        if (c == ' ' || c == '\t' || c == '"') return false;
        if (c == '(') d++;
        else if (c == ')' && --d == 0)
        {
            wchar_t nx = j + 1 < p->n ? p->s[j + 1] : 0;
            return q || (nx && nx != ' ' && nx != '\t' && nx != '|' && nx != '>' && nx != ')');
        }
    }
    return false;
}

static Node *node(Kind k) { Node *n = xcalloc(1, sizeof(Node)); n->kind = k; return n; }

static void add_kid(Node *p, Node *k)
{
    if (!(p->nkids & (p->nkids - 1)))   // 0, 1, 2, 4, 8…: room doubles (a long list costs no quadratic copying)
        p->kids = xrealloc(p->kids, (size_t)(p->nkids ? p->nkids * 2 : 1) * sizeof(Node *));
    p->kids[p->nkids++] = k;
}

static void node_free(Node *n)
{
    if (!n) return;
    for (int i = 0; i < n->nkids; i++) node_free(n->kids[i]);
    xfree(n->kids); xfree(n->pat.pat); xfree(n->pat.need); xfree(n->pat.needs); xfree(n->pat.memo);
    if (n->pat.re) regex_free(n->pat.re);
    xfree(n);
}

static void fail(Parser *p, const wchar_t *fmt, const wchar_t *what)
{
    if (!p->failed) swprintf(p->err, p->errcap, fmt, what);
    p->failed = true;
}

static bool is_space(wchar_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
static void skip(Parser *p) { while (p->i < p->n && is_space(p->s[p->i])) p->i++; }
static bool at_end_of_term(Parser *p, int group)
{
    wchar_t c = p->s[p->i];
    return p->i >= p->n || is_space(c) || c == '|' || (group && (c == '>' || c == ')'));
}

// The next word as written (quotes kept out, a quoted part joins the word); *quoted when any part was quoted.
static wchar_t *word(Parser *p, int group, bool *quoted)
{
    WBuf b; wb_init(&b);
    *quoted = false;
    int depth = 0;   // ( opened inside the word: its ) belongs to the word, not to the group around it (regex:<pipe(line)>)
    while (p->i < p->n && (depth > 0 && (p->s[p->i] == ')' || p->s[p->i] == '|') ? true : !at_end_of_term(p, group)))
    {
        if (p->s[p->i] == '\\' && depth > 0 && p->i + 1 < p->n) { wb_addc(&b, p->s[p->i++]); wb_addc(&b, p->s[p->i++]); continue; }   // \( \) \|
        if (p->s[p->i] == '(' && (b.len > 0 || p->paren_word)) depth++;
        else if (p->s[p->i] == ')' && depth > 0) depth--;
        p->paren_word = false;
        if (p->s[p->i] == '"')
        {
            *quoted = true; p->i++;
            while (p->i < p->n && p->s[p->i] != '"') wb_addc(&b, p->s[p->i++]);
            if (p->i < p->n) p->i++;
        }
        else wb_addc(&b, p->s[p->i++]);
    }
    if (!b.s) wb_add(&b, L"");
    return b.s;
}

// ------------------------------------------------------------------ text patterns

static bool pat_init(Parser *p, Pat *pt, const wchar_t *v, SearchOptions o)
{
    int len = (int)wcslen(v);
    pt->match_case = o.match_case; pt->diacritics = o.diacritics; pt->ww = o.whole_word;
    if (o.regex)
    {
        wchar_t err[200];
        pt->re = regex_compile(v, !o.match_case, err, 200);
        if (!pt->re) { fail(p, L"%ls", err); return false; }
        pt->needs = xmalloc(16 * sizeof(*pt->needs));
        pt->nneeds = regex_literals(pt->re, pt->needs, 16);
        if (!pt->nneeds) { xfree(pt->needs); pt->needs = NULL; }
        pt->need_fold = !o.match_case;
        return true;
    }
    pt->pat = wdupn(v, len); pt->len = len;
    if (!pt->match_case) w_lower(pt->pat, len);
    if (!pt->match_case && !pt->diacritics)
    {
        w_fold(pt->pat, len);
        // an accent typed as a mark of its own after the letter (e + U+0301, as text pasted from a Mac has it): the
        // letter alone, as for é
        int k = 0;
        for (int i = 0; i < len; i++) if (pt->pat[i] < 0x300 || pt->pat[i] > 0x36F) pt->pat[k++] = pt->pat[i];
        if (k == 0 && len > 0) k = len;   // marks alone: looked for as they are
        else { pt->pat[k] = 0; len = pt->len = k; }
    }
    pt->wild = wcschr(pt->pat, '*') || wcschr(pt->pat, '?');
    if (pt->wild)
    {
        // anywhere in the text, as a plain word is
        wchar_t *w = xmalloc(((size_t)len + 3) * sizeof(wchar_t));
        swprintf(w, (size_t)len + 3, L"*%ls*", pt->pat);
        xfree(pt->pat); pt->pat = w; pt->len = len + 2;
        // the longest run without * or ?: a text without it cannot match
        int best = 0, bs = 0;
        for (int i = 0, run = 0; i <= pt->len; i++)
        {
            if (i < pt->len && pt->pat[i] != '*' && pt->pat[i] != '?') { run++; continue; }
            if (run > best) { best = run; bs = i - run; }
            run = 0;
        }
        if (best >= 2) { pt->need = wdupn(pt->pat + bs, best); pt->nneed = best; }
    }
    return true;
}

static bool word_char(wchar_t c) { return iswalnum(c) || c == '_'; }

// The first place at or after from where p (m characters) is in s (n characters), or -1. With SSE2, 8 places are tried
// at once: the first and the last character of p compared together, the rest only where both agree.
static int find_at(const wchar_t *s, int n, const wchar_t *p, int m, int from)
{
    int last = n - m, i = from;
    if (m <= 0) return from <= n ? from : -1;
#ifdef QES_SSE2
    __m128i f = _mm_set1_epi16((short)p[0]), l = _mm_set1_epi16((short)p[m - 1]);
    for (; i + 7 <= last; i += 8)
    {
        __m128i a = _mm_loadu_si128((const __m128i *)(s + i)), b = _mm_loadu_si128((const __m128i *)(s + i + m - 1));
        unsigned mask = (unsigned)_mm_movemask_epi8(_mm_and_si128(_mm_cmpeq_epi16(a, f), _mm_cmpeq_epi16(b, l))) & 0x5555u;
        while (mask)
        {
            unsigned long bit; _BitScanForward(&bit, mask);
            int j = i + (int)(bit >> 1);
            if (m <= 2 || !wmemcmp(s + j + 1, p + 1, (size_t)(m - 2))) return j;
            mask &= mask - 1;
        }
    }
#endif
    for (; i <= last; i++) if (s[i] == p[0] && !wmemcmp(s + i, p, (size_t)m)) return i;
    return -1;
}

static bool find(const wchar_t *s, int n, const Pat *pt)
{
    if (pt->len == 0) return true;
    for (int i = 0; (i = find_at(s, n, pt->pat, pt->len, i)) >= 0; i++)
    {
        if (!pt->ww) return true;
        if ((i == 0 || !word_char(s[i - 1])) && (i + pt->len == n || !word_char(s[i + pt->len]))) return true;
    }
    return false;
}

static bool pat_test(const Pat *pt, const Store *st, uint32_t id)
{
    const wchar_t *s; int n = store_len(st, id);
    wchar_t *tmp = NULL;
    if (pt->re)
    {
        if (pt->nneeds)
        {
            const wchar_t *t = pt->need_fold ? store_fold(st, id) : store_str(st, id);
            bool any = false;
            for (int k = 0; k < pt->nneeds && !any; k++) any = find_at(t, n, pt->needs[k], (int)wcslen(pt->needs[k]), 0) >= 0;
            if (!any) return false;
        }
        return regex_match(pt->re, store_str(st, id), n);
    }
    if (!pt->match_case && !pt->diacritics) s = store_fold(st, id);
    else if (!pt->match_case) { tmp = wdupn(store_str(st, id), n); w_lower(tmp, n); s = tmp; }
    else s = store_str(st, id);
    bool r = pt->wild ? (!pt->nneed || find_at(s, n, pt->need, pt->nneed, 0) >= 0) && w_wildcard(pt->pat, pt->len, s, n) : find(s, n, pt);
    xfree(tmp);
    return r;
}

// Each text is tested once per search: the answer is kept by string id. The memo is sized before a search (prepare)
// and shared by its threads: two that test the same text at once write the same answer.
static bool pat_match(Pat *pt, const Store *st, uint32_t id)
{
    volatile uint8_t *memo = pt->memo;
    uint8_t m = memo[id];
    if (!m) { m = pat_test(pt, st, id) ? 2 : 1; memo[id] = m; }
    return m == 2;
}

// ------------------------------------------------------------------ fields

static const struct { const wchar_t *name; int text; int num; } Fields[] = {
    { L"msg", T_MESSAGE, -1 }, { L"message", T_MESSAGE, -1 }, { L"source", T_SOURCE, -1 }, { L"provider", T_SOURCE, -1 },
    { L"log", T_LOG, -1 }, { L"channel", T_LOG, -1 }, { L"task", T_TASK, -1 }, { L"data", T_DATA, -1 },
    { L"computer", T_COMPUTER, -1 }, { L"user", T_USER, -1 },
    { L"id", 0, N_ID }, { L"eventid", 0, N_ID }, { L"level", 0, N_LEVEL }, { L"pid", 0, N_PID }, { L"record", 0, N_RECORD },
    { L"date", 0, N_TIME }, { L"dm", 0, N_TIME }, { L"time", 0, N_TIME },
};

// A search field's name (id, level, source…): a macro with that name could never be reached.
bool query_is_field(const wchar_t *name)
{
    for (size_t i = 0; i < sizeof(Fields) / sizeof(Fields[0]); i++) if (!_wcsicmp(name, Fields[i].name)) return true;
    return false;
}

static int level_of(const wchar_t *v)
{
    static const struct { const wchar_t *name; int level; } L[] = {
        { L"critical", 1 }, { L"crit", 1 }, { L"error", 2 }, { L"err", 2 }, { L"warning", 3 }, { L"warn", 3 },
        { L"information", 4 }, { L"info", 4 }, { L"verbose", 5 } };
    for (size_t i = 0; i < sizeof(L) / sizeof(L[0]); i++) if (!_wcsicmp(v, L[i].name)) return L[i].level;
    return -1;
}

static Node *num_node(Parser *p, int num, const wchar_t *v, const wchar_t *field)
{
    Node *n = node(Q_NUM);
    n->num = num;
    wchar_t *lv = wdup(v); w_lower(lv, (int)wcslen(lv));
    bool ok;
    if (num == N_LEVEL)
    {
        int l = level_of(lv);
        if (l >= 0) { n->lo = l; n->hi = l + 1; ok = true; }
        else ok = range_number(lv, (int)wcslen(lv), &n->lo, &n->hi);
    }
    else if (num == N_TIME)
    {
        ok = range_date(lv, (int)wcslen(lv), &n->lo, &n->hi);
        if (ok)
        {
            n->lo = n->lo == INT64_MIN ? INT64_MIN : unix_to_filetime(n->lo);
            n->hi = n->hi == INT64_MAX ? INT64_MAX : unix_to_filetime(n->hi);
        }
    }
    else ok = range_number(lv, (int)wcslen(lv), &n->lo, &n->hi);
    xfree(lv);
    if (ok && n->lo > n->hi)
    {
        // 5-1 or 2026-12-16..2026-01-01: a reversed range is a mistake, not "nothing found" (an empty one, a time
        // the clock skips in spring, is nothing found)
        wchar_t what[300]; swprintf(what, 300, L"%ls:%ls", field, v);
        fail(p, L"The range is reversed (the end is before the start): %ls", what);
        return n;
    }
    if (!ok)
    {
        wchar_t what[300]; swprintf(what, 300, L"%ls:%ls", field, v);
        fail(p, num == N_TIME ? L"Bad date: %ls" : num == N_LEVEL ? L"Bad level (critical, error, warning, information, verbose): %ls" : L"Bad number: %ls", what);
    }
    return n;
}

static Node *text_node(Parser *p, int fields, const wchar_t *v, SearchOptions o)
{
    Node *n = node(Q_TEXT);
    n->fields = fields;
    if (fields == T_ALL && !o.regex && *v)
    {
        bool digits = wcslen(v) <= 5;
        for (const wchar_t *c = v; *c && digits; c++) digits = *c >= '0' && *c <= '9';
        if (digits && _wtoi(v) <= 65535) { n->also_id = true; n->idval = (uint16_t)_wtoi(v); }
        static const wchar_t *const Levels[] = { L"critical", L"error", L"warning", L"information", L"verbose" };
        for (int k = 0; k < 5; k++) if (!_wcsicmp(v, Levels[k])) n->also_level = k + 1;   // "critical 41": critical events with ID 41
    }
    pat_init(p, &n->pat, v, o);
    return n;
}

static Node *and_list(Parser *p, int group);

// field:value, or a plain word. The value may be a list (a;b;c): any of them.
#define MAX_TERMS 4096

static Node *unary(Parser *p, int group);
static Node *term(Parser *p, int group)
{
    SearchOptions o = p->o;
    if (++p->terms > MAX_TERMS) { if (!p->failed) fail(p, L"The search has too many words (%ls at most).", L"4096"); p->i = p->n; return node(Q_TRUE); }
    // modifiers
    int nmods = 0;
    for (;;)
    {
        static const wchar_t *const mods[] = { L"case:", L"nocase:", L"ww:", L"noww:", L"regex:", L"diacritics:" };
        int k = -1;
        for (int m = 0; m < 6 && k < 0; m++)
        {
            int l = (int)wcslen(mods[m]);
            if (p->n - p->i >= l && !_wcsnicmp(p->s + p->i, mods[m], (size_t)l)) k = m;
        }
        if (k < 0) break;
        p->i += (int)wcslen(mods[k]);
        if (k == 0) o.match_case = true; else if (k == 1) o.match_case = false; else if (k == 2) o.whole_word = true;
        else if (k == 3) o.whole_word = false; else if (k == 4) o.regex = true; else o.diacritics = true;
        nmods++;
    }
    if (nmods && p->i < p->n && (p->s[p->i] == '<' || (p->s[p->i] == '(' && !regex_paren_word(p, o.regex))))
    {   // case:<a b>: the modifiers hold for the whole group
        SearchOptions keep = p->o;
        p->o = o; p->terms--;
        Node *g = unary(p, group);
        p->o = keep;
        return g;
    }
    // a field
    int f = -1;
    for (size_t k = 0; k < sizeof(Fields) / sizeof(Fields[0]) && f < 0; k++)
    {
        int l = (int)wcslen(Fields[k].name);
        if (p->n - p->i > l && !_wcsnicmp(p->s + p->i, Fields[k].name, (size_t)l) && p->s[p->i + l] == ':') { f = (int)k; p->i += l + 1; }
    }
    // a filter's macro
    for (int k = 0; f < 0 && k < p->nmacros; k++)
    {
        int l = (int)wcslen(p->macros[k].name);
        if (l == 0 || p->n - p->i <= l || _wcsnicmp(p->s + p->i, p->macros[k].name, (size_t)l) || p->s[p->i + l] != ':') continue;
        p->i += l + 1;
        Node *sub;
        if (p->macro_depth >= 8) { fail(p, L"A macro uses itself: %ls:", p->macros[k].name); return node(Q_TRUE); }
        Parser mp = { p->macros[k].search, 0, (int)wcslen(p->macros[k].search), p->macros[k].opts, p->err, p->errcap, false, p->depth, -1,
                      p->macros, p->nmacros, p->macro_depth + 1 };
        sub = and_list(&mp, 0);
        if (mp.failed) p->failed = true;
        bool q;
        wchar_t *v = at_end_of_term(p, group) ? wdup(L"") : word(p, group, &q);
        if (*v) { Node *all = node(Q_AND); add_kid(all, sub); add_kid(all, text_node(p, T_ALL, v, o)); sub = all; }
        xfree(v);
        return sub;
    }
    if (f < 0 && p->n - p->i >= 6 && !_wcsnicmp(p->s + p->i, L"count:", 6))
    {
        p->i += 6;
        bool q; wchar_t *v = word(p, group, &q);
        bool whole = v[0] != 0;
        for (const wchar_t *c = v; *c && whole; c++) whole = *c >= '0' && *c <= '9';
        errno = 0; long long lv = wcstoll(v, NULL, 10);
        if (errno == ERANGE) whole = false;   // a number too big for any field is a bad one, as id: says
        p->limit = lv > INT_MAX ? INT_MAX : (int)lv;
        if (!v[0]) fail(p, L"%ls", L"A value is missing: count:");   // as id: or level: alone
        else if (!whole || p->limit <= 0) fail(p, L"Bad count (a whole number from 1): count:%ls", v);
        xfree(v);
        return node(Q_TRUE);
    }
    bool quoted;
    p->paren_word = regex_paren_word(p, o.regex);
    int raw_at = p->i;
    wchar_t *v = word(p, group, &quoted);
    Node *r;
    if (f < 0) r = text_node(p, T_ALL, v, o);
    else
    {
        // a list: any of its values (a quoted value is one value, ; and all)
        // the list as written: a ; inside quotes is part of its value ("Service Control Manager";disk is two values)
        Node *any = node(Q_OR);
        WBuf part; wb_init(&part);
        bool inq = false;
        for (int k = raw_at; k <= p->i; k++)
        {
            wchar_t c = k < p->i ? p->s[k] : ';';
            if (c == '"') { inq = !inq; continue; }
            if (c != ';' || (inq && k < p->i)) { wb_addc(&part, c); continue; }
            if (part.len)
                add_kid(any, Fields[f].num >= 0 ? num_node(p, Fields[f].num, part.s, Fields[f].name) : text_node(p, Fields[f].text, part.s, o));
            wb_free(&part); wb_init(&part);
        }
        wb_free(&part);
        if (any->nkids == 0) { if (Fields[f].num >= 0) fail(p, L"A value is missing: %ls:", Fields[f].name); else add_kid(any, text_node(p, Fields[f].text, L"", o)); }
        if (any->nkids == 1) { r = any->kids[0]; any->nkids = 0; node_free(any); } else r = any;
    }
    xfree(v);
    return r;
}

static bool keyword(Parser *p, const wchar_t *w)
{
    int l = (int)wcslen(w);
    if (p->n - p->i < l || wcsncmp(p->s + p->i, w, (size_t)l)) return false;
    if (p->i + l < p->n && !is_space(p->s[p->i + l]) && p->s[p->i + l] != ')' && p->s[p->i + l] != '>') return false;   // "a OR)" too
    p->i += l;
    return true;
}

static Node *unary(Parser *p, int group)
{
    skip(p);
    p->empty = false;
    if (p->i >= p->n || p->s[p->i] == '|' || (group && (p->s[p->i] == '>' || p->s[p->i] == ')'))) { p->empty = true; return node(Q_TRUE); }
    wchar_t c = p->s[p->i];
    if (c == '!' || keyword(p, L"NOT"))
    {
        if (c == '!') p->i++;
        if (++p->depth > 200) { fail(p, L"%ls", L"The search is nested too deeply."); return node(Q_TRUE); }
        Node *kid = unary(p, group);
        p->depth--;
        if (p->empty) return kid;   // a NOT with nothing after it (still being typed): no "not anything" (0 events)
        Node *n = node(Q_NOT);
        add_kid(n, kid);
        return n;
    }
    if (c == '<' || (c == '(' && !regex_paren_word(p, p->o.regex)))
    {
        wchar_t close = c == '<' ? '>' : ')';
        p->i++;
        if (++p->depth > 200) { fail(p, L"%ls", L"The search is nested too deeply."); return node(Q_TRUE); }
        Node *n = and_list(p, 1);
        p->depth--;
        skip(p);
        if (p->i < p->n && p->s[p->i] == close) p->i++;
        return n;
    }
    return term(p, group);
}

static Node *or_list(Parser *p, int group)
{
    Node *first = unary(p, group);
    bool first_empty = p->empty;   // "| a": nothing before the bar
    Node *any = NULL;
    for (;;)
    {
        int save = p->i;
        skip(p);
        bool bar = p->i < p->n && p->s[p->i] == '|';
        if (bar) p->i++;
        else if (!keyword(p, L"OR")) { p->i = save; break; }
        skip(p);
        if (p->i >= p->n || (group && (p->s[p->i] == '>' || p->s[p->i] == ')'))) break;   // an OR with nothing after it (still being typed): no "or anything"
        if (p->s[p->i] == '|') continue;   // "a || b": the empty alternative is no "or anything" either
        { int at = p->i; if (keyword(p, L"OR")) { p->i = at; continue; } }   // "a OR OR b", "a | OR b": the same
        Node *k = unary(p, group);
        if (p->empty) { node_free(k); continue; }
        if (first_empty) { node_free(first); first = k; first_empty = false; continue; }
        if (!any) { any = node(Q_OR); add_kid(any, first); }
        add_kid(any, k);
    }
    return any ? any : first;
}

static Node *and_list(Parser *p, int group)
{
    Node *all = node(Q_AND);
    for (;;)
    {
        skip(p);
        if (p->i >= p->n || p->failed) break;
        if (group && (p->s[p->i] == '>' || p->s[p->i] == ')')) break;
        if (keyword(p, L"AND") || keyword(p, L"OR")) continue;   // one with nothing before it (still being typed) is left out
        int before = p->i;
        add_kid(all, or_list(p, group));
        if (p->i == before) p->i++;   // a character no rule takes ('|' alone): skipped
    }
    return all;
}

// Cheap tests first: numbers, then texts.
static void order(Node *n)
{
    for (int i = 0; i < n->nkids; i++) order(n->kids[i]);
    if (n->kind != Q_AND) return;
    for (int i = 1; i < n->nkids; i++)
        for (int j = i; j > 0 && n->kids[j]->kind == Q_NUM && n->kids[j - 1]->kind != Q_NUM; j--)
        { Node *t = n->kids[j]; n->kids[j] = n->kids[j - 1]; n->kids[j - 1] = t; }
}

static Node *parse(const wchar_t *text, SearchOptions o, const Macro *macros, int nmacros, wchar_t *err, int errcap, int *limit)
{
    Parser p = { text ? text : L"", 0, text ? (int)wcslen(text) : 0, o, err, errcap, false, 0, -1, macros, nmacros, 0 };
    Node *root = and_list(&p, 0);
    if (p.failed) { node_free(root); return NULL; }
    if (p.limit > 0) *limit = p.limit;
    return root;
}

Query *query_build(const wchar_t *text, SearchOptions o, const wchar_t *filter, SearchOptions fo, const Macro *macros, int nmacros,
                   wchar_t *err, int errcap)
{
    err[0] = 0;
    int limit = -1;
    Node *root = parse(text, o, macros, nmacros, err, errcap, &limit);
    if (!root) return NULL;
    if (filter && *filter)
    {
        wchar_t ferr[300];
        Node *f = parse(filter, fo, macros, nmacros, ferr, 300, &limit);
        if (!f) { swprintf(err, errcap, L"The filter: %ls", ferr); node_free(root); return NULL; }
        Node *all = node(Q_AND);
        add_kid(all, f); add_kid(all, root);
        root = all;
    }
    order(root);
    Query *q = xcalloc(1, sizeof(Query));
    q->root = root; q->limit = limit;
    return q;
}

Query *query_parse(const wchar_t *text, SearchOptions o, wchar_t *err, int errcap)
{
    SearchOptions none = { 0 };
    return query_build(text, o, NULL, none, NULL, 0, err, errcap);
}

void query_free(Query *q) { if (q) { node_free(q->root); xfree(q); } }
int query_limit(const Query *q) { return q->limit; }

static bool exhausted(const Node *n)
{
    for (int i = 0; i < n->nkids; i++) if (exhausted(n->kids[i])) return true;
    return n->pat.re && regex_exhausted(n->pat.re);
}

// The last run stopped early: a regular expression too costly to try on every text (its results are incomplete).
bool query_incomplete(const Query *q) { return exhausted(q->root); }

// ------------------------------------------------------------------ running

static bool eval(Node *n, const Store *s, int i)
{
    switch (n->kind)
    {
    case Q_TRUE: return true;
    case Q_AND: for (int k = 0; k < n->nkids; k++) if (!eval(n->kids[k], s, i)) return false; return true;
    case Q_OR: for (int k = 0; k < n->nkids; k++) if (eval(n->kids[k], s, i)) return true; return false;
    case Q_NOT: return !eval(n->kids[0], s, i);
    case Q_NUM:
    {
        int64_t v;
        switch (n->num)
        {
        case N_ID: v = s->id[i]; break;
        case N_LEVEL:   // as shown (level:information finds a level 16 shown as Information), or as recorded (level:16,
            // level:0, level:>5): the recorded number only for a range of no shown level, so level:<3 is not Information
            if ((n->lo >= 6 || n->hi <= 1) && s->level[i] >= n->lo && s->level[i] < n->hi) return true;
            v = SHOWN_LEVEL(s->level[i]); break;
        case N_PID: v = s->pid[i]; break;
        case N_RECORD: v = (int64_t)s->record[i]; break;
        default: v = s->time[i]; break;
        }
        return v >= n->lo && v < n->hi;
    }
    case Q_TEXT:
    {
        if (n->also_id && s->id[i] == n->idval) return true;
        if (n->also_level && SHOWN_LEVEL(s->level[i]) == n->also_level) return true;   // as shown
        Pat *pt = &n->pat;
        int f = n->fields;
        return ((f & T_MESSAGE) && pat_match(pt, s, s->message[i])) || ((f & T_SOURCE) && pat_match(pt, s, s->provider[i])) ||
               ((f & T_LOG) && pat_match(pt, s, s->ch[s->channel[i]].name)) || ((f & T_TASK) && pat_match(pt, s, s->task_name[i])) ||
               ((f & T_DATA) && pat_match(pt, s, s->data[i])) || ((f & T_COMPUTER) && pat_match(pt, s, s->computer[i])) ||
               ((f & T_USER) && pat_match(pt, s, s->user[i]));
    }
    }
    return false;
}

// The memos are by string id: cleared and sized for the store before each search (its strings may have been
// renumbered, or added), so that the search's threads never resize them.
static void prepare(Node *n, int nstr)
{
    for (int i = 0; i < n->nkids; i++) prepare(n->kids[i], nstr);
    if (n->kind != Q_TEXT) return;
    if (n->pat.re) regex_reset(n->pat.re);
    if (n->pat.nmemo < nstr) { xfree(n->pat.memo); n->pat.memo = xmalloc((size_t)(nstr ? nstr : 1)); n->pat.nmemo = nstr; }
    memset(n->pat.memo, 0, (size_t)n->pat.nmemo);
}

static int newest_first(void *ctx, const void *a, const void *b)
{
    const Store *s = ctx;
    int x = *(const int *)a, y = *(const int *)b;
    if (s->time[x] != s->time[y]) return s->time[x] > s->time[y] ? -1 : 1;
    if (s->record[x] != s->record[y]) return s->record[x] > s->record[y] ? -1 : 1;
    return x > y ? -1 : x < y;
}

// A search runs on every core: the events in chunks, taken in turn by the threads (the calling one too); each chunk's
// hits are written at the chunk's own place, then put together in order.
enum { CHUNK = 4096 };
typedef struct {
    Query *q; const Store *s; const uint8_t *channels; int64_t lo, hi;
    int *hits, *counts, nchunks;
    volatile LONG next;
} Run;

static void run_chunks(Run *r)
{
    for (LONG c; (c = InterlockedIncrement(&r->next) - 1) < r->nchunks;)
    {
        const Store *s = r->s;
        int b = c * CHUNK, e = b + CHUNK < s->n ? b + CHUNK : s->n, k = b;
        for (int i = b; i < e; i++)
        {
            if (s->dead[i] || (r->channels && !r->channels[s->channel[i]]) || s->time[i] < r->lo || s->time[i] >= r->hi) continue;
            if (eval(r->q->root, s, i)) r->hits[k++] = i;
        }
        r->counts[c] = k - b;
    }
}

static void CALLBACK run_work(PTP_CALLBACK_INSTANCE inst, void *ctx, PTP_WORK w) { (void)inst; (void)w; run_chunks(ctx); }

int *query_run(Query *q, const Store *s, const uint8_t *channels, int64_t lo, int64_t hi, int *n)
{
    prepare(q->root, s->nstr);
    int *hits = xmalloc((size_t)(s->n ? s->n : 1) * sizeof(int));
    Run r = { q, s, channels, lo, hi, hits, NULL, (s->n + CHUNK - 1) / CHUNK, 0 };
    r.counts = xcalloc((size_t)(r.nchunks ? r.nchunks : 1), sizeof(int));
    int helpers = (int)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS) - 1;
    if (helpers > r.nchunks - 1) helpers = r.nchunks - 1;
    if (helpers > 31) helpers = 31;
    PTP_WORK w = helpers > 0 ? CreateThreadpoolWork(run_work, &r, NULL) : NULL;
    for (int i = 0; w && i < helpers; i++) SubmitThreadpoolWork(w);
    run_chunks(&r);
    if (w) { WaitForThreadpoolWorkCallbacks(w, FALSE); CloseThreadpoolWork(w); }
    int k = 0;
    for (int c = 0; c < r.nchunks; c++)
    {
        if (r.counts[c] && k != c * CHUNK) memmove(hits + k, hits + c * CHUNK, (size_t)r.counts[c] * sizeof(int));
        k += r.counts[c];
    }
    xfree(r.counts);
    qsort_s(hits, (size_t)k, sizeof(int), newest_first, (void *)s);
    if (q->limit > 0 && k > q->limit) k = q->limit;
    *n = k;
    return hits;
}

// ------------------------------------------------------------------ sorting

typedef struct { const Store *s; int column; int dir; } SortCtx;

static int text_cmp(const Store *s, uint32_t a, uint32_t b) { return a == b ? 0 : CompareStringOrdinal(store_str(s, a), store_len(s, a), store_str(s, b), store_len(s, b), TRUE) - 2; }

static int by_column(void *ctx, const void *pa, const void *pb)
{
    const SortCtx *c = ctx;
    const Store *s = c->s;
    int a = *(const int *)pa, b = *(const int *)pb, r = 0;
    switch (c->column)
    {
    case COL_LEVEL: { int la = SHOWN_LEVEL(s->level[a]), lb = SHOWN_LEVEL(s->level[b]); r = (la > lb) - (la < lb); break; }   // Critical first
    case COL_SOURCE: r = text_cmp(s, s->provider[a], s->provider[b]); break;
    case COL_ID: r = (s->id[a] > s->id[b]) - (s->id[a] < s->id[b]); break;
    case COL_TASK: r = text_cmp(s, s->task_name[a], s->task_name[b]); break;
    case COL_LOG: r = text_cmp(s, s->ch[s->channel[a]].name, s->ch[s->channel[b]].name); break;
    case COL_USER: r = text_cmp(s, s->user[a], s->user[b]); break;
    case COL_COMPUTER: r = text_cmp(s, s->computer[a], s->computer[b]); break;
    case COL_PID: r = (s->pid[a] > s->pid[b]) - (s->pid[a] < s->pid[b]); break;
    case COL_RECORD: r = (s->record[a] > s->record[b]) - (s->record[a] < s->record[b]); break;
    case COL_MESSAGE: r = text_cmp(s, s->message[a], s->message[b]); break;
    default: break;
    }
    if (r) return r * c->dir;
    // ties, and Date and Time itself: by time (newest first unless Date and Time is sorted ascending)
    int tdir = c->column == COL_TIME ? c->dir : -1;
    if (s->time[a] != s->time[b]) return (s->time[a] > s->time[b] ? 1 : -1) * tdir;
    if (s->record[a] != s->record[b]) return (s->record[a] > s->record[b] ? 1 : -1) * tdir;
    return (a > b) - (a < b);
}

void results_sort(int *hits, int n, const Store *s, int column, bool desc)
{
    SortCtx c = { s, column, desc ? -1 : 1 };
    qsort_s(hits, (size_t)n, sizeof(int), by_column, &c);
}
