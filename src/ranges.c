// Numbers and dates in searches: x, >x, >=x, <x, <=x, =x, a..b (and a-b for numbers). Taken from QuickSearchN's
// query.c (its "ranges, sizes and dates" part), unchanged but for the size words, which are about files.
// Dates: today, yesterday, monday, march, last2hours, past3days, thisweek, 2026-12-16, 2026-12-16t14:30, ...
#include "qes.h"
#include <string.h>
#include <wchar.h>
#include <wctype.h>

static bool is_ws(wchar_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// ---- ranges, sizes and dates (Ranges in Query.cs)

typedef bool (*IntervalFn)(const wchar_t *s, int n, int64_t *lo, int64_t *hi);

static void trim(const wchar_t **s, int *n)
{
    while (*n > 0 && is_ws(**s)) { (*s)++; (*n)--; }
    while (*n > 0 && is_ws((*s)[*n - 1])) (*n)--;
}

static bool parse_long(const wchar_t *s, int n, int64_t *v)
{
    trim(&s, &n);
    if (n == 0) return false;
    bool neg = false; int k = 0;
    if (s[0] == '+' || s[0] == '-') { neg = s[0] == '-'; k = 1; }
    if (k == n) return false;
    uint64_t x = 0;
    for (; k < n; k++)
    {
        if (s[k] < '0' || s[k] > '9') return false;
        uint64_t dg = (uint64_t)(s[k] - '0');
        if (x > ((uint64_t)INT64_MAX - 1 - dg) / 10) return false;   // checked before it grows: 2^64 wrapped round to 0;
                                                                   // 2^63-1 is the end of every range (it read as reversed)
        x = x * 10 + dg;
    }
    *v = neg ? (int64_t)(0 - x) : (int64_t)x;
    return true;
}

static bool num_interval(const wchar_t *s, int n, int64_t *lo, int64_t *hi)
{
    if (!parse_long(s, n, lo)) return false;
    *hi = *lo == INT64_MAX ? INT64_MAX : *lo + 1;   // parse_long accepts INT64_MAX: do not wrap it
    return true;
}

static bool eqs(const wchar_t *s, int n, const wchar_t *lit) { return (int)wcslen(lit) == n && wcsncmp(s, lit, (size_t)n) == 0; }

static int64_t now_unix(void)
{
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    int64_t v = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (v - 116444736000000000LL) / 10000000;
}

static LocalTime date_only(LocalTime t) { t.h = t.mi = t.s = 0; return t; }
static LocalTime monday(LocalTime t) { return lt_add_days(date_only(t), -lt_weekday(t)); }
static LocalTime ymd(int y, int m, int d) { LocalTime t = { y, m, d, 0, 0, 0 }; return t; }

static bool all_digits(const wchar_t *s, int n) { if (n == 0) return false; for (int k = 0; k < n; k++) if (s[k] < '0' || s[k] > '9') return false; return true; }
static int to_int(const wchar_t *s, int n) { int v = 0; for (int k = 0; k < n && k < 9; k++) v = v * 10 + (s[k] - '0'); return n > 9 ? 1000000000 : v; }

static bool valid_date(int y, int m, int d)
{
    if (m < 1 || m > 12 || d < 1) return false;
    LocalTime t = ymd(y, m, 1);
    LocalTime next = lt_add_months(t, 1);
    int64_t dim = days_from_civil(next.y, next.mo, 1) - days_from_civil(y, m, 1);
    return d <= dim;
}

static bool span(LocalTime a, LocalTime b, int64_t *lo, int64_t *hi)
{
    int64_t x = local_to_unix(a), y = local_to_unix(b);
    if (x == INT64_MIN || y == INT64_MIN) return false;
    *lo = x; *hi = y;
    return true;
}

// YYYY[-MM[-DD[Thh[:mm[:ss]]]]], YYYYMMDD, and d/m/y in the Windows date order.
static bool literal_date(const wchar_t *s, int n, int64_t *lo, int64_t *hi)
{
    int tpos = -1;
    for (int k = 0; k < n; k++) if (s[k] == 't') { tpos = k; break; }
    const wchar_t *dp = s; int dn = tpos >= 0 ? tpos : n;
    const wchar_t *tp = tpos >= 0 ? s + tpos + 1 : NULL; int tn = tpos >= 0 ? n - tpos - 1 : 0;
    const wchar_t *nums[8]; int lens[8]; int cnt = 0;
    bool sep = false;
    for (int k = 0; k < dn; k++) if (dp[k] == '-' || dp[k] == '/' || dp[k] == '.') sep = true;
    if (sep)
    {
        int st = 0;
        for (int k = 0; k <= dn; k++)
            if (k == dn || dp[k] == '-' || dp[k] == '/' || dp[k] == '.')
            {
                if (cnt == 8) return false;
                nums[cnt] = dp + st; lens[cnt] = k - st; cnt++; st = k + 1;
            }
    }
    else if (dn == 8 && all_digits(dp, 8)) { nums[0] = dp; lens[0] = 4; nums[1] = dp + 4; lens[1] = 2; nums[2] = dp + 6; lens[2] = 2; cnt = 3; }
    else if (dn == 6 && all_digits(dp, 6)) { nums[0] = dp; lens[0] = 4; nums[1] = dp + 4; lens[1] = 2; cnt = 2; }
    else { nums[0] = dp; lens[0] = dn; cnt = 1; }
    for (int k = 0; k < cnt; k++) if (!all_digits(nums[k], lens[k])) return false;
#define P(k) to_int(nums[k], lens[k])
    int y, mo = -1, d = -1;   // -1: not written (a month or day written as 00 is a bad date)
    if (cnt == 1) y = P(0);
    else if (cnt == 2 && lens[0] == 4) { y = P(0); mo = P(1); }
    else if (cnt == 2 && lens[1] == 4) { y = P(1); mo = P(0); }
    else if (cnt == 3 && lens[0] == 4) { y = P(0); mo = P(1); d = P(2); }
    else if (cnt == 3)
    {
        int order = date_order();
        if (order == 1) { y = P(2); mo = P(1); d = P(0); }
        else if (order == 2) { y = P(0); mo = P(1); d = P(2); }
        else { y = P(2); mo = P(0); d = P(1); }
    }
    else return false;
#undef P
    if (y < 1000 || y > 9999) return false;
    if (mo < 0) return span(ymd(y, 1, 1), ymd(y + 1, 1, 1), lo, hi);
    if (mo < 1 || mo > 12) return false;
    if (d < 0) return span(ymd(y, mo, 1), lt_add_months(ymd(y, mo, 1), 1), lo, hi);
    if (!valid_date(y, mo, d)) return false;
    LocalTime a = ymd(y, mo, d);
    if (!tp) return span(a, lt_add_days(a, 1), lo, hi);
    // time: h[:m[:s]] (seconds may have a fraction, ignored) or hh[mm[ss]]
    const wchar_t *parts[8]; int plens[8]; int pc = 0;
    if (wmemchr(tp, ':', tn))
    {
        int st = 0;
        for (int k = 0; k <= tn; k++)
            if (k == tn || tp[k] == ':')
            {
                if (pc == 8) return false;
                int e = st; while (e < k && tp[e] != '.') e++;
                parts[pc] = tp + st; plens[pc] = e - st; pc++; st = k + 1;
            }
    }
    else for (int k = 0; k < tn; k += 2) { if (pc == 8) return false; parts[pc] = tp + k; plens[pc] = tn - k < 2 ? tn - k : 2; pc++; }
    if (pc == 0) return false;
    for (int k = 0; k < pc; k++) if (!all_digits(parts[k], plens[k])) return false;
    int64_t h = to_int(parts[0], plens[0]), mi = pc > 1 ? to_int(parts[1], plens[1]) : 0, se = pc > 2 ? to_int(parts[2], plens[2]) : 0;
    if (pc > 3 || h > 23 || mi > 59 || se > 59) return false;   // T24, T99, 12:60: a bad date, not a time days later
    int64_t secs = h * 3600 + mi * 60 + se;
    LocalTime at = lt_add_days(a, (int)(secs / 86400));
    secs %= 86400;
    at.h = (int)(secs / 3600); at.mi = (int)(secs % 3600 / 60); at.s = (int)(secs % 60);
    int64_t len = pc > 2 ? 1 : pc > 1 ? 60 : 3600;
    int64_t x = local_to_unix(at);
    if (x == INT64_MIN) return false;
    // b = a + 1 s/min/h on the local clock, as DateTime.AddSeconds etc. do
    int64_t total = at.h * 3600 + at.mi * 60 + at.s + len;
    LocalTime bt = lt_add_days(date_only(at), (int)(total / 86400));
    total %= 86400;
    bt.h = (int)(total / 3600); bt.mi = (int)(total % 3600 / 60); bt.s = (int)(total % 60);
    int64_t y2 = local_to_unix(bt);
    if (y2 == INT64_MIN) return false;
    *lo = x; *hi = y2;
    return true;
}

static bool starts(const wchar_t *s, int n, const wchar_t *w, int *wl)
{
    int l = (int)wcslen(w);
    if (n < l || wcsncmp(s, w, (size_t)l) != 0) return false;
    *wl = l;
    return true;
}

static bool date_interval(const wchar_t *s, int n, int64_t *lo, int64_t *hi)
{
    LocalTime now = local_now(), today = date_only(now);
    if (eqs(s, n, L"today")) return span(today, lt_add_days(today, 1), lo, hi);
    if (eqs(s, n, L"yesterday")) return span(lt_add_days(today, -1), today, lo, hi);
    if (eqs(s, n, L"tomorrow")) return span(lt_add_days(today, 1), lt_add_days(today, 2), lo, hi);
    bool letters = n >= 3;
    for (int k = 0; k < n && letters; k++) letters = iswalpha(s[k]) != 0;
    if (letters)
    {
        static const wchar_t *const months[] = { L"january", L"february", L"march", L"april", L"may", L"june", L"july", L"august", L"september", L"october", L"november", L"december" };
        static const wchar_t *const days[] = { L"monday", L"tuesday", L"wednesday", L"thursday", L"friday", L"saturday", L"sunday" };
        for (int k = 0; k < 12; k++)
            if (eqs(s, n, months[k]) || (n == 3 && wcsncmp(s, months[k], 3) == 0))
            {
                LocalTime a = ymd(today.y, k + 1, 1);
                return span(a, lt_add_months(a, 1), lo, hi);
            }
        for (int k = 0; k < 7; k++)
            if (eqs(s, n, days[k]) || (n == 3 && wcsncmp(s, days[k], 3) == 0))
            {
                LocalTime a = lt_add_days(monday(today), k);
                return span(a, lt_add_days(a, 1), lo, hi);
            }
    }
    // (last|past|prev|current|this|coming|next)(\d*)(years?|months?|weeks?|days?|hours?|minutes?|mins?|seconds?|secs?)
    static const wchar_t *const words[] = { L"last", L"past", L"prev", L"current", L"this", L"coming", L"next" };
    static const wchar_t *const units[] = { L"year", L"month", L"week", L"day", L"hour", L"minute", L"min", L"second", L"sec" };
    for (int w = 0; w < 7; w++)
    {
        int wl;
        if (!starts(s, n, words[w], &wl)) continue;
        int k = wl;
        while (k < n && s[k] >= '0' && s[k] <= '9') k++;
        const wchar_t *u = s + k; int un = n - k;
        int unit = -1;
        for (int j = 0; j < 9 && unit < 0; j++)
        {
            int ul = (int)wcslen(units[j]);
            if ((un == ul || (un == ul + 1 && u[ul] == 's')) && wcsncmp(u, units[j], (size_t)ul) == 0) unit = j;
        }
        if (unit < 0) continue;
        bool has_n = k > wl;
        if (!has_n && u[un - 1] == 's' && un > (int)wcslen(units[unit])) return false;   // "pastdays": how many?
        int64_t cnt = 1;
        if (has_n && !parse_long(s + wl, k - wl, &cnt)) return false;
        static const int64_t secs_of[] = { 365LL * 86400, 30LL * 86400, 7LL * 86400, 86400, 3600, 60, 60, 1, 1 };
        int64_t secs = secs_of[unit];
        bool back = w <= 2, fwd = w >= 5;
        int64_t ts = now_unix();
        bool calendar = unit <= 3;
        if (has_n || w == 1 || !calendar)
        {
            // a count that big would overflow cnt * secs (signed overflow is undefined; in practice it wrapped the
            // interval to nonsense): saturate the span instead
            int64_t span = cnt > INT64_MAX / secs ? INT64_MAX : cnt * secs;
            // and the times a FILETIME can hold (1601 to about 30828): past999999999days is "since 1601", not a
            // time that wrapped round to after its end ("the range is reversed")
            const int64_t first = -11644473600LL, last = (INT64_MAX - 116444736000000000LL) / 10000000;
            if (back) { *lo = span > ts - first ? first : ts - span; *hi = ts + 1; }
            else if (fwd) { *lo = ts; *hi = span > last - ts ? last : ts + span; }
            else { *lo = ts - secs; *hi = ts + 1; }
            return true;
        }
        int shift = back ? -1 : fwd ? 1 : 0;
        LocalTime a, b;
        if (unit == 0) { a = ymd(today.y + shift, 1, 1); b = ymd(a.y + 1, 1, 1); }
        else if (unit == 1) { a = lt_add_months(ymd(today.y, today.mo, 1), shift); b = lt_add_months(a, 1); }
        else if (unit == 2) { a = lt_add_days(monday(today), 7 * shift); b = lt_add_days(a, 7); }
        else { a = lt_add_days(today, shift); b = lt_add_days(a, 1); }
        return span(a, b, lo, hi);
    }
    return literal_date(s, n, lo, hi);
}

// x, >x, >=x, <x, <=x, =x, a..b (and a-b when dash).
static bool parse_range(const wchar_t *s, int n, IntervalFn interval, bool dash, int64_t *lo, int64_t *hi)
{
    trim(&s, &n);
    int64_t a, b;
    int dd = -1, dpos = -1;
    for (int k = 0; k + 1 < n; k++) if (s[k] == '.' && s[k + 1] == '.') { dd = k; break; }
    if (dash && n > 1) for (int k = 1; k < n; k++) if (s[k] == '-') { dpos = k; break; }
    if (dd >= 0 || dpos > 0)
    {
        int ln = dd >= 0 ? dd : dpos;
        const wchar_t *r = dd >= 0 ? s + dd + 2 : s + dpos + 1;
        int rn = dd >= 0 ? n - dd - 2 : n - dpos - 1;
        if (!interval(s, ln, lo, &a) || !interval(r, rn, &b, hi)) return false;
        // reversed when b starts before a (5..4, 2026-12-16..2026-12-15): said by lo > hi. An end that is empty
        // without being reversed (a time the clock skips, 03:00..03:59 on the spring day) is a range of nothing.
        if (b < *lo && *lo > INT64_MIN) *hi = *lo - 1;
        return true;
    }
    if (n >= 2 && s[0] == '>' && s[1] == '=') { if (!interval(s + 2, n - 2, lo, &a)) return false; *hi = INT64_MAX; return true; }
    if (n >= 2 && s[0] == '<' && s[1] == '=') { if (!interval(s + 2, n - 2, &a, hi)) return false; *lo = INT64_MIN; return true; }
    if (n >= 1 && s[0] == '>') { if (!interval(s + 1, n - 1, &a, &b) || b == INT64_MAX) return false; *lo = b; *hi = INT64_MAX; return true; }   // >2^63-2: nothing above (it read as reversed)
    if (n >= 1 && s[0] == '<') { if (!interval(s + 1, n - 1, &a, &b)) return false; *lo = INT64_MIN; *hi = a; return true; }
    if (n >= 1 && s[0] == '=') { s++; n--; }
    return interval(s, n, lo, hi);
}


bool range_number(const wchar_t *s, int n, int64_t *lo, int64_t *hi) { return parse_range(s, n, num_interval, true, lo, hi); }
bool range_date(const wchar_t *s, int n, int64_t *lo, int64_t *hi) { return parse_range(s, n, date_interval, false, lo, hi); }
