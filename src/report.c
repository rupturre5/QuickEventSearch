// The timeline report (M6): what the events found look like over time, as a PDF or a CSV. Only counts: levels, the
// bins of the timeline, the week's heat map, the sources, event IDs and logs that occur most; never a message, an
// account or a computer name, so the report can be passed on.
#include "app.h"
#include "version.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const wchar_t *a; uint16_t id; int n, err, warn; } Count;

static int by_count(const void *x, const void *y)
{
    const Count *a = x, *b = y;
    return a->n != b->n ? (a->n < b->n ? 1 : -1) : _wcsicmp(a->a, b->a);
}

// Counts per key (a string, and optionally an event ID); returns the counts sorted, most first.
static Count *tally(const Store *s, const int *hits, int n, int kind, int *out)
{
    // kind 0: source, 1: source + ID, 2: log
    int cap = 256, m = 0;
    Count *c = xmalloc((size_t)cap * sizeof(Count));
    // an open-addressing table on (string id, event id)
    int hcap = 1; while (hcap < n * 2 + 16) hcap <<= 1;
    int *slot = xmalloc((size_t)hcap * sizeof(int));
    memset(slot, -1, (size_t)hcap * sizeof(int));
    uint32_t *keys = xmalloc((size_t)cap * sizeof(uint32_t));
    for (int k = 0; k < n; k++)
    {
        int e = hits[k];
        if (e >= s->n) continue;
        uint32_t str = kind == 2 ? (uint32_t)s->ch[s->channel[e]].name : s->provider[e];
        uint16_t id = kind == 1 ? s->id[e] : 0;
        uint32_t key = str * 2654435761u ^ id * 40503u;
        int h = (int)(key & (uint32_t)(hcap - 1));
        while (slot[h] >= 0 && !(keys[slot[h]] == str && c[slot[h]].id == id)) h = (h + 1) & (hcap - 1);
        if (slot[h] < 0)
        {
            if (m == cap) { cap *= 2; c = xrealloc(c, (size_t)cap * sizeof(Count)); keys = xrealloc(keys, (size_t)cap * sizeof(uint32_t)); }
            c[m] = (Count){ store_str(s, str), id, 0, 0, 0 }; keys[m] = str; slot[h] = m++;
        }
        Count *t = &c[slot[h]];
        t->n++;
        if (s->level[e] == 1 || s->level[e] == 2) t->err++; else if (s->level[e] == 3) t->warn++;
    }
    xfree(slot); xfree(keys);
    qsort(c, (size_t)m, sizeof(Count), by_count);
    *out = m;
    return c;
}

// The report's bars: on the local clock when an hour or more long (r_l0: the first one's local time), else equal.
static bool r_local; static int64_t r_l0, r_b0, r_bin;
static int64_t r_edge(int64_t i) { return r_local ? ft_from_local(r_l0 + r_bin * i) : r_b0 + r_bin * i; }
static int r_bin_of(int64_t t)
{
    if (!r_local) return t < r_b0 ? -1 : (int)((t - r_b0) / r_bin);
    int64_t l = ft_local(t);
    return l < r_l0 ? (t >= r_b0 ? 0 : -1) : (int)((l - r_l0) / r_bin);
}

static void span_text(int64_t bin, wchar_t *out, int cap)
{
    int64_t s = bin / 10000000;
    if (s < 60) swprintf(out, cap, L"%lld second%ls", s, s != 1 ? L"s" : L"");
    else if (s < 3600) swprintf(out, cap, L"%lld minute%ls", s / 60, s / 60 != 1 ? L"s" : L"");
    else if (s < 86400) swprintf(out, cap, L"%lld hour%ls", s / 3600, s / 3600 > 1 ? L"s" : L"");
    else swprintf(out, cap, L"%lld day%ls", s / 86400, s / 86400 > 1 ? L"s" : L"");
}

static void csv_cell(WBuf *b, const wchar_t *s)
{
    wb_addc(b, '"');
    for (; *s; s++) { if (*s == '"') wb_addc(b, '"'); wb_addc(b, *s); }
    wb_addc(b, '"');
}

static const wchar_t *const Days[7] = { L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday", L"Sunday" };

#define TOP 15

bool report_timeline(const ReportInfo *ri, const wchar_t *path, bool pdf, wchar_t *err, int errcap)
{
    const Store *s = ri->store;
    // the totals
    int lv[3] = { 0 };
    int64_t first = 0, last = 0;
    for (int k = 0; k < ri->nhits; k++)
    {
        int e = ri->hits[k];
        if (e >= s->n) continue;
        int l = s->level[e];
        lv[l == 1 || l == 2 ? 0 : l == 3 ? 1 : 2]++;
        int64_t t = s->time[e];
        if (!first || t < first) first = t;
        if (t > last) last = t;
    }
    // the bars and the heat map from the events of the report (the time range chosen), with the timeline's bar size
    int64_t b0, bin; int (*bins)[3];
    { int (*tb)[3]; timeline_bins(&b0, &bin, &tb); xfree(tb); }
    if (bin <= 0) bin = 3600LL * 10000000;
    {   // a bar size the range allows, of the timeline's round sizes (doubling gave 5 min 20 s)
        static const int64_t Round[] = { 1, 5, 15, 30, 60, 300, 900, 1800, 3600, 3 * 3600, 6 * 3600, 12 * 3600, 86400,
                                         2 * 86400, 7 * 86400, 14 * 86400, 30 * 86400, 91 * 86400, 365 * 86400 };
        int k = 0, n = (int)(sizeof(Round) / sizeof(Round[0]));
        while (k < n - 1 && (Round[k] * 10000000 < bin || (first && (last - first) / (Round[k] * 10000000) > 2000))) k++;
        bin = Round[k] * 10000000;
    }
    // the bars start on the local clock (a day at midnight, 6 hours at 0, 6, 12, 18), with each moment's offset:
    // bars of an hour or more are counted on the local clock (in summer too; a day the clock changes is 23 or 25
    // hours), shorter ones are equal
    int nb = 0;
    r_local = bin >= 3600LL * 10000000; r_bin = bin;
    if (first && r_local)
    {
        r_l0 = (ft_local(first) / bin) * bin; b0 = r_b0 = ft_from_local(r_l0);
        nb = (int)((ft_local(last) - r_l0) / bin) + 1;
    }
    else if (first)
    {
        int64_t bias = ft_local(first) - first;
        b0 = r_b0 = first - ((first + bias) % bin + bin) % bin;
        nb = (int)((last - b0) / bin) + 1;
    }
    else b0 = r_b0 = 0;
    if (nb < 0) nb = 0;
    bins = xcalloc((size_t)(nb ? nb : 1), sizeof(*bins));
    int heat[7][24]; memset(heat, 0, sizeof(heat));
    for (int k = 0; k < ri->nhits; k++)
    {
        int e = ri->hits[k];
        if (e >= s->n) continue;
        int l = s->level[e], c = l == 1 || l == 2 ? 0 : l == 3 ? 1 : 2;
        int64_t t = s->time[e];
        int i = r_bin_of(t);
        if (i >= 0 && i < nb) bins[i][c]++;
        int64_t lt64 = ft_local(t); FILETIME lt = { (DWORD)lt64, (DWORD)(lt64 >> 32) }; SYSTEMTIME st;
        FileTimeToSystemTime(&lt, &st);
        heat[(st.wDayOfWeek + 6) % 7][st.wHour]++;   // Monday first, as the timeline
    }
    int nsrc, nid, nlog;
    Count *src = tally(s, ri->hits, ri->nhits, 0, &nsrc), *ids = tally(s, ri->hits, ri->nhits, 1, &nid), *logs = tally(s, ri->hits, ri->nhits, 2, &nlog);
    // the busiest bins
    int order[10], norder = 0;
    for (int i = 0; i < nb; i++)
    {
        int t = bins[i][0] + bins[i][1] + bins[i][2];
        if (!t) continue;
        int j;
        if (norder < 10) j = norder++;   // room left: placed below
        else
        {   // full: only one busier than the last of the ten takes its place (the 10th was compared before it was set)
            int u = bins[order[9]][0] + bins[order[9]][1] + bins[order[9]][2];
            if (t <= u) continue;
            j = 9;
        }
        while (j > 0) { int u = bins[order[j - 1]][0] + bins[order[j - 1]][1] + bins[order[j - 1]][2]; if (u >= t) break; order[j] = order[j - 1]; j--; }
        order[j] = i;
    }
    wchar_t made[32], a[32], z[32], span[32], total[32];
    FILETIME now; GetSystemTimeAsFileTime(&now);
    evt_format_time((int64_t)now.dwHighDateTime << 32 | now.dwLowDateTime, made, 32);
    evt_format_time(first, a, 32); evt_format_time(last, z, 32);
    span_text(bin, span, 32);
    swprintf(total, 32, L"%d", ri->nhits);
    bool ok;
    if (!pdf)
    {
        WBuf b; wb_init(&b);
        wb_add(&b, L"QuickEventSearch timeline report\r\n");
        wchar_t t[400];
        wb_add(&b, L"Made,"); csv_cell(&b, made); wb_add(&b, L"\r\nSearch,"); csv_cell(&b, ri->search); wb_add(&b, L"\r\nFilter,"); csv_cell(&b, ri->filter);
        wb_add(&b, L"\r\nWhen,"); csv_cell(&b, ri->when); wb_add(&b, L"\r\nTime range,"); csv_cell(&b, ri->range);
        swprintf(t, 400, L"\r\nEvents,%d\r\nErrors and critical,%d\r\nWarnings,%d\r\nOther,%d\r\nFirst,%ls\r\nLast,%ls\r\n\r\n", ri->nhits, lv[0], lv[1], lv[2], a, z);
        wb_add(&b, t);
        wb_add(&b, L"Timeline\r\nFrom,To,Errors and critical,Warnings,Other,Total\r\n");
        for (int i = 0; i < nb; i++)
        {
            wchar_t f[32], u[32];
            if (r_edge(i + 1) <= r_edge(i)) continue;   // the hour the clock skips: no row of no time
            evt_format_time(r_edge(i), f, 32); evt_format_time(r_edge(i + 1), u, 32);
            swprintf(t, 400, L"%ls,%ls,%d,%d,%d,%d\r\n", f, u, bins[i][0], bins[i][1], bins[i][2], bins[i][0] + bins[i][1] + bins[i][2]);
            wb_add(&b, t);
        }
        wb_add(&b, L"\r\nDay and hour\r\nDay");
        for (int h = 0; h < 24; h++) { swprintf(t, 400, L",%02d", h); wb_add(&b, t); }
        wb_add(&b, L"\r\n");
        for (int d = 0; d < 7; d++) { wb_add(&b, Days[d]); for (int h = 0; h < 24; h++) { swprintf(t, 400, L",%d", heat[d][h]); wb_add(&b, t); } wb_add(&b, L"\r\n"); }
        wb_add(&b, L"\r\nSources\r\nSource,Events,Errors and critical,Warnings\r\n");
        for (int i = 0; i < nsrc; i++) { csv_cell(&b, src[i].a); swprintf(t, 400, L",%d,%d,%d\r\n", src[i].n, src[i].err, src[i].warn); wb_add(&b, t); }
        wb_add(&b, L"\r\nEvent IDs\r\nSource,Event ID,Events,Errors and critical,Warnings\r\n");
        for (int i = 0; i < nid; i++) { csv_cell(&b, ids[i].a); swprintf(t, 400, L",%u,%d,%d,%d\r\n", ids[i].id, ids[i].n, ids[i].err, ids[i].warn); wb_add(&b, t); }
        wb_add(&b, L"\r\nLogs\r\nLog,Events,Errors and critical,Warnings\r\n");
        for (int i = 0; i < nlog; i++) { csv_cell(&b, logs[i].a); swprintf(t, 400, L",%d,%d,%d\r\n", logs[i].n, logs[i].err, logs[i].warn); wb_add(&b, t); }
        ok = write_utf8(path, b.s, err, errcap);
        wb_free(&b);
    }
    else
    {
        const COLORREF Ink = RGB(27, 29, 33), Dim = RGB(93, 100, 112), Rule = RGB(217, 221, 227), Band = RGB(244, 245, 247);
        const COLORREF Series[3] = { RGB(214, 69, 65), RGB(230, 162, 39), RGB(77, 140, 230) };
        Pdf *p = pdf_new("QuickEventSearch timeline report");
        double L = pdf_left(p), R = pdf_right(p), W = R - L;
        pdf_text(p, L, pdf_y(p) + 20, L"Timeline report", 20, PDF_BOLD, RGB(20, 93, 191));
        pdf_space(p, 30);
        wchar_t t[600];
        swprintf(t, 600, L"Made %ls with QuickEventSearch %ls", made, QES_VERSION_SHORT);
        pdf_para(p, L, t, 9, PDF_REGULAR, Dim);
        pdf_space(p, 8);
        // what was searched
        const wchar_t *k[5] = { L"Search", L"Filter", L"When", L"Time range", L"Events" };
        const wchar_t *v[5] = { ri->search[0] ? ri->search : L"(everything)", ri->filter, ri->when, ri->range, total };
        double xs[3] = { L, L + 80, R };
        for (int i = 0; i < 5; i++) { const wchar_t *cells[2] = { k[i], v[i] }; pdf_row(p, xs, 2, cells, 9.5, i == 4 ? PDF_BOLD : PDF_REGULAR, i % 2 ? (COLORREF)-1 : Band); }
        pdf_space(p, 6);
        swprintf(t, 600, L"From %ls to %ls. Errors and critical: %d · warnings: %d · other: %d.", a[0] ? a : L"-", z[0] ? z : L"-", lv[0], lv[1], lv[2]);
        pdf_para(p, L, t, 9.5, PDF_REGULAR, Ink);
        // the chart: stacked bars of the timeline's bins
        pdf_heading(p, L"The events over time", 13);
        swprintf(t, 600, L"Each bar: %ls (the timeline's view when the report was made).", span);
        pdf_para(p, L, t, 8.5, PDF_REGULAR, Dim);
        double ch = 150, cy = pdf_y(p) + 6;
        pdf_need(p, ch + 40); cy = pdf_y(p) + 6;
        int top = 1;
        for (int i = 0; i < nb; i++) { int u = bins[i][0] + bins[i][1] + bins[i][2]; if (u > top) top = u; }
        pdf_line(p, L, cy + ch, R, cy + ch, 0.6, Rule);
        pdf_line(p, L, cy, R, cy, 0.3, Rule);
        swprintf(t, 600, L"%d", top); pdf_text(p, L, cy - 2, t, 7, PDF_REGULAR, Dim);
        double bw = nb ? W / nb : W;
        for (int i = 0; i < nb; i++)
        {
            double y = cy + ch;
            for (int sx = 0; sx < 3; sx++)
            {
                if (!bins[i][sx]) continue;
                double h = bins[i][sx] * ch / top; if (h < 0.6) h = 0.6;
                y -= h;
                pdf_rect(p, L + i * bw + (bw > 3 ? bw * 0.12 : 0), y, bw > 3 ? bw * 0.76 : bw, h, Series[sx]);
            }
        }
        if (nb)
        {
            wchar_t f[32], u[32];
            evt_format_time(r_edge(0), f, 32); evt_format_time(r_edge(nb), u, 32);
            pdf_text(p, L, cy + ch + 11, f, 7.5, PDF_REGULAR, Dim);
            pdf_text(p, R - pdf_width(u, -1, 7.5, PDF_REGULAR), cy + ch + 11, u, 7.5, PDF_REGULAR, Dim);
        }
        const wchar_t *Names[3] = { L"Errors and critical", L"Warnings", L"Other" };
        double lx = L + W / 2 - 110;
        for (int sx = 0; sx < 3; sx++) { pdf_rect(p, lx, cy + ch + 5, 7, 7, Series[sx]); pdf_text(p, lx + 10, cy + ch + 11.5, Names[sx], 7.5, PDF_REGULAR, Ink); lx += 20 + pdf_width(Names[sx], -1, 7.5, PDF_REGULAR); }
        pdf_move(p, cy + ch + 22);
        // the busiest periods
        if (norder)
        {
            pdf_heading(p, L"The busiest periods", 13);
            double bx[6] = { L, L + 150, L + 260, L + 340, L + 420, R };
            const wchar_t *hd[5] = { L"From", L"Events", L"Errors", L"Warnings", L"Other" };
            pdf_row(p, bx, 5, hd, 8.5, PDF_BOLD, Band);
            for (int i = 0; i < norder; i++)
            {
                int q = order[i]; wchar_t f[32], c1[16], c2[16], c3[16], c4[16];
                evt_format_time(r_edge(q), f, 32);
                swprintf(c1, 16, L"%d", bins[q][0] + bins[q][1] + bins[q][2]); swprintf(c2, 16, L"%d", bins[q][0]); swprintf(c3, 16, L"%d", bins[q][1]); swprintf(c4, 16, L"%d", bins[q][2]);
                const wchar_t *cells[5] = { f, c1, c2, c3, c4 };
                pdf_row(p, bx, 5, cells, 8.5, PDF_REGULAR, (COLORREF)-1);
            }
        }
        // the heat map
        pdf_heading(p, L"Day of the week and hour", 13);
        pdf_need(p, 7 * 15 + 30);
        int htop = 1; for (int d = 0; d < 7; d++) for (int h = 0; h < 24; h++) if (heat[d][h] > htop) htop = heat[d][h];
        double hx = L + 62, cw = (R - hx) / 24, hy = pdf_y(p);
        for (int h = 0; h < 24; h += 2) { swprintf(t, 600, L"%02d", h); pdf_text(p, hx + h * cw + 1, hy + 8, t, 7, PDF_REGULAR, Dim); }
        hy += 12;
        for (int d = 0; d < 7; d++)
        {
            pdf_text(p, L, hy + d * 15 + 10, Days[d], 8, PDF_REGULAR, Ink);
            for (int h = 0; h < 24; h++)
            {
                double f = (double)heat[d][h] / htop;
                COLORREF c = heat[d][h] ? RGB((int)(235 - f * 215), (int)(242 - f * 150), (int)(252 - f * 60)) : RGB(248, 249, 250);
                pdf_rect(p, hx + h * cw + 0.5, hy + d * 15 + 0.5, cw - 1, 14, c);
            }
        }
        pdf_move(p, hy + 7 * 15 + 6);
        swprintf(t, 600, L"Darker: more events (at most %d in one hour of one day of the week).", htop);
        pdf_para(p, L, t, 8, PDF_REGULAR, Dim);
        // the sources, event IDs, logs
        double sx4[5] = { L, L + 300, L + 360, L + 420, R };
        const wchar_t *sh[4] = { L"Source", L"Events", L"Errors", L"Warnings" };
        pdf_heading(p, L"Sources", 13);
        pdf_row(p, sx4, 4, sh, 8.5, PDF_BOLD, Band);
        for (int i = 0; i < nsrc && i < TOP; i++)
        {
            wchar_t c1[16], c2[16], c3[16]; swprintf(c1, 16, L"%d", src[i].n); swprintf(c2, 16, L"%d", src[i].err); swprintf(c3, 16, L"%d", src[i].warn);
            const wchar_t *cells[4] = { src[i].a[0] ? src[i].a : L"(none)", c1, c2, c3 };
            pdf_row(p, sx4, 4, cells, 8.5, PDF_REGULAR, (COLORREF)-1);
        }
        if (nsrc > TOP) { swprintf(t, 600, L"…and %d more sources (the CSV report lists them all).", nsrc - TOP); pdf_para(p, L, t, 8, PDF_REGULAR, Dim); }
        double ix[6] = { L, L + 250, L + 300, L + 360, L + 420, R };
        const wchar_t *ih[5] = { L"Source", L"ID", L"Events", L"Errors", L"Warnings" };
        pdf_heading(p, L"Event IDs", 13);
        pdf_row(p, ix, 5, ih, 8.5, PDF_BOLD, Band);
        for (int i = 0; i < nid && i < TOP; i++)
        {
            wchar_t c0[16], c1[16], c2[16], c3[16]; swprintf(c0, 16, L"%u", ids[i].id); swprintf(c1, 16, L"%d", ids[i].n); swprintf(c2, 16, L"%d", ids[i].err); swprintf(c3, 16, L"%d", ids[i].warn);
            const wchar_t *cells[5] = { ids[i].a[0] ? ids[i].a : L"(none)", c0, c1, c2, c3 };
            pdf_row(p, ix, 5, cells, 8.5, PDF_REGULAR, (COLORREF)-1);
        }
        if (nid > TOP) { swprintf(t, 600, L"…and %d more.", nid - TOP); pdf_para(p, L, t, 8, PDF_REGULAR, Dim); }
        const wchar_t *lh[4] = { L"Log", L"Events", L"Errors", L"Warnings" };
        pdf_need(p, ((nlog < TOP ? nlog : TOP) + 1) * 15.0 + 90);   // the logs' table and the closing note stay together
        pdf_heading(p, L"Logs", 13);
        pdf_row(p, sx4, 4, lh, 8.5, PDF_BOLD, Band);
        for (int i = 0; i < nlog && i < TOP; i++)
        {
            wchar_t c1[16], c2[16], c3[16]; swprintf(c1, 16, L"%d", logs[i].n); swprintf(c2, 16, L"%d", logs[i].err); swprintf(c3, 16, L"%d", logs[i].warn);
            const wchar_t *cells[4] = { logs[i].a, c1, c2, c3 };
            pdf_row(p, sx4, 4, cells, 8.5, PDF_REGULAR, (COLORREF)-1);
        }
        if (nlog > TOP) { swprintf(t, 600, L"…and %d more logs (the CSV report lists them all).", nlog - TOP); pdf_para(p, L, t, 8, PDF_REGULAR, Dim); }
        pdf_space(p, 10);
        pdf_para(p, L, L"The report holds counts only: no event message, account or computer name.", 8, PDF_REGULAR, Dim);
        ok = pdf_save(p, path, err, errcap);
        pdf_free(p);
    }
    xfree(bins); xfree(src); xfree(ids); xfree(logs);
    return ok;
}

// ------------------------------------------------------------------ the crash report (M7)

// The crash analysis as a PDF or a CSV: the assumption, then each finding. File names only: no path, account or
// computer name.
bool report_crash(const CrashReport *r, const wchar_t *path, bool pdf, wchar_t *err, int errcap)
{
    wchar_t made[32];
    FILETIME now; GetSystemTimeAsFileTime(&now);
    evt_format_time((int64_t)now.dwHighDateTime << 32 | now.dwLowDateTime, made, 32);
    bool ok;
    if (!pdf)
    {
        WBuf b; wb_init(&b);
        wb_add(&b, L"Kind,Finding,Times,First,Last,Code,Parameters,Module,Version,Description,Program,What it means,Probable cause,Confidence,Seen in,Stack\r\n");
        for (int i = 0; i < r->n; i++)
        {
            const CrashFinding *x = &r->f[i];
            wchar_t a[32], z[32], code[16] = L"", par[100] = L"", n[16];
            evt_format_time(x->first, a, 32); evt_format_time(x->last, z, 32);
            if (x->code) swprintf(code, 16, L"0x%08X", x->code);
            if (x->kind == CF_BSOD) swprintf(par, 100, L"0x%llX 0x%llX 0x%llX 0x%llX", (unsigned long long)x->p[0], (unsigned long long)x->p[1], (unsigned long long)x->p[2], (unsigned long long)x->p[3]);
            swprintf(n, 16, L"%d", x->count);
            const wchar_t *f[15] = { crash_kind_name(x->kind), x->title, n, a, z, code, par, x->module, x->version, x->desc, x->app, x->meaning, x->cause,
                                     crash_confidence(x->confidence), x->evidence };
            for (int c = 0; c < 15; c++) { if (c) wb_addc(&b, ','); csv_cell(&b, f[c]); }
            wb_addc(&b, ',');
            wchar_t *st = x->stack ? wdup(x->stack) : wdup(L"");      // one cell: frames joined by " | "
            for (wchar_t *q = st; *q; q++) if (*q == '\r') *q = ' '; else if (*q == '\n') *q = '|';
            for (size_t n = wcslen(st); n && (st[n - 1] == ' ' || st[n - 1] == '|'); n--) st[n - 1] = 0;
            csv_cell(&b, st); xfree(st);
            wb_add(&b, L"\r\n");
        }
        if (r->nsus)
        {
            wb_add(&b, L"\r\nSuspect,Module,Description,Crashes,Confidence\r\n");
            for (int i = 0; i < r->nsus; i++)
            {
                wchar_t k[16], n[16]; swprintf(k, 16, L"%d", i + 1); swprintf(n, 16, L"%d", r->sus[i].crashes);
                const wchar_t *f[5] = { k, r->sus[i].module, r->sus[i].desc, n, crash_confidence(r->sus[i].confidence) };
                for (int c = 0; c < 5; c++) { if (c) wb_addc(&b, ','); csv_cell(&b, f[c]); }
                wb_add(&b, L"\r\n");
            }
        }
        if (r->config)
        {
            wb_add(&b, L"\r\nCrash dump settings\r\n");
            for (const wchar_t *q = r->config; *q; )
            {
                const wchar_t *e = wcschr(q, '\n'); int len = e ? (int)(e - q) : (int)wcslen(q);
                if (len && q[len - 1] == '\r') len--;
                wchar_t *ln = wdupn(q, len); csv_cell(&b, ln); xfree(ln); wb_add(&b, L"\r\n");
                q += e ? e - q + 1 : len;
            }
        }
        ok = write_utf8(path, b.s, err, errcap);
        wb_free(&b);
        return ok;
    }
    const COLORREF Ink = RGB(27, 29, 33), Dim = RGB(93, 100, 112), Band = RGB(244, 245, 247), Rule = RGB(217, 221, 227);
    const COLORREF Conf[3] = { RGB(120, 126, 136), RGB(230, 162, 39), RGB(214, 69, 65) };
    Pdf *p = pdf_new("QuickEventSearch crash analysis");
    double L = pdf_left(p), R = pdf_right(p);
    pdf_text(p, L, pdf_y(p) + 20, L"Crash analysis", 20, PDF_BOLD, RGB(20, 93, 191));
    pdf_space(p, 30);
    wchar_t t[1000];
    swprintf(t, 1000, L"Made %ls with QuickEventSearch %ls", made, QES_VERSION_SHORT);
    pdf_para(p, L, t, 9, PDF_REGULAR, Dim);
    swprintf(t, 1000, L"What was read: %ls Crash dumps found: %d.%ls%ls", r->scope, r->dumps_found, r->dump_setting[0] ? L" Windows writes: " : L"", r->dump_setting);
    pdf_para(p, L, t, 9, PDF_REGULAR, Dim);
    pdf_heading(p, L"Assumption", 13);
    pdf_para(p, L, r->summary, 10, PDF_REGULAR, Ink);
    if (r->notes && r->notes[0]) { pdf_space(p, 4); pdf_para(p, L, r->notes, 8.5, PDF_REGULAR, Dim); }
    if (r->nsus)
    {
        pdf_heading(p, L"Suspects", 13);
        pdf_para(p, L, L"The modules named as the cause, ranked by how many crashes they are in and how sure the finding is.", 8.5, PDF_REGULAR, Dim);
        pdf_space(p, 4);
        double xs[6] = { L, L + 22, L + 200, L + 360, L + 420, R };
        const wchar_t *hd[5] = { L"#", L"Module", L"Description", L"Crashes", L"Confidence" };
        pdf_row(p, xs, 5, hd, 8.5, PDF_BOLD, Band);
        for (int i = 0; i < r->nsus; i++)
        {
            wchar_t k[16], n[16]; swprintf(k, 16, L"%d", i + 1); swprintf(n, 16, L"%d", r->sus[i].crashes);
            const wchar_t *cells[5] = { k, r->sus[i].module, r->sus[i].desc, n, crash_confidence(r->sus[i].confidence) };
            pdf_row(p, xs, 5, cells, 8.5, PDF_REGULAR, (COLORREF)-1);
        }
    }
    if (r->n)
    {
        pdf_heading(p, L"Findings", 13);
        double xs[6] = { L, L + 95, L + 330, L + 370, L + 435, R };
        const wchar_t *hd[5] = { L"Kind", L"Finding", L"Times", L"Last", L"Confidence" };
        pdf_row(p, xs, 5, hd, 8.5, PDF_BOLD, Band);
        for (int i = 0; i < r->n; i++)
        {
            const CrashFinding *x = &r->f[i];
            wchar_t n[16], z[32]; swprintf(n, 16, L"%d", x->count); evt_format_time(x->last, z, 32); z[10] = 0;
            const wchar_t *cells[5] = { crash_kind_name(x->kind), x->title, n, z, crash_confidence(x->confidence) };
            pdf_row(p, xs, 5, cells, 8.5, PDF_REGULAR, (COLORREF)-1);
        }
        for (int i = 0; i < r->n; i++)
        {
            const CrashFinding *x = &r->f[i];
            pdf_need(p, 110);
            pdf_space(p, 10);
            pdf_line(p, L, pdf_y(p), R, pdf_y(p), 0.5, Rule);
            pdf_space(p, 4);
            pdf_para(p, L, x->title, 11, PDF_BOLD, Ink);
            wchar_t a[32], z[32]; evt_format_time(x->first, a, 32); evt_format_time(x->last, z, 32);
            if (x->count > 1) swprintf(t, 1000, L"%d times, %ls to %ls", x->count, a, z); else swprintf(t, 1000, L"Once, %ls", a);
            pdf_para(p, L, t, 9, PDF_REGULAR, Dim);
            if (x->params[0]) { pdf_para(p, L, L"Parameters:", 8.5, PDF_BOLD, Dim); pdf_para(p, L + 8, x->params, 8, PDF_MONO, Dim); }
            else if (x->kind == CF_BSOD && (x->p[0] || x->p[1] || x->p[2] || x->p[3]))
            {
                swprintf(t, 1000, L"Parameters: 0x%llX, 0x%llX, 0x%llX, 0x%llX", (unsigned long long)x->p[0], (unsigned long long)x->p[1], (unsigned long long)x->p[2], (unsigned long long)x->p[3]);
                pdf_para(p, L, t, 8.5, PDF_MONO, Dim);
            }
            if (x->module[0])
            {
                swprintf(t, 1000, L"Module: %ls%ls%ls%ls%ls", x->module, x->version[0] ? L" " : L"", x->version, x->desc[0] ? L", " : L"", x->desc);   // no maker: a company may be a person's name
                pdf_para(p, L, t, 9, PDF_REGULAR, Ink);
            }
            swprintf(t, 1000, L"What it means: %ls", x->meaning);
            pdf_para(p, L, t, 9.5, PDF_REGULAR, Ink);
            pdf_need(p, 30);
            pdf_rect(p, L, pdf_y(p) + 3, 3, 10, Conf[x->confidence < 0 ? 0 : x->confidence > 2 ? 2 : x->confidence]);
            swprintf(t, 1000, L"Probable cause (%ls confidence): %ls", crash_confidence(x->confidence), x->cause);
            pdf_para(p, L + 8, t, 9.5, PDF_REGULAR, Ink);
            swprintf(t, 1000, L"Seen in: %ls", x->evidence);
            pdf_para(p, L, t, 8.5, PDF_REGULAR, Dim);
            const wchar_t *blocks[2] = { x->stack, x->drivers }, *names[2] = { L"Stack (top 12 frames):", L"Drivers in the dump not made by Microsoft:" };
            for (int k = 0; k < 2; k++)
            {
                if (!blocks[k]) continue;
                wchar_t *cut = wdup(blocks[k]); int lines = 0;      // the first lines only
                for (wchar_t *q = cut; *q; q++) if (*q == '\n' && ++lines == (k ? 20 : 12)) { q[1] = 0; break; }
                int nl = 1; for (const wchar_t *q = cut; *q; q++) nl += *q == '\n';
                pdf_need(p, 16 + nl * 7 * 1.35);   // the block on one page: its title and its lines together
                pdf_space(p, 3);
                pdf_para(p, L, names[k], 8.5, PDF_BOLD, Dim);
                pdf_para(p, L + 8, cut, 7, PDF_MONO, Dim);
                xfree(cut);
            }
        }
    }
    if (r->config)
    {
        pdf_heading(p, L"Crash dump settings", 13);
        pdf_para(p, L, r->config, 9, PDF_REGULAR, Ink);
    }
    pdf_space(p, 12);
    pdf_para(p, L, L"This is an assumption drawn from the event logs, Windows Error Reporting and the crash dumps, not a certainty: check it before acting on it. "
                   L"The report names files (drivers, programs) only: no path, account or computer name. The dumps were read locally and are not included.", 8, PDF_REGULAR, Dim);
    ok = pdf_save(p, path, err, errcap);
    pdf_free(p);
    return ok;
}
