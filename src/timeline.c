// The timeline: the events found, by time and level. Its own window class; one timeline in the app.
//   charts       stacked bars, lines, stacked area (by level, over time), or a heat map (day of the week by hour)
//   mouse wheel  zooms around the pointer; Shift+wheel or the middle button pans
//   double-click marks where a time range starts; the next click marks its end: the new range (TLN_RANGE); Esc cancels
//   scroll bar   under the axis: the part of the whole span in view; drag its thumb to pan, click the track to page;
//                the keys Left / Right pan, Page Up / Down page, Home / End go to the start / end; a double-click on
//                it shows everything
//   drag         selects a time range: the list then shows only the events of that range (TLN_RANGE); Esc clears it
//   click        a bar: the parent selects the first event of that time (TLN_CLICK)
//   right-click  the parent's menu (TLN_MENU)
#include "app.h"
#include <windowsx.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct {
    HWND h;
    int64_t *t; uint8_t *lv; int n;             // the events: time (FILETIME, UTC) and level
    int64_t dlo, dhi;                           // the data's span
    int64_t vlo, vhi;                           // the view
    int64_t slo, shi;                           // the time range selected (shi 0: none)
    TimelineStyle st;
    int64_t bin;                                // the bins' length (100 ns), aligned to local time
    int nb; int (*counts)[3]; int64_t first;    // the bins shown: errors (critical too), warnings, the rest
    int64_t *edges;                             // bins of an hour or more: their nb + 1 edges, on the local clock
    int64_t lfirst;                             // ... and the first one's local time (a summer day is 23 or 25 hours)
    int top;
    bool dragging, panning; int drag_x, drag_x2; int64_t pan_vlo, pan_vhi;
    int hover;                                  // the bin under the pointer, -1
    int heat[7][24], heat_top;
    bool picking; int64_t pick_t; int pick_x2;                // a range by clicks: its start marked, the pointer
    bool sb_drag, sb_hot; int sb_x; int64_t sb_vlo, sb_vhi;   // the scroll bar: its thumb dragged, under the pointer
} T = { .hover = -1 };

#define SEC 10000000LL
static const int64_t Nice[] = { 1 * SEC, 5 * SEC, 15 * SEC, 30 * SEC, 60 * SEC, 5 * 60 * SEC, 15 * 60 * SEC, 30 * 60 * SEC, 3600 * SEC,
                                 3 * 3600 * SEC, 6 * 3600 * SEC, 12 * 3600 * SEC, 86400 * SEC, 2 * 86400 * SEC, 7 * 86400 * SEC,
                                 14 * 86400 * SEC, 30 * 86400 * SEC, 91 * 86400 * SEC, 365 * 86400 * SEC };
#define NNICE ((int)(sizeof(Nice) / sizeof(Nice[0])))

static int D(int v) { return MulDiv(v, T.st.dpi ? T.st.dpi : 96, 96); }

// Local time's offset from UTC (100 ns) at a moment, for bins that start on the hour, the day.
static int64_t local_bias(int64_t ft) { return ft_local(ft) - ft; }

// A moment's local time as a SYSTEMTIME, with the offset of that moment (summer or winter), as the list shows it.
static void local_st(int64_t ft, SYSTEMTIME *s)
{
    int64_t l = ft_local(ft);
    FILETIME f = { (DWORD)l, (DWORD)(l >> 32) };
    FileTimeToSystemTime(&f, s);
}

#define HOUR (3600 * 10000000LL)
// Bin b's start (b = nb: the end of the last one).
static int64_t edge(int b) { return T.edges ? T.edges[b] : T.first + b * T.bin; }
// The bin of a moment, -1 before the first.
static int bin_of(int64_t t)
{
    if (!T.edges) return t < T.first ? -1 : (int)((t - T.first) / T.bin);
    int64_t l = ft_local(t);
    if (l < T.lfirst) return t >= T.first ? 0 : -1;   // the second pass of a repeated hour at the very start
    return (int)((l - T.lfirst) / T.bin);
}

static const COLORREF LevelColors[3] = { RGB(0xe0, 0x3b, 0x3b), RGB(0xf2, 0xa9, 0x1d), RGB(0x2f, 0x86, 0xe6) };
static int level_series(uint8_t l) { return l == 1 || l == 2 ? 0 : l == 3 ? 1 : 2; }

static bool has_bar(void) { return T.n && T.st.chart != 3; }

static RECT plot_rect(void)
{
    RECT rc; GetClientRect(T.h, &rc);
    RECT p = { D(8), D(18), rc.right - D(8), rc.bottom - D(18) - (has_bar() ? D(12) : 0) };
    if (p.bottom < p.top + 4) p.bottom = p.top + 4;
    if (p.right < p.left + 4) p.right = p.left + 4;
    return p;
}

static int x_of(int64_t t, const RECT *p)
{
    if (T.vhi <= T.vlo) return p->left;
    return p->left + (int)((double)(t - T.vlo) / (double)(T.vhi - T.vlo) * (p->right - p->left));
}

static int64_t t_of(int x, const RECT *p)
{
    double f = (double)(x - p->left) / (double)(p->right - p->left > 0 ? p->right - p->left : 1);
    return T.vlo + (int64_t)(f * (double)(T.vhi - T.vlo));
}

// The whole span the view can move in (as set_view allows).
static void full_span(int64_t *a, int64_t *b)
{
    int64_t pad = (T.dhi - T.dlo) / 50 + 60 * SEC;
    *a = T.dlo - pad; *b = T.dhi + pad;
}

// The scroll bar's track and thumb.
static void bar_rects(RECT *track, RECT *thumb)
{
    RECT rc; GetClientRect(T.h, &rc);
    RECT p = plot_rect();
    *track = (RECT){ p.left, rc.bottom - D(11), p.right, rc.bottom - D(3) };
    int64_t a, b; full_span(&a, &b);
    int w = track->right - track->left;
    double span = (double)(b - a > 0 ? b - a : 1);
    int l = track->left + (int)((double)(T.vlo - a) / span * w), r = track->left + (int)((double)(T.vhi - a) / span * w);
    if (r - l < D(24)) { int m = (l + r) / 2; l = m - D(12); r = m + D(12); }
    if (l < track->left) { r += track->left - l; l = track->left; }
    if (r > track->right) { l -= r - track->right; r = track->right; }
    if (l < track->left) l = track->left;
    *thumb = (RECT){ l, track->top, r, track->bottom };
}

static void compute(void)
{
    xfree(T.counts); T.counts = NULL; T.nb = 0; T.top = 1; xfree(T.edges); T.edges = NULL;
    memset(T.heat, 0, sizeof(T.heat)); T.heat_top = 1;
    if (!T.n || T.vhi <= T.vlo) return;
    RECT p = plot_rect();
    int want = (p.right - p.left) / D(5);
    if (want < 12) want = 12;
    if (want > 600) want = 600;
    int64_t span = T.vhi - T.vlo, bin = Nice[NNICE - 1];
    for (int k = 0; k < NNICE; k++) if (span / Nice[k] <= want) { bin = Nice[k]; break; }
    T.bin = bin;
    if (bin < HOUR)
    {   // under an hour: equal bins (an offset changes by whole hours, so they still start on the clock's minutes)
        int64_t bias = local_bias(T.vlo);
        T.first = ((T.vlo + bias) / bin) * bin - bias;
        T.nb = (int)((T.vhi - T.first) / bin) + 1;
    }
    else
    {   // an hour or more: on the local clock (a day from midnight to midnight, also on the days the clock changes)
        T.lfirst = (ft_local(T.vlo) / bin) * bin;
        T.nb = (int)((ft_local(T.vhi - 1) - T.lfirst) / bin) + 1;
        if (T.nb < 1) T.nb = 1;
        T.edges = xmalloc(((size_t)T.nb + 1) * sizeof(int64_t));
        for (int b = 0; b <= T.nb; b++)
        {
            T.edges[b] = ft_from_local(T.lfirst + b * bin);
            if (b && T.edges[b] < T.edges[b - 1]) T.edges[b] = T.edges[b - 1];   // the hour the clock skips: a bin of no time
        }
        T.first = T.edges[0];
    }
    T.counts = xcalloc((size_t)T.nb, sizeof(*T.counts));
    for (int i = 0; i < T.n; i++)
    {
        int64_t t = T.t[i];
        if (t >= T.vlo && t < T.vhi)
        {
            int b = bin_of(t);
            if (b >= 0 && b < T.nb) T.counts[b][level_series(T.lv[i])]++;
        }
        // the heat map: every event of the view, by local day of the week and hour
        if (t >= T.vlo && t < T.vhi)
        {
            SYSTEMTIME s; local_st(t, &s);
            int d = (s.wDayOfWeek + 6) % 7;   // Monday first
            if (++T.heat[d][s.wHour] > T.heat_top) T.heat_top = T.heat[d][s.wHour];
        }
    }
    for (int b = 0; b < T.nb; b++) { int s = T.counts[b][0] + T.counts[b][1] + T.counts[b][2]; if (s > T.top) T.top = s; }
}

static void fill(HDC dc, int l, int t, int r, int b, COLORREF c)
{
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(c); FillRect(dc, &rc, br); DeleteObject(br);
}

static COLORREF mix(COLORREF a, COLORREF b, double f)
{
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * f), (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * f),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * f));
}

static void axis_label(int64_t t, int64_t step, wchar_t *out, int cap)
{
    SYSTEMTIME s; local_st(t, &s);
    static const wchar_t *const Mon[] = { L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
    // steps of a month or more: the year too (a view over years would repeat the same day)
    if (step >= 91 * 86400 * SEC) swprintf(out, cap, L"%ls %d", Mon[(s.wMonth + 11) % 12], s.wYear);
    else if (step >= 30 * 86400 * SEC) swprintf(out, cap, L"%d %ls %d", s.wDay, Mon[(s.wMonth + 11) % 12], s.wYear);
    else if (step >= 86400 * SEC || (s.wHour == 0 && s.wMinute == 0 && s.wSecond == 0)) swprintf(out, cap, L"%d %ls", s.wDay, Mon[(s.wMonth + 11) % 12]);
    else if (step >= 60 * SEC) swprintf(out, cap, L"%02d:%02d", s.wHour, s.wMinute);
    else swprintf(out, cap, L"%02d:%02d:%02d", s.wHour, s.wMinute, s.wSecond);
}

static void draw_axis(HDC dc, const RECT *p)
{
    // ticks: a nice step that leaves room for the labels
    int64_t span = T.vhi - T.vlo, step = Nice[NNICE - 1];
    int room = (p->right - p->left) / D(90);
    if (room < 2) room = 2;
    for (int k = 0; k < NNICE; k++) if (span / Nice[k] <= room) { step = Nice[k]; break; }
    // ticks of an hour or more on the local clock (06:00 is 06:00 in summer too), shorter ones every step
    int64_t bias = local_bias(T.vlo), lt = (ft_local(T.vlo) / step + 1) * step;
    int64_t t = step >= HOUR ? ft_from_local(lt) : ((T.vlo + bias) / step + 1) * step - bias;
    SetTextColor(dc, T.st.dim);
    for (int guard = 0; t < T.vhi && guard < 10000; guard++, t = step >= HOUR ? ft_from_local(lt += step) : t + step)
    {
        int x = x_of(t, p);
        fill(dc, x, p->bottom, x + 1, p->bottom + D(4), T.st.line);
        wchar_t s[32]; axis_label(t, step, s, 32);
        RECT tr = { x - D(60), p->bottom + D(3), x + D(60), p->bottom + D(18) };
        DrawTextW(dc, s, -1, &tr, DT_CENTER | DT_SINGLELINE | DT_TOP | DT_NOPREFIX);
    }
    fill(dc, p->left, p->bottom, p->right, p->bottom + 1, T.st.line);
}

static void draw_series(HDC dc, const RECT *p)
{
    int h = p->bottom - p->top;
    if (T.st.chart == 0)   // stacked bars
    {
        for (int b = 0; b < T.nb; b++)
        {
            int l = x_of(edge(b), p), r = x_of(edge(b + 1), p) - 1;
            if (r <= l) r = l + 1;
            if (r < p->left || l > p->right) continue;
            if (l < p->left) l = p->left;
            if (r > p->right) r = p->right;
            int y = p->bottom;
            for (int k = 2; k >= 0; k--)
            {
                if (!T.counts[b][k]) continue;
                int bh = (int)((double)T.counts[b][k] / T.top * h); if (bh < 1) bh = 1;
                fill(dc, l, y - bh, r, y, b == T.hover ? mix(LevelColors[k], RGB(255, 255, 255), 0.3) : LevelColors[k]);
                y -= bh;
            }
        }
        return;
    }
    // lines, or stacked area: a point per bin (its middle)
    POINT *pts = xmalloc(((size_t)T.nb + 2) * sizeof(POINT));
    for (int kk = 0; kk < 3; kk++)
    {
        // stacked area: the tallest layer (everything, its top band errors) first, then the lower ones over it, so
        // that each band keeps its colour (as the bars: the rest at the bottom, errors on top); lines: errors last
        int k = T.st.chart == 2 ? kk : 2 - kk;
        int n = 0;
        for (int b = 0; b < T.nb; b++)
        {
            int64_t bt = edge(b), bt2 = edge(b + 1);
            if (bt2 <= bt) continue;   // the hour the clock skips: no point (it drew a dip to 0 between two bars)
            int v = T.counts[b][k];
            if (T.st.chart == 2) for (int j = k + 1; j < 3; j++) v += T.counts[b][j];   // stacked: this level and those drawn under it
            int x = x_of(bt + (bt2 - bt) / 2, p);
            if (x < p->left) x = p->left;
            if (x > p->right) x = p->right;
            pts[n].x = x; pts[n].y = p->bottom - (int)((double)v / T.top * h); n++;
        }
        if (!n) continue;
        if (T.st.chart == 2)
        {
            // the area down to the axis
            POINT *poly = xmalloc(((size_t)n + 2) * sizeof(POINT));
            memcpy(poly, pts, (size_t)n * sizeof(POINT));
            poly[n].x = pts[n - 1].x; poly[n].y = p->bottom; poly[n + 1].x = pts[0].x; poly[n + 1].y = p->bottom;
            HBRUSH br = CreateSolidBrush(mix(T.st.bg, LevelColors[k], 0.75));
            HPEN pen = CreatePen(PS_SOLID, 1, LevelColors[k]);
            HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
            Polygon(dc, poly, n + 2);
            SelectObject(dc, ob); SelectObject(dc, op); DeleteObject(br); DeleteObject(pen);
            xfree(poly);
        }
        else
        {
            HPEN pen = CreatePen(PS_SOLID, D(2), LevelColors[k]);
            HGDIOBJ op = SelectObject(dc, pen);
            Polyline(dc, pts, n);
            SelectObject(dc, op); DeleteObject(pen);
        }
    }
    xfree(pts);
}

static void draw_heat(HDC dc, const RECT *rc)
{
    static const wchar_t *const Days[] = { L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun" };
    int lw = D(34), top = rc->top + D(4), bottom = rc->bottom - D(16);
    int cw = (rc->right - D(8) - (rc->left + lw)) / 24, ch = (bottom - top) / 7;
    if (cw < 2 || ch < 2) return;
    SetTextColor(dc, T.st.dim);
    COLORREF hot = RGB(0xe0, 0x3b, 0x3b);
    TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
    int every = ch >= tm.tmHeight ? 1 : ch * 2 >= tm.tmHeight ? 2 : 7;   // labels that do not overlap
    for (int d = 0; d < 7; d++)
    {
        RECT tr = { rc->left + D(4), top + d * ch + ch / 2 - tm.tmHeight / 2, rc->left + lw - D(4), top + d * ch + ch / 2 + tm.tmHeight };
        if (d % every == 0) DrawTextW(dc, Days[d], -1, &tr, DT_RIGHT | DT_TOP | DT_SINGLELINE);
        for (int hr = 0; hr < 24; hr++)
        {
            int v = T.heat[d][hr];
            double f = v ? 0.15 + 0.85 * (double)v / T.heat_top : 0;
            int x = rc->left + lw + hr * cw, y = top + d * ch;
            fill(dc, x, y, x + cw - 1, y + ch - 1, v ? mix(T.st.edge, hot, f) : T.st.edge);
        }
    }
    for (int hr = 0; hr < 24; hr += 3)
    {
        wchar_t s[8]; swprintf(s, 8, L"%02d", hr);
        RECT tr = { rc->left + lw + hr * cw, bottom + D(2), rc->left + lw + (hr + 3) * cw, bottom + D(16) };
        DrawTextW(dc, s, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_TOP);
    }
}

static void paint(HDC dc, RECT rc)
{
    fill(dc, 0, 0, rc.right, rc.bottom, T.st.bg);
    HGDIOBJ of = SelectObject(dc, T.st.font);
    SetBkMode(dc, TRANSPARENT);
    if (!T.n)
    {
        SetTextColor(dc, T.st.dim);
        DrawTextW(dc, L"Timeline: the events found, by time and level. Drag to choose a time range; wheel to zoom.", -1, &rc,
                  DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
        SelectObject(dc, of);
        return;
    }
    if (T.st.chart == 3) { draw_heat(dc, &rc); SelectObject(dc, of); return; }
    RECT p = plot_rect();
    // the time range chosen
    if (T.shi > T.slo)
    {
        int a = x_of(T.slo, &p), b = x_of(T.shi, &p);
        if (a < p.left) a = p.left;
        if (b > p.right) b = p.right;
        if (b > a) fill(dc, a, p.top - D(14), b, p.bottom, mix(T.st.bg, T.st.accent, 0.22));
    }
    draw_series(dc, &p);
    if (T.picking)
    {
        // the start marked by the double-click, and the range up to the pointer
        int a = x_of(T.pick_t, &p), b = T.pick_x2;
        if (b < p.left) b = p.left;
        if (b > p.right) b = p.right;
        int l = a < b ? a : b, r = a < b ? b : a;
        if (r > l) fill(dc, l, p.top, r, p.bottom, mix(T.st.bg, T.st.accent, 0.22));   // below the top line's text
        if (a >= p.left && a <= p.right) fill(dc, a - D(1), p.top, a + D(1), p.bottom, T.st.accent);
        fill(dc, b, p.top, b + 1, p.bottom, T.st.accent);
    }
    if (T.dragging)
    {
        int a = T.drag_x < T.drag_x2 ? T.drag_x : T.drag_x2, b = T.drag_x < T.drag_x2 ? T.drag_x2 : T.drag_x;
        HBRUSH br = CreateSolidBrush(T.st.accent);
        RECT sel = { a, p.top - D(14), b, p.bottom };
        FrameRect(dc, &sel, br); DeleteObject(br);
    }
    draw_axis(dc, &p);
    {
        // the scroll bar: the track, the thumb (the accent when under the pointer or dragged)
        RECT tr, th; bar_rects(&tr, &th);
        HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
        HBRUSH tb = CreateSolidBrush(mix(T.st.bg, T.st.dim, 0.14)), hb = CreateSolidBrush(T.sb_drag || T.sb_hot ? T.st.accent : mix(T.st.bg, T.st.dim, 0.55));
        HGDIOBJ ob = SelectObject(dc, tb);
        RoundRect(dc, tr.left, tr.top, tr.right + 1, tr.bottom + 1, D(8), D(8));
        SelectObject(dc, hb);
        RoundRect(dc, th.left, th.top, th.right + 1, th.bottom + 1, D(8), D(8));
        SelectObject(dc, ob); SelectObject(dc, op);
        DeleteObject(tb); DeleteObject(hb);
    }
    // the top line: the scale, and the bin under the pointer
    wchar_t info[200];
    SetTextColor(dc, T.st.dim);
    if (T.picking)
    {
        wchar_t a[32], b[32];
        int64_t t2 = t_of(T.pick_x2, &p);
        int64_t lo = T.pick_t < t2 ? T.pick_t : t2, hi = T.pick_t < t2 ? t2 : T.pick_t;
        evt_format_time(lo, a, 32); evt_format_time(hi, b, 32);
        swprintf(info, 200, L"%ls – %ls:  click where the range ends (Esc cancels)", a, b);
        SetTextColor(dc, T.st.accent);
    }
    else if (T.hover >= 0 && T.hover < T.nb)
    {
        wchar_t a[32], b[32];
        evt_format_time(edge(T.hover), a, 32); evt_format_time(edge(T.hover + 1), b, 32);
        int *c = T.counts[T.hover];
        // the end's date too when it is another day (a bar of a day read "00:00:00 – 00:00:00")
        swprintf(info, 200, L"%ls – %ls:  %d errors, %d warnings, %d other", a, wcsncmp(a, b, 10) ? b : b + 11, c[0], c[1], c[2]);
    }
    else
    {
        wchar_t step[32];
        int64_t s = T.bin / SEC;
        if (s >= 86400) swprintf(step, 32, L"%lld day%ls", s / 86400, s >= 2 * 86400 ? L"s" : L"");
        else if (s >= 3600) swprintf(step, 32, L"%lld hour%ls", s / 3600, s >= 7200 ? L"s" : L"");
        else if (s >= 60) swprintf(step, 32, L"%lld min", s / 60);
        else swprintf(step, 32, L"%lld s", s);
        bool any = false;   // the bars in view: an empty stretch says so, not "max 1"
        for (int b = 0; b < T.nb && !any; b++) any = T.counts[b][0] + T.counts[b][1] + T.counts[b][2] > 0;
        if (any) swprintf(info, 200, L"max %d a bar  ·  a bar: %ls", T.top, step);
        else swprintf(info, 200, L"no events in this stretch  ·  a bar: %ls", step);
    }
    RECT ir = { p.left, 0, p.right, p.top };
    DrawTextW(dc, info, -1, &ir, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    // the legend
    static const wchar_t *const Names[3] = { L"Errors", L"Warnings", L"Other" };
    int x = p.right;
    for (int k = 2; k >= 0; k--)
    {
        SIZE sz; GetTextExtentPoint32W(dc, Names[k], (int)wcslen(Names[k]), &sz);
        x -= sz.cx;
        RECT tr = { x, 0, x + sz.cx, p.top };
        DrawTextW(dc, Names[k], -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        x -= D(12);
        fill(dc, x, p.top / 2 - D(4), x + D(8), p.top / 2 + D(4), LevelColors[k]);
        x -= D(12);
    }
    SelectObject(dc, of);
}

static void notify(int code, int64_t lo, int64_t hi, POINT pt)
{
    TimelineNotify n = { { T.h, (UINT_PTR)GetDlgCtrlID(T.h), (UINT)code }, lo, hi, pt };
    SendMessageW(GetParent(T.h), WM_NOTIFY, n.hdr.idFrom, (LPARAM)&n);
}

static void set_view(int64_t lo, int64_t hi)
{
    int64_t min_span = 60 * SEC, pad = (T.dhi - T.dlo) / 50 + 60 * SEC;
    if (hi - lo < min_span) { int64_t m = lo / 2 + hi / 2; lo = m - min_span / 2; hi = m + min_span / 2; }
    int64_t a = T.dlo - pad, b = T.dhi + pad;
    if (hi - lo > b - a) { lo = a; hi = b; }
    if (lo < a) { hi += a - lo; lo = a; }
    if (hi > b) { lo -= hi - b; hi = b; }
    T.vlo = lo; T.vhi = hi;
    compute();
    InvalidateRect(T.h, NULL, FALSE);
}

static bool in_bar(POINT pt)
{
    if (!has_bar()) return false;
    RECT tr, th; bar_rects(&tr, &th);
    InflateRect(&tr, 0, D(3));
    return PtInRect(&tr, pt) != 0;
}

// Moves the view by d (100 ns), and tells the parent.
static void pan_by(int64_t d)
{
    set_view(T.vlo + d, T.vhi + d);
    POINT pt = { 0, 0 };
    notify(TLN_VIEW, T.vlo, T.vhi, pt);
}

static int bin_at(int x)
{
    if (!T.nb || T.st.chart == 3) return -1;
    RECT p = plot_rect();
    if (x < p.left || x > p.right) return -1;
    int64_t t = t_of(x, &p);
    int b = T.bin ? bin_of(t) : -1;
    return b >= 0 && b < T.nb ? b : -1;
}

static LRESULT CALLBACK timeline_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE: T.h = h; return 0;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: compute(); InvalidateRect(h, NULL, FALSE); return 0;
    case WM_PAINT:
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right > 0 ? rc.right : 1, rc.bottom > 0 ? rc.bottom : 1), old = SelectObject(mem, bmp);
        paint(mem, rc);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEWHEEL:
    {
        if (!T.n || T.st.chart == 3) return 0;
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ScreenToClient(h, &pt);
        RECT p = plot_rect();
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        int64_t span = T.vhi - T.vlo;
        if (GET_KEYSTATE_WPARAM(wp) & MK_SHIFT)
        {
            int64_t d = (int64_t)((double)span * 0.15 * (delta > 0 ? -1 : 1));
            set_view(T.vlo + d, T.vhi + d);
        }
        else
        {
            double f = delta > 0 ? 0.8 : 1.25;
            int64_t at = t_of(pt.x, &p);
            set_view(at - (int64_t)((double)(at - T.vlo) * f), at + (int64_t)((double)(T.vhi - at) * f));
        }
        notify(TLN_VIEW, T.vlo, T.vhi, pt);
        return 0;
    }
    case WM_LBUTTONDOWN:
        SetFocus(h);
        if (!T.n || T.st.chart == 3) return 0;
        {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (in_bar(pt))
            {
                RECT tr, th; bar_rects(&tr, &th);
                if (pt.x >= th.left && pt.x < th.right)
                {
                    T.sb_drag = true; T.sb_x = pt.x; T.sb_vlo = T.vlo; T.sb_vhi = T.vhi;
                    SetCapture(h); InvalidateRect(h, NULL, FALSE);
                }
                else pan_by((int64_t)((double)(T.vhi - T.vlo) * 0.9) * (pt.x < th.left ? -1 : 1));   // a page
                return 0;
            }
        }
        if (T.picking)
        {
            // the end of a range started by a double-click
            RECT p = plot_rect();
            int x = GET_X_LPARAM(lp);
            if (x < p.left) x = p.left;
            if (x > p.right) x = p.right;
            int64_t t2 = t_of(x, &p), lo = T.pick_t < t2 ? T.pick_t : t2, hi = T.pick_t < t2 ? t2 : T.pick_t;
            T.picking = false;
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (hi - lo >= SEC) { T.slo = lo; T.shi = hi; notify(TLN_RANGE, lo, hi, pt); }
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        T.dragging = true; T.drag_x = T.drag_x2 = GET_X_LPARAM(lp);
        SetCapture(h);
        return 0;
    case WM_MBUTTONDOWN:
        if (!T.n || T.st.chart == 3) return 0;
        T.panning = true; T.drag_x = GET_X_LPARAM(lp); T.pan_vlo = T.vlo; T.pan_vhi = T.vhi;
        SetCapture(h);
        return 0;
    case WM_MOUSEMOVE:
    {
        int x = GET_X_LPARAM(lp);
        if (T.sb_drag)
        {
            RECT tr, th; bar_rects(&tr, &th);
            int64_t a, b; full_span(&a, &b);
            int64_t d = (int64_t)((double)(x - T.sb_x) / (double)(tr.right - tr.left > 0 ? tr.right - tr.left : 1) * (double)(b - a));
            set_view(T.sb_vlo + d, T.sb_vhi + d);
            return 0;
        }
        {
            POINT pt = { x, GET_Y_LPARAM(lp) };
            bool hot = false;
            if (in_bar(pt)) { RECT tr, th; bar_rects(&tr, &th); hot = pt.x >= th.left && pt.x < th.right; }
            if (hot != T.sb_hot) { T.sb_hot = hot; InvalidateRect(h, NULL, FALSE); }
            if (in_bar(pt))
            {
                if (T.hover >= 0) { T.hover = -1; InvalidateRect(h, NULL, FALSE); }
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
                TrackMouseEvent(&tme);
                return 0;
            }
        }
        if (T.picking) { T.pick_x2 = x; InvalidateRect(h, NULL, FALSE); }
        if (T.dragging)
        {
            RECT p = plot_rect();   // the range stays on the chart, however far the pointer goes
            T.drag_x2 = x < p.left ? p.left : x > p.right ? p.right : x;
            InvalidateRect(h, NULL, FALSE);
        }
        else if (T.panning)
        {
            RECT p = plot_rect();
            int64_t d = (int64_t)((double)(T.drag_x - x) / (p.right - p.left > 0 ? p.right - p.left : 1) * (double)(T.pan_vhi - T.pan_vlo));
            set_view(T.pan_vlo + d, T.pan_vhi + d);
        }
        int b = bin_at(x);
        if (b != T.hover) { T.hover = b; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE: if (T.hover >= 0 || T.sb_hot) { T.hover = -1; T.sb_hot = false; InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT)
        {
            POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
            if (in_bar(pt) || T.sb_drag) { SetCursor(LoadCursorW(NULL, IDC_ARROW)); return TRUE; }
        }
        break;
    case WM_CAPTURECHANGED: if (T.sb_drag && (HWND)lp != h) { T.sb_drag = false; InvalidateRect(h, NULL, FALSE); } break;
    case WM_LBUTTONUP:
    {
        if (T.sb_drag)
        {
            T.sb_drag = false; ReleaseCapture(); InvalidateRect(h, NULL, FALSE);
            POINT pt = { 0, 0 }; notify(TLN_VIEW, T.vlo, T.vhi, pt);
            return 0;
        }
        if (!T.dragging) return 0;
        T.dragging = false;
        ReleaseCapture();
        RECT p = plot_rect();
        int a = T.drag_x < T.drag_x2 ? T.drag_x : T.drag_x2, b = T.drag_x < T.drag_x2 ? T.drag_x2 : T.drag_x;
        if (a < p.left) a = p.left;
        if (b > p.right) b = p.right;
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (b - a >= D(4))
        {
            int64_t lo = t_of(a, &p), hi = t_of(b, &p);
            T.slo = lo; T.shi = hi;
            InvalidateRect(h, NULL, FALSE);
            notify(TLN_RANGE, lo, hi, pt);
        }
        else
        {
            InvalidateRect(h, NULL, FALSE);
            int k = bin_at(a);
            if (k >= 0) notify(TLN_CLICK, edge(k), edge(k + 1), pt);
        }
        return 0;
    }
    case WM_MBUTTONUP: if (T.panning) { T.panning = false; ReleaseCapture(); } return 0;
    case WM_LBUTTONDBLCLK:
    {
        if (!T.n || T.st.chart == 3) return 0;
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (in_bar(pt)) { timeline_reset_zoom(); POINT z = { 0, 0 }; notify(TLN_VIEW, T.vlo, T.vhi, z); return 0; }   // the scroll bar: everything
        // the start of a range; the next click is its end
        RECT p = plot_rect();
        int x = pt.x < p.left ? p.left : pt.x > p.right ? p.right : pt.x;
        T.dragging = false;
        T.picking = true; T.pick_t = t_of(x, &p); T.pick_x2 = x;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_RBUTTONUP: { POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; ClientToScreen(h, &pt); notify(TLN_MENU, 0, 0, pt); return 0; }
    case WM_CONTEXTMENU:
        if (lp == -1)
        {   // the Menu key or Shift+F10: the menu at the chart's top left corner
            RECT rc; GetClientRect(h, &rc);
            POINT pt = { rc.left + 20, rc.top + 20 }; ClientToScreen(h, &pt);
            notify(TLN_MENU, 0, 0, pt);
        }
        return 0;   // a mouse right-click is shown on WM_RBUTTONUP
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && T.picking) { T.picking = false; InvalidateRect(h, NULL, FALSE); return 0; }
        if (wp == VK_ESCAPE && T.shi) { POINT pt = { 0, 0 }; timeline_set_range(0, 0); notify(TLN_RANGE, 0, 0, pt); return 0; }
        if (has_bar())
        {
            int64_t span = T.vhi - T.vlo, a, b; full_span(&a, &b);
            switch (wp)
            {
            case VK_LEFT: pan_by(-span / 10); return 0;
            case VK_RIGHT: pan_by(span / 10); return 0;
            case VK_PRIOR: pan_by(-span * 9 / 10); return 0;
            case VK_NEXT: pan_by(span * 9 / 10); return 0;
            case VK_HOME: pan_by(a - T.vlo); return 0;
            case VK_END: pan_by(b - T.vhi); return 0;
            }
        }
        break;
    case WM_GETDLGCODE:
    {
        // the dialog keys the timeline uses itself: Esc while a range is marked or set (else the window's Esc), the paging keys
        MSG *m = (MSG *)lp;
        if (m && m->message == WM_KEYDOWN)
        {
            if (m->wParam == VK_ESCAPE && (T.picking || T.shi)) return DLGC_WANTARROWS | DLGC_WANTMESSAGE;
            if (m->wParam == VK_PRIOR || m->wParam == VK_NEXT || m->wParam == VK_HOME || m->wParam == VK_END) return DLGC_WANTARROWS | DLGC_WANTMESSAGE;
        }
        return DLGC_WANTARROWS;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void timeline_register(HINSTANCE hi)
{
    WNDCLASSEXW tc = { sizeof(tc) };
    tc.style = CS_DBLCLKS;
    tc.lpfnWndProc = timeline_proc; tc.hInstance = hi; tc.lpszClassName = TIMELINE_CLASS; tc.hCursor = LoadCursorW(NULL, IDC_CROSS);
    RegisterClassExW(&tc);
}

void timeline_set_data(int64_t *times, uint8_t *levels, int n, bool keep_view)
{
    xfree(T.t); xfree(T.lv);
    T.t = times; T.lv = levels; T.n = n;
    int64_t lo = INT64_MAX, hi = INT64_MIN;
    for (int i = 0; i < n; i++) { if (times[i] < lo) lo = times[i]; if (times[i] > hi) hi = times[i]; }
    bool had = T.dhi > T.dlo;
    if (n) { T.dlo = lo; T.dhi = hi + 1; } else { T.dlo = T.dhi = 0; }
    if (!n) { T.vlo = T.vhi = 0; compute(); InvalidateRect(T.h, NULL, FALSE); return; }
    if (keep_view && had && T.vhi > T.vlo) set_view(T.vlo, T.vhi);
    else timeline_reset_zoom();
}

void timeline_style(const TimelineStyle *s)
{
    T.st = *s;
    compute();
    if (T.h) InvalidateRect(T.h, NULL, FALSE);
}

void timeline_set_range(int64_t lo, int64_t hi) { T.slo = lo; T.shi = hi > lo ? hi : 0; if (T.h) InvalidateRect(T.h, NULL, FALSE); }

void timeline_reset_zoom(void)
{
    if (!T.n) return;
    int64_t pad = (T.dhi - T.dlo) / 50 + 60 * SEC;
    T.vlo = T.dlo - pad; T.vhi = T.dhi + pad;
    set_view(T.vlo, T.vhi);
}

void timeline_zoom_to_range(void) { if (T.shi > T.slo) { int64_t pad = (T.shi - T.slo) / 20; set_view(T.slo - pad, T.shi + pad); } }

void timeline_view(int64_t *lo, int64_t *hi, int64_t *bin) { *lo = T.vlo; *hi = T.vhi; *bin = T.bin; }

// The bins of the view, for a report: count, start time, and per bin the three series. The caller frees *counts.
int timeline_bins(int64_t *first, int64_t *bin, int (**counts)[3])
{
    *first = T.first; *bin = T.bin;
    *counts = xmalloc((size_t)(T.nb ? T.nb : 1) * sizeof(**counts));
    if (T.nb) memcpy(*counts, T.counts, (size_t)T.nb * sizeof(**counts));
    return T.nb;
}

void timeline_heat(int heat[7][24]) { memcpy(heat, T.heat, sizeof(T.heat)); }
