// A small JSON reader and writer: QuickSearchN's (settings.c), unchanged but for the names it exports.
#include "app.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

typedef struct { const wchar_t *p; bool bad; } JP;

void jfree(JVal *v)
{
    if (!v) return;
    for (int i = 0; i < v->count; i++) { jfree(v->items[i]); if (v->keys) xfree(v->keys[i]); }
    xfree(v->items); xfree(v->keys); xfree(v->s); xfree(v);
}

static void jws(JP *j) { while (*j->p && iswspace(*j->p)) j->p++; }

static wchar_t *jstring(JP *j)
{
    WBuf b; wb_init(&b);
    j->p++;   // "
    while (*j->p && *j->p != '"')
    {
        wchar_t c = *j->p++;
        if (c == '\\')
        {
            wchar_t e = *j->p++;
            switch (e)
            {
            case 'n': c = '\n'; break; case 't': c = '\t'; break; case 'r': c = '\r'; break; case 'b': c = '\b'; break; case 'f': c = '\f'; break;
            case 'u': { unsigned v = 0; for (int k = 0; k < 4 && *j->p; k++) v = v * 16 + (iswdigit(*j->p) ? *j->p - '0' : (towlower(*j->p) - 'a' + 10)), j->p++; c = (wchar_t)v; break; }
            case 0: j->bad = true; wb_free(&b); return wdup(L"");
            default: c = e; break;
            }
        }
        wb_addc(&b, c);
    }
    if (*j->p == '"') j->p++; else j->bad = true;
    if (!b.s) wb_addn(&b, L"", 0);
    return b.s;
}

static JVal *jvalue(JP *j, int depth)
{
    JVal *v = xcalloc(1, sizeof(JVal));
    jws(j);
    if (depth > 64) { j->bad = true; return v; }
    wchar_t c = *j->p;
    if (c == '{' || c == '[')
    {
        bool obj = c == '{';
        v->t = obj ? J_OBJ : J_ARR;
        j->p++;
        int cap = 0;
        jws(j);
        if (*j->p == (obj ? '}' : ']')) { j->p++; return v; }
        while (!j->bad)
        {
            wchar_t *key = NULL;
            if (obj)
            {
                jws(j);
                if (*j->p != '"') { j->bad = true; break; }
                key = jstring(j);
                jws(j);
                if (*j->p != ':') { xfree(key); j->bad = true; break; }
                j->p++;
            }
            JVal *item = jvalue(j, depth + 1);
            if (v->count == cap)
            {
                cap = cap ? cap * 2 : 8;
                v->items = xrealloc(v->items, (size_t)cap * sizeof(JVal *));
                if (obj) v->keys = xrealloc(v->keys, (size_t)cap * sizeof(wchar_t *));
            }
            v->items[v->count] = item;
            if (obj) v->keys[v->count] = key;
            v->count++;
            jws(j);
            if (*j->p == ',') { j->p++; continue; }
            if (*j->p == (obj ? '}' : ']')) { j->p++; break; }
            j->bad = true;
        }
    }
    else if (c == '"') { v->t = J_STR; v->s = jstring(j); }
    else if (!wcsncmp(j->p, L"true", 4)) { v->t = J_BOOL; v->b = true; j->p += 4; }
    else if (!wcsncmp(j->p, L"false", 5)) { v->t = J_BOOL; j->p += 5; }
    else if (!wcsncmp(j->p, L"null", 4)) { v->t = J_NULL; j->p += 4; }
    else { wchar_t *end; v->t = J_NUM; v->n = wcstod(j->p, &end); if (end == j->p) j->bad = true; j->p = end; }
    return v;
}

JVal *jget(const JVal *o, const wchar_t *key)
{
    if (!o || o->t != J_OBJ) return NULL;
    for (int i = 0; i < o->count; i++) if (!wcscmp(o->keys[i], key)) return o->items[i];
    return NULL;
}
bool jbool(const JVal *o, const wchar_t *key, bool def) { JVal *v = jget(o, key); return v && v->t == J_BOOL ? v->b : def; }
const wchar_t *jstr(const JVal *o, const wchar_t *key, const wchar_t *def) { JVal *v = jget(o, key); return v && v->t == J_STR ? v->s : def; }
double jnum(const JVal *o, const wchar_t *key, double def) { JVal *v = jget(o, key); return v && v->t == J_NUM ? v->n : def; }

JVal *json_read_file(const wchar_t *path)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    JVal *o = NULL;
    DWORD size = GetFileSize(h, NULL), got = 0;
    if (size < 16 * 1024 * 1024)
    {
        char *raw = xmalloc((size_t)size + 1);
        ReadFile(h, raw, size, &got, NULL);
        int skip = got >= 3 && (uint8_t)raw[0] == 0xEF && (uint8_t)raw[1] == 0xBB && (uint8_t)raw[2] == 0xBF ? 3 : 0;
        wchar_t *text = utf8_to_wdup((uint8_t *)raw + skip, (int)got - skip);
        JP j = { text, false };
        o = jvalue(&j, 0);
        if (j.bad) { jfree(o); o = NULL; }
        xfree(text); xfree(raw);
    }
    CloseHandle(h);
    return o;
}

JVal *jnew(JType t) { JVal *v = xcalloc(1, sizeof(JVal)); v->t = t; return v; }
JVal *jstr_new(const wchar_t *s) { JVal *v = jnew(J_STR); v->s = wdup(s ? s : L""); return v; }   // NULL (an unset text) is ""
JVal *jbool_new(bool b) { JVal *v = jnew(J_BOOL); v->b = b; return v; }
JVal *jnum_new(double n) { JVal *v = jnew(J_NUM); v->n = n; return v; }

void jadd(JVal *a, const wchar_t *key, JVal *item)
{
    a->items = xrealloc(a->items, ((size_t)a->count + 1) * sizeof(JVal *));
    if (a->t == J_OBJ) { a->keys = xrealloc(a->keys, ((size_t)a->count + 1) * sizeof(wchar_t *)); a->keys[a->count] = wdup(key); }
    a->items[a->count++] = item;
}

// Sets key (replacing its value, or added at the end).
void jset(JVal *o, const wchar_t *key, JVal *v)
{
    for (int i = 0; i < o->count; i++) if (!wcscmp(o->keys[i], key)) { jfree(o->items[i]); o->items[i] = v; return; }
    jadd(o, key, v);
}

static void jwrite_str(WBuf *b, const wchar_t *s)
{
    wb_addc(b, '"');
    for (; *s; s++)
    {
        wchar_t c = *s;
        if (c == '"' || c == '\\') { wb_addc(b, '\\'); wb_addc(b, c); }
        else if (c == '\n') wb_add(b, L"\\n");
        else if (c == '\r') wb_add(b, L"\\r");
        else if (c == '\t') wb_add(b, L"\\t");
        else if (c < 0x20) { wchar_t u[8]; swprintf(u, 8, L"\\u%04x", c); wb_add(b, u); }
        else wb_addc(b, c);
    }
    wb_addc(b, '"');
}

// Compact inside; the top level and the objects in it one key per line, as the C# version writes it.
static void jwrite(WBuf *b, const JVal *v, int depth)
{
    switch (v->t)
    {
    case J_NULL: wb_add(b, L"null"); break;
    case J_BOOL: wb_add(b, v->b ? L"true" : L"false"); break;
    case J_NUM:
    {
        wchar_t n[64];
        if (v->n == (double)(int64_t)v->n) swprintf(n, 64, L"%lld", (long long)v->n); else swprintf(n, 64, L"%.17g", v->n);
        wb_add(b, n);
        break;
    }
    case J_STR: jwrite_str(b, v->s); break;
    case J_ARR:
        wb_addc(b, '[');
        for (int i = 0; i < v->count; i++) { if (i) wb_addc(b, ','); jwrite(b, v->items[i], depth + 1); }
        wb_addc(b, ']');
        break;
    case J_OBJ:
    {
        bool lines = depth <= 1;
        wb_addc(b, '{');
        for (int i = 0; i < v->count; i++)
        {
            if (i) wb_addc(b, ',');
            if (lines) { wb_addc(b, '\n'); for (int k = 0; k <= depth; k++) wb_add(b, L"  "); }
            jwrite_str(b, v->keys[i]);
            wb_add(b, lines ? L": " : L":");
            jwrite(b, v->items[i], depth + 1);
        }
        if (lines && v->count) { wb_addc(b, '\n'); for (int k = 0; k < depth; k++) wb_add(b, L"  "); }
        wb_addc(b, '}');
        break;
    }
    }
}

bool json_write_file(const wchar_t *path, const JVal *o, wchar_t *err, int errcap)
{
    WBuf b; wb_init(&b);
    jwrite(&b, o, 0);
    wb_addc(&b, '\n');
    int cap = b.len * 3 + 1;
    char *utf8 = xmalloc((size_t)cap);
    int n = WideCharToMultiByte(CP_UTF8, 0, b.s, b.len, utf8, cap, NULL, NULL);
    wb_free(&b);
    wchar_t dir[MAX_PATH], tmp[MAX_PATH];
    wcscpy(dir, path); *wcsrchr(dir, '\\') = 0;
    CreateDirectoryW(dir, NULL);
    swprintf(tmp, MAX_PATH, L"%ls.tmp", path);
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    bool ok = h != INVALID_HANDLE_VALUE;
    if (ok) { DWORD w; ok = WriteFile(h, utf8, (DWORD)n, &w, NULL) && w == (DWORD)n; CloseHandle(h); }
    if (ok) ok = MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING) != 0;
    if (!ok) { if (err) swprintf(err, errcap, L"could not write %ls (error %lu)", path, GetLastError()); DeleteFileW(tmp); }
    xfree(utf8);
    return ok;
}

