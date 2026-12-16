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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

// Text fields, as bits.
enum { T_MESSAGE = 1, T_SOURCE = 2, T_LOG = 4, T_TASK = 8, T_DATA = 16, T_COMPUTER = 32, T_USER = 64, T_ALL = 127 };
enum { N_ID, N_LEVEL, N_PID, N_RECORD, N_TIME };
typedef enum { Q_AND, Q_OR, Q_NOT, Q_TEXT, Q_NUM, Q_TRUE } Kind;

typedef struct {
    wchar_t *pat; int len;          // as compared: folded when neither case nor diacritics count
    bool wild, ww, match_case, diacritics;
    Regex *re;
    uint8_t *memo; int nmemo;       // per string id: 0 not known yet, 1 no, 2 yes
} Pat;

typedef struct Node {
    Kind kind;
    struct Node **kids; int nkids;
    int fields;                     // Q_TEXT
    bool also_id; uint16_t idval;   // Q_TEXT: a number is also an event ID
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
} Parser;

static Node *node(Kind k) { Node *n = xcalloc(1, sizeof(Node)); n->kind = k; return n; }

static void add_kid(Node *p, Node *k)
{
    p->kids = xrealloc(p->kids, (size_t)(p->nkids + 1) * sizeof(Node *));
    p->kids[p->nkids++] = k;
}

static void node_free(Node *n)
{
    if (!n) return;
    for (int i = 0; i < n->nkids; i++) node_free(n->kids[i]);
    xfree(n->kids); xfree(n->pat.pat); xfree(n->pat.memo);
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
    while (p->i < p->n && !at_end_of_term(p, group))
    {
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
        return true;
    }
    pt->pat = wdupn(v, len); pt->len = len;
    if (!pt->match_case) w_lower(pt->pat, len);
    if (!pt->match_case && !pt->diacritics) w_fold(pt->pat, len);
    pt->wild = wcschr(pt->pat, '*') || wcschr(pt->pat, '?');
    if (pt->wild)
    {
        // anywhere in the text, as a plain word is
        wchar_t *w = xmalloc(((size_t)len + 3) * sizeof(wchar_t));
        swprintf(w, (size_t)len + 3, L"*%ls*", pt->pat);
        xfree(pt->pat); pt->pat = w; pt->len = len + 2;
    }
    return true;
}

static bool word_char(wchar_t c) { return iswalnum(c) || c == '_'; }

static bool find(const wchar_t *s, int n, const Pat *pt)
{
    if (pt->len == 0) return true;
    for (int i = 0; i + pt->len <= n; i++)
    {
        if (s[i] != pt->pat[0] || wmemcmp(s + i, pt->pat, (size_t)pt->len)) continue;
        if (!pt->ww) return true;
        if ((i == 0 || !word_char(s[i - 1])) && (i + pt->len == n || !word_char(s[i + pt->len]))) return true;
    }
    return false;
}

static bool pat_test(const Pat *pt, const Store *st, uint32_t id)
{
    const wchar_t *s; int n = store_len(st, id);
    wchar_t *tmp = NULL;
    if (pt->re) return regex_match(pt->re, store_str(st, id), n);
    if (!pt->match_case && !pt->diacritics) s = store_fold(st, id);
    else if (!pt->match_case) { tmp = wdupn(store_str(st, id), n); w_lower(tmp, n); s = tmp; }
    else s = store_str(st, id);
    bool r = pt->wild ? w_wildcard(pt->pat, pt->len, s, n) : find(s, n, pt);
    xfree(tmp);
    return r;
}

// Each text is tested once per search: the answer is kept by string id.
static bool pat_match(Pat *pt, const Store *st, uint32_t id)
{
    if (pt->nmemo < st->nstr) { pt->memo = xrealloc(pt->memo, (size_t)st->nstr); memset(pt->memo + pt->nmemo, 0, (size_t)(st->nstr - pt->nmemo)); pt->nmemo = st->nstr; }
    uint8_t m = pt->memo[id];
    if (!m) { m = pat_test(pt, st, id) ? 2 : 1; pt->memo[id] = m; }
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
    }
    pat_init(p, &n->pat, v, o);
    return n;
}

static Node *and_list(Parser *p, int group);

// field:value, or a plain word. The value may be a list (a;b;c): any of them.
static Node *term(Parser *p, int group)
{
    SearchOptions o = p->o;
    // modifiers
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
    if (f < 0 && p->n - p->i > 6 && !_wcsnicmp(p->s + p->i, L"count:", 6))
    {
        p->i += 6;
        bool q; wchar_t *v = word(p, group, &q);
        p->limit = _wtoi(v);
        if (p->limit <= 0) fail(p, L"Bad count: count:%ls", v);
        xfree(v);
        return node(Q_TRUE);
    }
    bool quoted;
    wchar_t *v = word(p, group, &quoted);
    Node *r;
    if (f < 0) r = text_node(p, T_ALL, v, o);
    else
    {
        // a list: any of its values (a quoted value is one value, ; and all)
        Node *any = node(Q_OR);
        wchar_t *ctx = NULL, *copy = wdup(v);
        for (wchar_t *part = quoted ? copy : wcstok(copy, L";", &ctx); part; part = quoted ? NULL : wcstok(NULL, L";", &ctx))
            add_kid(any, Fields[f].num >= 0 ? num_node(p, Fields[f].num, part, Fields[f].name) : text_node(p, Fields[f].text, part, o));
        xfree(copy);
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
    if (p->i + l < p->n && !is_space(p->s[p->i + l])) return false;
    p->i += l;
    return true;
}

static Node *unary(Parser *p, int group)
{
    skip(p);
    if (p->i >= p->n) return node(Q_TRUE);
    wchar_t c = p->s[p->i];
    if (c == '!' || keyword(p, L"NOT"))
    {
        if (c == '!') p->i++;
        if (++p->depth > 200) { fail(p, L"%ls", L"The search is nested too deeply."); return node(Q_TRUE); }
        Node *n = node(Q_NOT);
        add_kid(n, unary(p, group));
        p->depth--;
        return n;
    }
    if (c == '<' || c == '(')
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
    Node *any = NULL;
    for (;;)
    {
        int save = p->i;
        skip(p);
        bool bar = p->i < p->n && p->s[p->i] == '|';
        if (bar) p->i++;
        else if (!keyword(p, L"OR")) { p->i = save; break; }
        if (!any) { any = node(Q_OR); add_kid(any, first); }
        add_kid(any, unary(p, group));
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
        if (keyword(p, L"AND")) continue;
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
        case N_LEVEL: v = s->level[i] == 0 ? 4 : s->level[i]; break;   // LogAlways shows as Information
        case N_PID: v = s->pid[i]; break;
        case N_RECORD: v = (int64_t)s->record[i]; break;
        default: v = s->time[i]; break;
        }
        return v >= n->lo && v < n->hi;
    }
    case Q_TEXT:
    {
        if (n->also_id && s->id[i] == n->idval) return true;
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

// The memos are by string id: a store whose strings were renumbered (compacted) needs them cleared.
static void forget(Node *n)
{
    for (int i = 0; i < n->nkids; i++) forget(n->kids[i]);
    if (n->pat.memo) memset(n->pat.memo, 0, (size_t)n->pat.nmemo);
}

static int newest_first(void *ctx, const void *a, const void *b)
{
    const Store *s = ctx;
    int x = *(const int *)a, y = *(const int *)b;
    if (s->time[x] != s->time[y]) return s->time[x] > s->time[y] ? -1 : 1;
    if (s->record[x] != s->record[y]) return s->record[x] > s->record[y] ? -1 : 1;
    return x > y ? -1 : x < y;
}

int *query_run(Query *q, const Store *s, const uint8_t *channels, int64_t lo, int64_t hi, int *n)
{
    forget(q->root);
    int *hits = xmalloc((size_t)(s->n ? s->n : 1) * sizeof(int));
    int k = 0;
    for (int i = 0; i < s->n; i++)
    {
        if (s->dead[i] || (channels && !channels[s->channel[i]]) || s->time[i] < lo || s->time[i] >= hi) continue;
        if (eval(q->root, s, i)) hits[k++] = i;
    }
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
    case COL_LEVEL: { int la = s->level[a] ? s->level[a] : 4, lb = s->level[b] ? s->level[b] : 4; r = (la > lb) - (la < lb); break; }   // Critical first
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
