// Memory, strings, case and accent folding, wildcards, local time.
#include "qes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool qes_console;

static void oom(void)
{
    if (qes_console) { fputws(L"Out of memory.\n", stderr); fflush(stderr); }
    else MessageBoxW(NULL, L"Out of memory.", L"QuickEventSearch", MB_ICONERROR);
    ExitProcess(3);
}

void *xmalloc(size_t n) { void *p = malloc(n ? n : 1); if (!p) oom(); return p; }
void *xcalloc(size_t count, size_t size) { void *p = calloc(count ? count : 1, size ? size : 1); if (!p) oom(); return p; }
void *xrealloc(void *p, size_t n) { void *q = realloc(p, n ? n : 1); if (!q) oom(); return q; }
void xfree(void *p) { free(p); }

wchar_t *wdupn(const wchar_t *s, int n)
{
    wchar_t *d = xmalloc(((size_t)n + 1) * sizeof(wchar_t));
    memcpy(d, s, (size_t)n * sizeof(wchar_t));
    d[n] = 0;
    return d;
}
wchar_t *wdup(const wchar_t *s) { return wdupn(s, (int)wcslen(s)); }

void wb_init(WBuf *b) { b->s = NULL; b->len = b->cap = 0; }
void wb_free(WBuf *b) { xfree(b->s); wb_init(b); }
void wb_clear(WBuf *b) { b->len = 0; if (b->s) b->s[0] = 0; }
void wb_addn(WBuf *b, const wchar_t *s, int n)
{
    if (b->len + n + 1 > b->cap)
    {
        int c = b->cap ? b->cap * 2 : 64;
        while (c < b->len + n + 1) c *= 2;
        b->s = xrealloc(b->s, (size_t)c * sizeof(wchar_t));
        b->cap = c;
    }
    memcpy(b->s + b->len, s, (size_t)n * sizeof(wchar_t));
    b->len += n;
    b->s[b->len] = 0;
}
void wb_add(WBuf *b, const wchar_t *s) { wb_addn(b, s, (int)wcslen(s)); }
void wb_addc(WBuf *b, wchar_t c) { wb_addn(b, &c, 1); }

int utf8_to_w(const uint8_t *s, int len, wchar_t *out, int cap)
{
    if (len == 0) return 0;
    int n = MultiByteToWideChar(CP_UTF8, 0, (const char *)s, len, out, cap);
    // Never report more than fits: callers write out[n] = 0, and a corrupt index can hold huge names
    return n > cap - 1 ? cap - 1 : n;
}

int w_to_utf8(const wchar_t *s, int len, uint8_t *out, int cap)
{
    if (len == 0) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, s, len, (char *)out, cap, NULL, NULL);
}

wchar_t *utf8_to_wdup(const uint8_t *s, int len)
{
    int n = len == 0 ? 0 : MultiByteToWideChar(CP_UTF8, 0, (const char *)s, len, NULL, 0);
    wchar_t *w = xmalloc(((size_t)n + 1) * sizeof(wchar_t));
    if (n) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, len, w, n);
    w[n] = 0;
    return w;
}

bool w_is_ascii(const wchar_t *s, int len)
{
    for (int i = 0; i < len; i++) if (s[i] >= 0x80) return false;
    return true;
}

void w_lower(wchar_t *s, int len)
{
    if (w_is_ascii(s, len))
    {
        for (int i = 0; i < len; i++) if (s[i] >= 'A' && s[i] <= 'Z') s[i] += 32;
        return;
    }
    wchar_t stackbuf[512];
    wchar_t *tmp = len <= 512 ? stackbuf : xmalloc((size_t)len * sizeof(wchar_t));
    int n = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, s, len, tmp, len, NULL, NULL, 0);
    if (n == len) memcpy(s, tmp, (size_t)len * sizeof(wchar_t));
    if (tmp != stackbuf) xfree(tmp);
}

wchar_t *w_lower_dup(const wchar_t *s, int len)
{
    wchar_t *d = wdupn(s, len);
    w_lower(d, len);
    return d;
}

// Same tables as Fold in Query.cs: U+00C0..U+00FF and U+0100..U+017F.
static const wchar_t Latin1[] = L"AAAAAAACEEEEIIIIDNOOOOO×OUUUUYÞßaaaaaaaceeeeiiiidnooooo÷ouuuuyþy";
static const wchar_t ExtA[] = L"AaAaAaCcCcCcCcDdDdEeEeEeEeEeGgGgGgGgHhHhIiIiIiIiIiĲĳJjKkkLlLlLlLlLlNnNnNnnNnOoOoOoŒœRrRrRrSsSsSsSsTtTtTtUuUuUuUuUuUuWwYyYZzZzZzs";

wchar_t fold_char(wchar_t c)
{
    if (c >= 0xC0 && c <= 0xFF) return Latin1[c - 0xC0];
    if (c >= 0x100 && c <= 0x17F) return ExtA[c - 0x100];
    // Romanian S and T with comma below (Latin Extended-B), as written today (QuickEventSearch)
    if (c >= 0x218 && c <= 0x21B) return (wchar_t[]){ 'S', 's', 'T', 't' }[c - 0x218];
    return c;
}

void w_fold(wchar_t *s, int len)
{
    for (int i = 0; i < len; i++) if (s[i] >= 0x80) s[i] = fold_char(s[i]);
}

bool w_wildcard(const wchar_t *p, int plen, const wchar_t *s, int slen)
{
    int pi = 0, si = 0, star = -1, mark = 0;
    while (si < slen)
    {
        if (pi < plen && (p[pi] == '?' || p[pi] == s[si])) { pi++; si++; }
        else if (pi < plen && p[pi] == '*') { star = pi++; mark = si; }
        else if (star >= 0) { pi = star + 1; si = ++mark; }
        else return false;
    }
    while (pi < plen && p[pi] == '*') pi++;
    return pi == plen;
}

// ------------------------------------------------------------------ dates

int64_t days_from_civil(int y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

void civil_from_days(int64_t z, int *y, int *m, int *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*m <= 2));
}

static int days_in_month(int y, int m)
{
    static const int dm[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dm[m - 1];
}

LocalTime lt_add_days(LocalTime t, int days)
{
    civil_from_days(days_from_civil(t.y, t.mo, t.d) + days, &t.y, &t.mo, &t.d);
    return t;
}

LocalTime lt_add_months(LocalTime t, int months)
{
    int64_t m0 = (int64_t)t.y * 12 + (t.mo - 1) + months;
    int64_t y = m0 / 12;
    if (m0 % 12 != 0 && m0 < 0) y--;   // floor division: a negative shift keeps the month in 1..12
    t.y = (int)y; t.mo = (int)(m0 - y * 12) + 1;
    int dim = days_in_month(t.y, t.mo);
    if (t.d > dim) t.d = dim;
    return t;
}

int lt_weekday(LocalTime t)
{
    int64_t z = days_from_civil(t.y, t.mo, t.d);   // 1970-01-01 was a Thursday (3 with Monday = 0)
    return (int)(((z % 7) + 7 + 3) % 7);
}

LocalTime local_now(void)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    LocalTime t = { st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond };
    return t;
}

// .NET DateTime(local).ToUniversalTime(): the time zone's rules for that year.
static DYNAMIC_TIME_ZONE_INFORMATION tz_info;
static BOOL WINAPI init_tz_info(PINIT_ONCE o, PVOID p, PVOID *r)
{
    (void)o; (void)p; (void)r;
    GetDynamicTimeZoneInformation(&tz_info);
    return TRUE;
}
// A local time as one number that orders like the time (yyyymmddhhmmss), and a Unix time's local time as such.
static int64_t local_key(LocalTime t)
{
    return ((((t.y * 100LL + t.mo) * 100 + t.d) * 100 + t.h) * 100 + t.mi) * 100 + t.s;
}
static int64_t unix_local_key(int64_t u)
{
    int64_t v = u * 10000000 + 116444736000000000LL;
    FILETIME ft = { (DWORD)v, (DWORD)(v >> 32) };
    SYSTEMTIME st, lt;
    if (!FileTimeToSystemTime(&ft, &st) || !SystemTimeToTzSpecificLocalTimeEx(&tz_info, &st, &lt)) return INT64_MIN;
    LocalTime t = { lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond };
    return local_key(t);
}
int64_t local_to_unix(LocalTime t)
{
    static INIT_ONCE tz_once = INIT_ONCE_STATIC_INIT;
    // Initialized once: two threads racing on the lazy init could read a half-filled tz
    if (!InitOnceExecuteOnce(&tz_once, init_tz_info, NULL, NULL)) return INT64_MIN;
    SYSTEMTIME local = { 0 }, utc;
    local.wYear = (WORD)t.y; local.wMonth = (WORD)t.mo; local.wDay = (WORD)t.d;
    local.wHour = (WORD)t.h; local.wMinute = (WORD)t.mi; local.wSecond = (WORD)t.s;
    if (!TzSpecificLocalTimeToSystemTimeEx(&tz_info, &local, &utc)) return INT64_MIN;
    FILETIME ft;
    if (!SystemTimeToFileTime(&utc, &ft)) return INT64_MIN;
    int64_t v = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    int64_t u = (v - 116444736000000000LL) / 10000000;
    // A time the clock skips when it goes forward (03:30 on the spring day) does not exist: Windows reads it with the
    // standard offset, an hour after the skip, so 03:00..04:00 read as reversed and 03:30 as 04:30. It stands for the
    // first moment that exists after it, the end of the skip: the smallest u whose local time is not before it.
    int64_t key = local_key(t), back = unix_local_key(u);
    if (back == INT64_MIN || back == key) return u;
    if (back < key) return u;   // not a skipped time (cannot happen; keep Windows' answer)
    int64_t lo = u - 3 * 3600, hi = u;   // a skip is at most a few hours
    while (lo < hi)
    {
        int64_t mid = lo + (hi - lo) / 2, k = unix_local_key(mid);
        if (k == INT64_MIN) return u;
        if (k < key) lo = mid + 1; else hi = mid;
    }
    return lo;
}

// The local clock at a UTC FILETIME, as a FILETIME-like number: with the offset of that moment (summer or winter
// time), as the event list shows it, not today's (FileTimeToLocalFileTime put every summer event an hour early in a
// winter). Offsets change on the hour: one per hour, kept for the next call (the events come in time order).
int64_t ft_local(int64_t ft)
{
    static __declspec(thread) int64_t c_hour = -1, c_off;
    const int64_t H = 3600LL * 10000000;
    int64_t hr = ft >= 0 ? ft / H : -1;
    if (hr < 0) return ft;
    if (hr != c_hour)
    {
        int64_t base = hr * H;
        FILETIME u = { (DWORD)base, (DWORD)(base >> 32) }, lf; SYSTEMTIME st, lt;
        if (!FileTimeToSystemTime(&u, &st) || !SystemTimeToTzSpecificLocalTime(NULL, &st, &lt) || !SystemTimeToFileTime(&lt, &lf)) return ft;
        c_off = (((int64_t)lf.dwHighDateTime << 32) | lf.dwLowDateTime) - base; c_hour = hr;
    }
    return ft + c_off;
}

// Back: the UTC FILETIME of a time on the local clock. A time the clock skips is the end of the skip; one it repeats
// in autumn, its first pass (so that the hour that repeats is one bar of two hours).
int64_t ft_from_local(int64_t lft)
{
    FILETIME lf = { (DWORD)lft, (DWORD)(lft >> 32) }; SYSTEMTIME l;
    if (lft < 0 || !FileTimeToSystemTime(&lf, &l)) return lft;
    LocalTime t = { l.wYear, l.wMonth, l.wDay, l.wHour, l.wMinute, l.wSecond };
    int64_t u = local_to_unix(t);
    if (u == INT64_MIN) return lft - (ft_local(lft) - lft);
    if (unix_local_key(u - 3600) == local_key(t)) u -= 3600;
    return u * 10000000 + 116444736000000000LL + lft % 10000000;
}

int date_order(void)
{
    wchar_t v[8]; DWORD size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Control Panel\\International", L"iDate", RRF_RT_REG_SZ, NULL, v, &size) == ERROR_SUCCESS)
    {
        if (wcscmp(v, L"1") == 0) return 1;
        if (wcscmp(v, L"2") == 0) return 2;
    }
    return 0;
}
