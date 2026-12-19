// The error code glossary: the system error codes (Win32), HRESULTs, NTSTATUS values and bug checks of Windows.
// The names come from the Windows SDK's headers (src/errcodes.h, made by tools/gen-errcodes.py); the descriptions
// from Windows itself (FormatMessage: the system's message table, ntdll's for NTSTATUS), so they are those of the
// Windows the program runs on; the bug checks from the program's own table (crash.c).

#include "qes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include "errcodes.h"

static wchar_t **descs;   // err_desc's cache

int err_count(void) { return NERRCODES; }
const ErrCode *err_get(int i) { return i >= 0 && i < NERRCODES ? &ErrCodes[i] : NULL; }

const wchar_t *err_kind_name(int kind)
{
    static const wchar_t *const Names[ERR_KINDS] = { L"System error code", L"HRESULT", L"NTSTATUS", L"Bug check (stop code)" };
    return kind >= 0 && kind < ERR_KINDS ? Names[kind] : L"";
}

static wchar_t *system_text(uint32_t code, HMODULE from)
{
    wchar_t *buf = NULL;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_IGNORE_INSERTS | (from ? FORMAT_MESSAGE_FROM_HMODULE : FORMAT_MESSAGE_FROM_SYSTEM);
    DWORD n = FormatMessageW(flags, from, code, 0, (wchar_t *)&buf, 0, NULL);
    if (!n || !buf) { if (buf) LocalFree(buf); return NULL; }
    while (n && iswspace(buf[n - 1])) buf[--n] = 0;
    // the inserts Windows fills in at run time (%1, %2!s!, %p, %hs, 0x%08lx…) have no value here: "…"
    wchar_t *r = xmalloc(((size_t)n * 3 + 1) * sizeof(wchar_t));
    int k = 0;
    for (DWORD i = 0; i < n; i++)
    {
        if (buf[i] == '%' && i + 1 < n && (iswalnum(buf[i + 1]) || buf[i + 1] == '!'))
        {
            i++;
            if (iswdigit(buf[i]) && buf[i] != '0')                          // %1 … %99, then an optional !format!
            {
                while (i + 1 < n && iswdigit(buf[i + 1])) i++;
                if (i + 1 < n && buf[i + 1] == '!') { i++; while (i + 1 < n && buf[i + 1] != '!') i++; if (i + 1 < n) i++; }
            }
            else                                                            // printf style: flags, width, size, type
            {
                while (i < n && (iswdigit(buf[i]) || wcschr(L"lhLwIq#-+ .", buf[i]))) i++;
                if (i >= n) i = n - 1;
            }
            r[k++] = 0x2026;
            continue;
        }
        r[k++] = buf[i];
    }
    r[k] = 0;
    LocalFree(buf);
    return r;
}

const wchar_t *err_desc(int i)
{
    if (i < 0 || i >= NERRCODES) return L"";
    if (!descs) descs = xcalloc(NERRCODES, sizeof(wchar_t *));
    if (descs[i]) return descs[i];
    const ErrCode *e = &ErrCodes[i];
    wchar_t *t = NULL;
    static HMODULE ntdll;
    if (!ntdll) ntdll = GetModuleHandleW(L"ntdll.dll");
    switch (e->kind)
    {
    case ERR_WIN32: t = system_text(e->code, NULL); break;
    case ERR_HRESULT:
        // S_OK and S_FALSE are 0 and 1: Windows would describe the system error codes 0 and 1 instead
        if (e->code == 0) t = wdup(L"Success.");
        else if (e->code == 1) t = wdup(L"Success, with a false or empty answer (the call worked but did nothing, or the condition is false).");
        else t = system_text(e->code, NULL);
        break;
    case ERR_NTSTATUS: t = system_text(e->code, ntdll); if (!t) t = system_text(e->code, NULL); break;
    case ERR_BUGCHECK:
    {
        WBuf b; wb_init(&b);
        crash_bugcheck_text(e->code, &b);
        if (b.len)
        {
            wchar_t *end = wcsstr(b.s, L"\r\n");   // the first line: what it means
            if (end) *end = 0;
            t = wdup(b.s);
        }
        wb_free(&b);
        break;
    }
    }
    descs[i] = t ? t : wdup(L"");
    return descs[i];
}

void err_doc_url(int i, wchar_t *url, int cap)
{
    const ErrCode *e = err_get(i);
    url[0] = 0;
    if (!e) return;
    switch (e->kind)
    {
    case ERR_WIN32:
    {
        static const struct { uint32_t to; const wchar_t *slug; } Pages[] = {
            { 499, L"0-499" }, { 999, L"500-999" }, { 1299, L"1000-1299" }, { 1699, L"1300-1699" }, { 3999, L"1700-3999" },
            { 5999, L"4000-5999" }, { 8199, L"6000-8199" }, { 8999, L"8200-8999" }, { 11999, L"9000-11999" }, { 15999, L"12000-15999" } };
        const wchar_t *slug = NULL;
        for (size_t k = 0; k < sizeof(Pages) / sizeof(*Pages); k++) if (e->code <= Pages[k].to) { slug = Pages[k].slug; break; }
        if (slug) swprintf(url, cap, L"https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes--%ls-", slug);
        else swprintf(url, cap, L"https://learn.microsoft.com/en-us/windows/win32/debug/system-error-codes");
        break;
    }
    case ERR_HRESULT: swprintf(url, cap, L"https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-erref/705fb797-2175-4a90-b5a3-3918024b10b8"); break;
    case ERR_NTSTATUS: swprintf(url, cap, L"https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-erref/596a1078-e883-4972-9bbc-49e60bebca55"); break;
    case ERR_BUGCHECK: swprintf(url, cap, L"https://learn.microsoft.com/en-us/windows-hardware/drivers/debugger/bug-check-code-reference2"); break;
    }
}

static int find_code(int kind, uint32_t code)
{
    int lo = 0, hi = NERRCODES - 1;   // sorted by kind, then code
    while (lo <= hi)
    {
        int m = (lo + hi) / 2;
        const ErrCode *e = &ErrCodes[m];
        if (e->kind < kind || (e->kind == kind && e->code < code)) lo = m + 1; else hi = m - 1;
    }
    return lo < NERRCODES && ErrCodes[lo].kind == kind && ErrCodes[lo].code == code ? lo : -1;
}

void err_text(int i, WBuf *b)
{
    const ErrCode *e = err_get(i);
    if (!e) return;
    wchar_t t[600];
    if (e->code < 0x80000000u) swprintf(t, 600, L"%hs\r\n%ls 0x%08X (%u)\r\n\r\n", e->name, err_kind_name(e->kind), e->code, e->code);
    else swprintf(t, 600, L"%hs\r\n%ls 0x%08X (%u, or %d)\r\n\r\n", e->name, err_kind_name(e->kind), e->code, e->code, (int)e->code);
    wb_add(b, t);
    const wchar_t *d = err_desc(i);
    wb_add(b, d[0] ? d : L"(This Windows has no description for it.)");
    wb_add(b, L"\r\n");
    if (e->kind == ERR_BUGCHECK)
    {
        WBuf x; wb_init(&x);
        crash_bugcheck_text(e->code, &x);
        const wchar_t *rest = x.len ? wcsstr(x.s, L"\r\n") : NULL;
        if (rest) wb_add(b, rest);
        wb_free(&x);
    }
    if (e->kind == ERR_HRESULT || e->kind == ERR_NTSTATUS)
    {
        // the parts of the number (Microsoft's MS-ERREF format)
        uint32_t fac = (e->code >> 16) & 0x7FF, low = e->code & 0xFFFF;
        if (e->kind == ERR_HRESULT)
            swprintf(t, 600, L"\r\nParts: %ls, facility %u, code %u (0x%04X).\r\n", e->code & 0x80000000u ? L"failure" : L"success", fac, low, low);
        else
        {
            static const wchar_t *const Sev[4] = { L"success", L"information", L"warning", L"error" };
            swprintf(t, 600, L"\r\nParts: severity %ls, facility %u, code %u (0x%04X).\r\n", Sev[e->code >> 30], fac & 0xFFF, low, low);
        }
        wb_add(b, t);
        if (e->kind == ERR_HRESULT && fac == 7)   // FACILITY_WIN32: a system error code wrapped in an HRESULT
        {
            int w = find_code(ERR_WIN32, low);
            swprintf(t, 600, L"It wraps the system error code %u%ls%hs.\r\n", low, w >= 0 ? L", " : L"", w >= 0 ? ErrCodes[w].name : "");
            wb_add(b, t);
        }
        if (e->kind == ERR_NTSTATUS)
        {
            const wchar_t *x = crash_exception_name(e->code);
            if (x) { wb_add(b, L"\r\nAs a program's crash: "); wb_add(b, x); wb_add(b, L"\r\n"); }
        }
    }
    // the same number in the other families
    int shown = 0;
    for (int k = 0; k < NERRCODES; k++)
    {
        if (k == i || ErrCodes[k].code != e->code) continue;
        swprintf(t, 600, L"%ls%hs (%ls)", shown ? L", " : L"\r\nThe same number is also: ", ErrCodes[k].name, err_kind_name(ErrCodes[k].kind));
        wb_add(b, t);
        if (++shown == 6) break;
    }
    if (shown) wb_add(b, L".\r\n");
}

// A number as written: 5, 0x80070005, 80070005, -2147024891, 0xC0000005L.
static bool parse_number(const wchar_t *s, int n, uint32_t *v);

// The order of the families for a number: written in hex and below 0x10000 it is most often a stop code; otherwise
// the system error codes first.
static int family_rank(int kind, bool hex_small)
{
    static const int Hex[ERR_KINDS] = { 1, 2, 3, 0 }, Dec[ERR_KINDS] = { 0, 1, 2, 3 };
    return hex_small ? Hex[kind] : Dec[kind];
}

static bool parse_number(const wchar_t *s, int n, uint32_t *v)
{
    if (n > 0 && (s[n - 1] == 'L' || s[n - 1] == 'l')) n--;
    if (n <= 0 || n > 24) return false;
    wchar_t t[32]; wmemcpy(t, s, n); t[n] = 0;
    wchar_t *end;
    if (t[0] == '-')
    {
        long long x = wcstoll(t, &end, 10);
        if (*end || x < INT32_MIN) return false;
        *v = (uint32_t)(int32_t)x; return true;
    }
    if ((t[0] == '0' && (t[1] == 'x' || t[1] == 'X')))
    {
        unsigned long long x = wcstoull(t + 2, &end, 16);
        if (*end || !t[2] || x > 0xFFFFFFFFull) return false;
        *v = (uint32_t)x; return true;
    }
    // without 0x, hex only as 8 digits (80070005, C0000005): a shorter word of the letters a-f (bad, cafe) is a word
    bool hexy = n == 8;
    for (int k = 0; k < n; k++) if (!iswxdigit(t[k]) || (!hexy && !iswdigit(t[k]))) return false;
    unsigned long long x = wcstoull(t, &end, hexy ? 16 : 10);
    if (*end || x > 0xFFFFFFFFull) return false;
    *v = (uint32_t)x; return true;
}

static bool has(const wchar_t *hay, const wchar_t *needle)   // case-insensitive
{
    size_t n = wcslen(needle);
    for (; *hay; hay++) if (!_wcsnicmp(hay, needle, n)) return true;
    return false;
}

static bool name_has(const char *name, const wchar_t *needle)
{
    wchar_t w[128]; int k = 0;
    for (; name[k] && k < 127; k++) w[k] = (wchar_t)name[k];
    w[k] = 0;
    return has(w, needle);
}

static bool name_is(const char *name, const wchar_t *w)   // the same name, case aside
{
    for (; *name && *w; name++, w++) if (towlower((wchar_t)*name) != towlower(*w)) return false;
    return !*name && !*w;
}

int err_find(const wchar_t *query, int *out, int cap)
{
    wchar_t tok[16][64]; int nt = 0;
    for (const wchar_t *p = query; *p && nt < 16; )
    {
        while (*p == ' ' || *p == ',' || *p == '|' || *p == ';' || *p == '\t') p++;
        int n = 0;
        while (p[n] && p[n] != ' ' && p[n] != ',' && p[n] != '|' && p[n] != ';' && p[n] != '\t') n++;
        if (!n) break;
        if (n > 63) n = 63;
        wmemcpy(tok[nt], p, n); tok[nt][n] = 0; nt++;
        p += n;
        while (*p && *p != ' ' && *p != ',' && *p != '|' && *p != ';' && *p != '\t') p++;
    }
    int found = 0;
    if (!nt) { for (int i = 0; i < NERRCODES && found < cap; i++) out[found++] = i; return found; }
    uint32_t num[16]; bool numeric = true;
    for (int k = 0; k < nt; k++) if (!parse_number(tok[k], (int)wcslen(tok[k]), &num[k])) { numeric = false; break; }
    if (numeric)
    {
        // each number: every family that has it; an HRESULT of FACILITY_WIN32 also its system error code, and back
        bool hex_small = true;
        for (int k = 0; k < nt; k++) hex_small &= num[k] < 0x10000 && (wcschr(tok[k], 'x') || wcschr(tok[k], 'X'));
        // the codes equal to the number first, then the ones it stands for (0x80070005 → system error 5, and back)
        for (int exact = 1; exact >= 0; exact--)
        for (int pass = 0; pass < ERR_KINDS; pass++)
        for (int i = 0; i < NERRCODES && found < cap; i++)
        {
            if (family_rank(ErrCodes[i].kind, hex_small) != pass) continue;
            const ErrCode *e = &ErrCodes[i];
            bool same = false, derived = false;
            for (int k = 0; k < nt; k++)
            {
                uint32_t v = num[k];
                same |= e->code == v;
                derived |= (e->kind == ERR_WIN32 && (v & 0xFFFF0000u) == 0x80070000u && e->code == (v & 0xFFFF))
                        || (e->kind == ERR_HRESULT && v < 0x10000 && v && e->code == (0x80070000u | v));
            }
            if (exact ? same : derived && !same) out[found++] = i;   // each code once
        }
        return found;
    }
    // a code named exactly as typed first (e_fail: E_FAIL), then every code with all the words
    int exact_at = -1;
    if (nt == 1)
        for (int i = 0; i < NERRCODES && exact_at < 0; i++) if (name_is(ErrCodes[i].name, tok[0])) exact_at = i;
    // the same name more than once: the usual code first (E_FAIL 0x80004005), the old 16-bit forms (0x800000xx) after
    for (int pass = 0; pass < 2 && exact_at >= 0; pass++)
        for (int i = 0; i < NERRCODES && found < cap; i++)
        {
            bool old = ErrCodes[i].kind == ERR_HRESULT && (ErrCodes[i].code & 0xFFFFFF00u) == 0x80000000u;
            if (name_is(ErrCodes[i].name, tok[0]) && old == (pass == 1)) out[found++] = i;
        }
    for (int i = 0; i < NERRCODES && found < cap; i++)
    {
        if (exact_at >= 0 && name_is(ErrCodes[i].name, tok[0])) continue;
        bool all = true;
        for (int k = 0; k < nt && all; k++) all = name_has(ErrCodes[i].name, tok[k]) || has(err_desc(i), tok[k]);
        if (all) out[found++] = i;
    }
    return found;
}

// The error codes in an event's or a crash's text: 0x hex numbers, and the numbers after "error", "code", "status",
// "result" or "hr" (5, 0x5, -2147024891). Those the glossary knows, as a query; how many.
int err_codes_in(const wchar_t *text, wchar_t *query, int cap)
{
    uint32_t seen[12]; int n = 0;
    query[0] = 0;
    if (!text) return 0;
    for (const wchar_t *p = text; *p && n < 12; p++)
    {
        bool start = p == text || !iswalnum(p[-1]);
        if (!start) continue;
        const wchar_t *q = p; int len = 0;
        bool hex = q[0] == '0' && (q[1] == 'x' || q[1] == 'X');
        bool neg = q[0] == '-' && iswdigit(q[1]);
        if (hex) { len = 2; while (iswxdigit(q[len])) len++; if (len < 4) continue; }
        else if (iswdigit(q[0]) || neg)
        {
            // a plain number counts only right after a word that says it is a code
            const wchar_t *w = p; while (w > text && (w[-1] == ' ' || w[-1] == ':' || w[-1] == '=' || w[-1] == '#')) w--;
            const wchar_t *ws = w; while (ws > text && iswalpha(ws[-1])) ws--;
            int wl = (int)(w - ws);
            static const wchar_t *const Says[] = { L"error", L"code", L"status", L"result" };
            bool says = wl == 2 && !_wcsnicmp(ws, L"hr", 2);   // the word before ends with one of these
            for (int k = 0; k < 4 && !says; k++) { int sl = (int)wcslen(Says[k]); says = wl >= sl && !_wcsnicmp(w - sl, Says[k], sl); }
            if (!says) continue;
            len = neg ? 1 : 0; while (iswdigit(q[len])) len++;
        }
        else continue;
        if (iswalnum(q[len]) || (q[len] == '.' && iswdigit(q[len + 1]))) { p += len; continue; }   // part of a version, a GUID, a path
        uint32_t v;
        if (!parse_number(q, len, &v) || v == 0) { p += len - 1; continue; }
        bool dup = false;
        for (int k = 0; k < n; k++) dup |= seen[k] == v;
        wchar_t t[24]; swprintf(t, 24, L"0x%X", v);
        int hit;
        if (!dup && err_find(t, &hit, 1) > 0)   // only codes the glossary knows
        {
            seen[n++] = v;
            size_t ql = wcslen(query);
            swprintf(query + ql, cap - ql, L"%ls0x%X", ql ? L" " : L"", v);
        }
        p += len - 1;
    }
    return n;
}
