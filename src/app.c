// QuickEventSearch.exe: the window laid out like Event Viewer, with QuickSearch's search box on top.
//   left    the logs: Windows Logs, then Applications and Services Logs grouped as Event Viewer groups them; the log
//           or folder chosen is where the search looks (Event Viewer (Local): every log)
//   centre  the search box, the timeline of the events found (by time and level), the events found (Level, Date and
//           Time, Source, Event ID, Task Category, Log) and the selected event (General: its message; Details: XML)
//   right   Actions
// The index (index.qes in data_dir()) is loaded at start and searchable at once; a thread brings it up to date (the
// new events of every log; the first time those of the last RETENTION_DAYS days), again every minute, and saves it.
// Command line: -hidden (start without showing the window), --self-test (setup runs it after installing).
#include "qes.h"
#include "version.h"
#include <commctrl.h>
#include <uxtheme.h>
#include <shellapi.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define CLASS_NAME     L"QuickEventSearch.Main"
#define TIMELINE_CLASS L"QuickEventSearch.Timeline"
#define EXIT_EVENT     L"Global\\QuickEventSearch.Exit"   // setup asks running copies to exit (setup.h)
#define IDI_APP 1
#define BINS 72                    // timeline bars
#define RETENTION_DAYS 90
#define UPDATE_EVERY (60 * 1000)   // ms between updates of the index (M5: live)

enum { IDC_SEARCH = 100, IDC_TREE, IDC_TIMELINE, IDC_LIST, IDC_TABS, IDC_DETAIL, IDC_ACTIONS, IDC_STATUS };
enum { CMD_EXIT = 1000, CMD_REFRESH, CMD_COPY, CMD_COPY_XML, CMD_FIND, CMD_ABOUT, CMD_CASE, CMD_WW, CMD_DIA, CMD_REGEX, CMD_SYNTAX };
enum { WM_APP_CHANNELS = WM_APP + 1, WM_APP_INDEX, WM_APP_SHOW, WM_APP_QUIT };
enum { TIMER_POLL = 1 };

static HINSTANCE inst;
static HWND hwnd, hsearch, htree, htimeline, hlist, htabs, hdetail, hactions, hstatus;
static HFONT font;
static int dpi = 96;
static HANDLE instance_mutex;

// the index, shared with the indexer thread
static Store *store;
static SRWLOCK lock = SRWLOCK_INIT;
static Collect collect;                       // the update running (its progress)
static volatile LONG indexing, stop_indexing;
static HANDLE wake_indexer;                   // F5: update now
static wchar_t index_path[MAX_PATH];

static Channel *channels; static int nchannels;   // the logs of this computer (the tree)
static wchar_t **scope; static int nscope;        // the logs the search looks in (NULL: every log)
static SearchOptions options;
static int *hits; static int nhits;               // the events found, newest first
static LONG64 searched_gen = -1;                  // the index's gen the results are from
static double search_ms;
static wchar_t search_error[300];

static int D(int v) { return MulDiv(v, dpi, 96); }

static void status(const wchar_t *fmt, ...)
{
    wchar_t t[600];
    va_list a; va_start(a, fmt); vswprintf(t, 600, fmt, a); va_end(a);
    SendMessageW(hstatus, SB_SETTEXTW, 0, (LPARAM)t);
}

static void thousands(int64_t v, wchar_t *out, int cap)
{
    wchar_t raw[32]; swprintf(raw, 32, L"%lld", (long long)v);
    int n = (int)wcslen(raw), k = 0;
    for (int i = 0; i < n && k < cap - 1; i++) { if (i && (n - i) % 3 == 0 && k < cap - 2) out[k++] = ','; out[k++] = raw[i]; }
    out[k] = 0;
}

// ------------------------------------------------------------------ the indexer

static int64_t now_filetime(void) { FILETIME f; GetSystemTimeAsFileTime(&f); return ((int64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static void save_index(void)
{
    wchar_t err[400];
    AcquireSRWLockExclusive(&lock);   // compaction renumbers the texts: no search meanwhile
    int r = store_save(store, index_path, err, 400);
    ReleaseSRWLockExclusive(&lock);
    if (r) OutputDebugStringW(err);
}

static DWORD WINAPI indexer(void *p)
{
    (void)p;
    for (;;)
    {
        memset(&collect, 0, sizeof(collect));
        collect.store = store; collect.lock = &lock; collect.stop = &stop_indexing;
        collect.since = now_filetime() - (int64_t)RETENTION_DAYS * 86400 * 10000000LL;
        InterlockedExchange(&indexing, 1);
        PostMessageW(hwnd, WM_APP_INDEX, 0, 0);
        LONG64 before = store->gen;
        collect_run(&collect);
        InterlockedExchange(&indexing, 0);
        if (stop_indexing) return 0;
        if (store->gen != before) save_index();
        PostMessageW(hwnd, WM_APP_INDEX, 1, 0);
        if (WaitForSingleObject(wake_indexer, UPDATE_EVERY) == WAIT_FAILED) Sleep(UPDATE_EVERY);
        if (stop_indexing) return 0;
    }
}

// ------------------------------------------------------------------ the log tree

static HTREEITEM tree_add(HTREEITEM parent, const wchar_t *text, LPARAM data)
{
    TVINSERTSTRUCTW is = { 0 };
    is.hParent = parent; is.hInsertAfter = TVI_LAST;
    is.item.mask = TVIF_TEXT | TVIF_PARAM; is.item.pszText = (wchar_t *)text; is.item.lParam = data;
    return (HTREEITEM)SendMessageW(htree, TVM_INSERTITEMW, 0, (LPARAM)&is);
}

// The child folder of parent with this name (made if missing).
static HTREEITEM tree_folder(HTREEITEM parent, const wchar_t *name)
{
    for (HTREEITEM c = TreeView_GetChild(htree, parent); c; c = TreeView_GetNextSibling(htree, c))
    {
        wchar_t t[260]; TVITEMW it = { TVIF_TEXT | TVIF_PARAM, c }; it.pszText = t; it.cchTextMax = 260;
        TreeView_GetItem(htree, &it);
        if (it.lParam == 0 && !_wcsicmp(t, name)) return c;
    }
    return tree_add(parent, name, 0);
}

// As Event Viewer: "Microsoft-Windows-Kernel-Power/Thermal-Operational" under Microsoft > Windows > Kernel-Power.
static void fill_tree(void)
{
    SendMessageW(htree, WM_SETREDRAW, FALSE, 0);
    TreeView_DeleteAllItems(htree);
    HTREEITEM top = tree_add(TVI_ROOT, L"Event Viewer (Local)", 0);
    tree_add(top, L"Custom Views", 0);
    HTREEITEM win = tree_add(top, L"Windows Logs", 0);
    HTREEITEM apps = tree_add(top, L"Applications and Services Logs", 0);
    static const wchar_t *const order[] = { L"Application", L"Security", L"Setup", L"System", L"ForwardedEvents" };
    for (int k = 0; k < 5; k++)
        for (int i = 0; i < nchannels; i++)
            if (!_wcsicmp(channels[i].name, order[k])) tree_add(win, k == 4 ? L"Forwarded Events" : channels[i].name, i + 1);
    for (int i = 0; i < nchannels; i++)
    {
        Channel *c = &channels[i];
        if (evt_is_windows_log(c->name) || c->type == CHANNEL_ANALYTIC || c->type == CHANNEL_DEBUG) continue;   // as Event Viewer's default view
        const wchar_t *slash = wcschr(c->name, '/');
        if (!slash) { tree_add(apps, c->name, i + 1); continue; }
        wchar_t prefix[260];
        int len = (int)(slash - c->name) < 259 ? (int)(slash - c->name) : 259;
        wcsncpy(prefix, c->name, len); prefix[len] = 0;
        HTREEITEM parent = apps;
        const wchar_t *rest = prefix;
        if (!_wcsnicmp(rest, L"Microsoft-Windows-", 18)) { parent = tree_folder(tree_folder(parent, L"Microsoft"), L"Windows"); rest += 18; }
        else if (!_wcsnicmp(rest, L"Microsoft-", 10)) { parent = tree_folder(parent, L"Microsoft"); rest += 10; }
        tree_add(tree_folder(parent, rest), slash + 1, i + 1);
    }
    TreeView_Expand(htree, top, TVE_EXPAND);
    TreeView_Expand(htree, win, TVE_EXPAND);
    SendMessageW(htree, WM_SETREDRAW, TRUE, 0);
    TreeView_SelectItem(htree, top);
}

static DWORD WINAPI channels_thread(void *p)
{
    (void)p;
    int n = 0;
    Channel *c = evt_channels(&n, false);
    PostMessageW(hwnd, WM_APP_CHANNELS, (WPARAM)n, (LPARAM)c);
    return 0;
}

// The logs under a tree item (itself when it is a log).
static void collect_scope(HTREEITEM item, bool top)
{
    TVITEMW it = { TVIF_PARAM, item };
    TreeView_GetItem(htree, &it);
    if (it.lParam > 0 && it.lParam <= nchannels)
    {
        scope = xrealloc(scope, (size_t)(nscope + 1) * sizeof(wchar_t *));
        scope[nscope++] = channels[it.lParam - 1].name;
    }
    for (HTREEITEM c = TreeView_GetChild(htree, item); c; c = TreeView_GetNextSibling(htree, c)) collect_scope(c, false);
    (void)top;
}

static void set_scope(HTREEITEM item)
{
    xfree(scope); scope = NULL; nscope = 0;
    if (item && TreeView_GetParent(htree, item)) collect_scope(item, true);
    else return;   // the root: every log
    if (nscope == 0) { scope = xmalloc(sizeof(wchar_t *)); }   // a folder without logs (Custom Views): nothing
}

// ------------------------------------------------------------------ searching

static const wchar_t *log_name(int i) { return store_str(store, store->ch[store->channel[i]].name); }

static void search(void)
{
    int len = GetWindowTextLengthW(hsearch);
    wchar_t *text = xmalloc(((size_t)len + 1) * sizeof(wchar_t));
    GetWindowTextW(hsearch, text, len + 1);
    LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
    Query *q = query_parse(text, options, search_error, 300);
    xfree(text);
    xfree(hits); hits = NULL; nhits = 0;
    AcquireSRWLockShared(&lock);
    searched_gen = store->gen;
    if (q)
    {
        uint8_t *only = NULL;
        if (scope)
        {
            only = xcalloc((size_t)(store->nch ? store->nch : 1), 1);
            for (int k = 0; k < nscope; k++) { int c = store_find_channel(store, scope[k]); if (c >= 0) only[c] = 1; }
        }
        hits = query_run(q, store, only, &nhits);
        xfree(only);
        query_free(q);
    }
    ReleaseSRWLockShared(&lock);
    QueryPerformanceCounter(&t1);
    search_ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(hlist, nhits, 0);
    InvalidateRect(hlist, NULL, TRUE);
    InvalidateRect(htimeline, NULL, TRUE);
}

static void show_status(void)
{
    wchar_t total[32], found[32], logs[32];
    AcquireSRWLockShared(&lock);
    thousands(store_live(store), total, 32);
    int with = 0; for (int c = 0; c < store->nch; c++) with += store->ch[c].last_record > 0;
    ReleaseSRWLockShared(&lock);
    thousands(nhits, found, 32); thousands(with, logs, 32);
    wchar_t idx[200] = L"";
    if (indexing) swprintf(idx, 200, L"  ·  indexing: %ld of %ld logs, %lld new events", collect.channels_done, collect.channels_total, (long long)collect.events_added);
    else if (collect.denied) swprintf(idx, 200, L"  ·  %ld log(s) need administrator rights (Security)", collect.denied);
    if (search_error[0]) status(L"%ls%ls", search_error, idx);
    else status(L"%ls events found in %.0f ms  ·  %ls events in %ls logs indexed%ls", found, search_ms, total, logs, idx);
}

// ------------------------------------------------------------------ the selected event

static int selected_hit(void)
{
    int i = ListView_GetNextItem(hlist, -1, LVNI_SELECTED);
    return i >= 0 && i < nhits ? hits[i] : -1;
}

static void crlf(WBuf *b, const wchar_t *s)
{
    for (const wchar_t *c = s; *c; c++) { if (*c == '\n' && (c == s || c[-1] != '\r')) wb_addc(b, '\r'); wb_addc(b, *c); }
}

// General: a summary like Event Viewer's, then the message (or the event's data when the publisher has no message).
static wchar_t *event_text(int i)
{
    wchar_t when[32], head[1500];
    AcquireSRWLockShared(&lock);
    evt_format_time(store->time[i], when, 32);
    swprintf(head, 1500, L"Log Name:\t%ls\r\nSource:\t\t%ls\r\nLogged:\t\t%ls\r\nEvent ID:\t\t%u\r\nTask Category:\t%ls\r\nLevel:\t\t%ls\r\n"
                         L"User:\t\t%ls\r\nComputer:\t%ls\r\nProcess ID:\t%u\r\nRecord:\t\t%llu\r\n\r\n",
             log_name(i), store_str(store, store->provider[i]), when, store->id[i], store_str(store, store->task_name[i]),
             evt_level_name(store->level[i]), store_len(store, store->user[i]) ? store_str(store, store->user[i]) : L"N/A",
             store_str(store, store->computer[i]), store->pid[i], (unsigned long long)store->record[i]);
    WBuf b; wb_init(&b); wb_add(&b, head);
    if (store_len(store, store->message[i])) crlf(&b, store_str(store, store->message[i]));
    else { wb_add(&b, L"(The source has no message for this event. Its data:)\r\n\r\n"); crlf(&b, store_str(store, store->data[i])); }
    ReleaseSRWLockShared(&lock);
    return b.s;
}

static wchar_t *event_xml(int i)
{
    wchar_t name[300]; uint64_t record;
    AcquireSRWLockShared(&lock);
    wcsncpy_s(name, 300, log_name(i), _TRUNCATE); record = store->record[i];
    ReleaseSRWLockShared(&lock);
    return evt_xml(name, record);
}

static void show_detail(void)
{
    int i = selected_hit();
    if (i < 0) { SetWindowTextW(hdetail, L""); return; }
    wchar_t *t;
    if (TabCtrl_GetCurSel(htabs) == 1)
    {
        wchar_t *xml = event_xml(i);
        WBuf b; wb_init(&b);   // one element a line
        if (!*xml) wb_add(&b, L"The event is no longer in the log.");
        for (const wchar_t *c = xml; *c; c++) { if (*c == '<' && c != xml && c[-1] == '>') wb_add(&b, L"\r\n"); wb_addc(&b, *c); }
        xfree(xml);
        t = b.s;
    }
    else t = event_text(i);
    SetWindowTextW(hdetail, t);
    xfree(t);
}

static void copy_text(const wchar_t *s)
{
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (wcslen(s) + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void *p = g ? GlobalLock(g) : NULL;
    if (p) { memcpy(p, s, bytes); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
    else if (g) GlobalFree(g);
    CloseClipboard();
}

static void copy_selected(bool xml)
{
    int i = selected_hit();
    if (i < 0) return;
    wchar_t *t = xml ? event_xml(i) : event_text(i);
    copy_text(t);
    xfree(t);
    status(xml ? L"The event's XML was copied." : L"The event was copied.");
}

// ------------------------------------------------------------------ the timeline: the events found, by time and level

static void timeline_range(int64_t *lo, int64_t *hi)
{
    // hits are newest first
    *hi = nhits ? store->time[hits[0]] : 0;
    *lo = nhits ? store->time[hits[nhits - 1]] : 0;
}

static int bin_of(int64_t t, int64_t lo, int64_t hi)
{
    if (hi <= lo) return BINS - 1;
    int b = (int)((double)(t - lo) / (double)(hi - lo) * BINS);
    return b >= BINS ? BINS - 1 : b < 0 ? 0 : b;
}

static LRESULT CALLBACK timeline_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom), old = SelectObject(mem, bmp);
        FillRect(mem, &rc, GetSysColorBrush(COLOR_WINDOW));
        AcquireSRWLockShared(&lock);
        int64_t lo, hi; timeline_range(&lo, &hi);
        int counts[BINS][3] = { 0 }, top = 1;   // per bar: errors (critical too), warnings, the rest
        for (int i = 0; i < nhits; i++)
        {
            int e = hits[i];
            if (e >= store->n) continue;
            uint8_t l = store->level[e];
            counts[bin_of(store->time[e], lo, hi)][l == 1 || l == 2 ? 0 : l == 3 ? 1 : 2]++;
        }
        ReleaseSRWLockShared(&lock);
        for (int b = 0; b < BINS; b++) { int s = counts[b][0] + counts[b][1] + counts[b][2]; if (s > top) top = s; }
        SelectObject(mem, font); SetBkMode(mem, TRANSPARENT); SetTextColor(mem, RGB(110, 110, 110));
        int label = D(16), x0 = D(6), w = rc.right - 2 * x0, base = rc.bottom - label, room = base - D(4);
        static const COLORREF colors[3] = { RGB(0xe0, 0x3b, 0x3b), RGB(0xf2, 0xa9, 0x1d), RGB(0x2f, 0x86, 0xe6) };
        for (int b = 0; b < BINS && nhits; b++)
        {
            int l = x0 + w * b / BINS, r = x0 + w * (b + 1) / BINS - 1, y = base;
            for (int k = 2; k >= 0; k--)
            {
                if (!counts[b][k]) continue;
                int hgt = (int)((double)counts[b][k] / top * room); if (hgt < 1) hgt = 1;
                RECT bar = { l, y - hgt, r > l ? r : l + 1, y };
                HBRUSH br = CreateSolidBrush(colors[k]); FillRect(mem, &bar, br); DeleteObject(br);
                y -= hgt;
            }
        }
        RECT axis = { x0, base, x0 + w, base + 1 };
        FillRect(mem, &axis, GetSysColorBrush(COLOR_3DSHADOW));
        if (nhits)
        {
            wchar_t a[32], z[32];
            evt_format_time(lo, a, 32); evt_format_time(hi, z, 32);
            RECT tr = { x0, base + 1, x0 + w, rc.bottom };
            DrawTextW(mem, a, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            DrawTextW(mem, z, -1, &tr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        }
        else { RECT tr = rc; DrawTextW(mem, L"Timeline: the events found, by time and level", -1, &tr, DT_CENTER | DT_SINGLELINE | DT_VCENTER); }
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    {
        // a click on a bar selects the newest event of its time
        if (!nhits) return 0;
        RECT rc; GetClientRect(h, &rc);
        int x0 = D(6), w = rc.right - 2 * x0, b = (int)(((short)LOWORD(lp) - x0) * (int64_t)BINS / (w > 0 ? w : 1));
        int found = -1;
        AcquireSRWLockShared(&lock);
        int64_t lo, hi; timeline_range(&lo, &hi);
        for (int i = 0; i < nhits && found < 0; i++) if (bin_of(store->time[hits[i]], lo, hi) <= b) found = i;
        ReleaseSRWLockShared(&lock);
        if (found >= 0)
        {
            ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_SetItemState(hlist, found, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(hlist, found, FALSE);
            SetFocus(hlist);
        }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ------------------------------------------------------------------ actions (Event Viewer's Actions pane)

static const struct { const wchar_t *text; int cmd; } Actions[] = {
    { L"Search", 0 }, { L"    Find…\tCtrl+F", CMD_FIND }, { L"    Search syntax\tF1", CMD_SYNTAX }, { L"    Update the index\tF5", CMD_REFRESH },
    { L"", 0 }, { L"Event", 0 }, { L"    Copy\tCtrl+C", CMD_COPY }, { L"    Copy as XML", CMD_COPY_XML },
    { L"", 0 }, { L"    About QuickEventSearch", CMD_ABOUT },
};

static void about(void)
{
    wchar_t t[600];
    swprintf(t, 600, L"QuickEventSearch %ls\n\nInstant search in the Windows event logs.\n\nIndex: %ls\nKept: the last %d days.",
             QES_VERSION_SHORT, index_path, RETENTION_DAYS);
    MessageBoxW(hwnd, t, L"About QuickEventSearch", MB_OK | MB_ICONINFORMATION);
}

static void syntax(void)
{
    MessageBoxW(hwnd,
        L"Words\tevery word must be found: in the message, source, log, task, data, computer or user (a number is also an event ID)\n"
        L"a | b\teither (also OR)\n"
        L"!a\tnot (also NOT)\n"
        L"< > ( )\tgrouping:  <error | warning> log:system\n"
        L"\"a b\"\ta phrase\n"
        L"* ?\twildcards:  fail*start\n\n"
        L"id:\t4624   4624;4625   4624-4634   >4000\n"
        L"level:\tcritical  error  warning  information  verbose   (level:critical;error)\n"
        L"source:\tthe provider:  source:kernel-power\n"
        L"log:\tthe log:  log:system\n"
        L"msg: data: task: user: computer: pid: record:\n"
        L"date:\ttoday  yesterday  last2hours  past3days  thisweek  2026-12-16  2026-12-01..2026-12-16  >2026-12-16t14:00\n\n"
        L"case: ww: regex: diacritics:   before a term:  case:Error  regex:\"fail(ed|ure)\"\n"
        L"count:\tat most n results:  count:50 level:error\n\n"
        L"Search menu: Match case Ctrl+I, Match whole word Ctrl+B, Match diacritics Ctrl+M, Enable regex Ctrl+R.",
        L"Search syntax", MB_OK);
}

static void build_menu(void);

static void command(int id)
{
    switch (id)
    {
    case CMD_EXIT: DestroyWindow(hwnd); break;
    case CMD_REFRESH: SetEvent(wake_indexer); break;
    case CMD_FIND: SetFocus(hsearch); SendMessageW(hsearch, EM_SETSEL, 0, -1); break;
    case CMD_COPY: copy_selected(false); break;
    case CMD_COPY_XML: copy_selected(true); break;
    case CMD_ABOUT: about(); break;
    case CMD_SYNTAX: syntax(); break;
    case CMD_CASE: case CMD_WW: case CMD_DIA: case CMD_REGEX:
        if (id == CMD_CASE) options.match_case = !options.match_case;
        else if (id == CMD_WW) options.whole_word = !options.whole_word;
        else if (id == CMD_DIA) options.diacritics = !options.diacritics;
        else options.regex = !options.regex;
        build_menu();
        search(); show_status(); show_detail();
        break;
    }
}

// ------------------------------------------------------------------ layout

static void make_font(void)
{
    NONCLIENTMETRICSW m = { sizeof(m) };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0, dpi);
    if (font) DeleteObject(font);
    font = CreateFontIndirectW(&m.lfMessageFont);
    HWND all[] = { hsearch, htree, hlist, htabs, hdetail, hactions, hstatus };
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) if (all[i]) SendMessageW(all[i], WM_SETFONT, (WPARAM)font, TRUE);
}

static void layout(void)
{
    RECT rc; GetClientRect(hwnd, &rc);
    SendMessageW(hstatus, WM_SIZE, 0, 0);
    RECT sr; GetWindowRect(hstatus, &sr);
    int W = rc.right, H = rc.bottom - (sr.bottom - sr.top), gap = D(4);
    int sh = D(26), left = W * 22 / 100, right = W * 17 / 100;
    if (left < D(180)) left = D(180);
    if (right < D(160)) right = D(160);
    int cx = left + gap, cw = W - left - right - 2 * gap;
    int y = gap + sh + gap;
    MoveWindow(hsearch, cx, gap, cw, sh, TRUE);
    MoveWindow(htree, 0, 0, left, H, TRUE);
    MoveWindow(hactions, W - right, 0, right, H, TRUE);
    int tl = D(72), rest = H - y - tl - gap, lh = rest * 55 / 100;
    MoveWindow(htimeline, cx, y, cw, tl, TRUE);
    y += tl + gap;
    MoveWindow(hlist, cx, y, cw, lh, TRUE);
    y += lh + gap;
    MoveWindow(htabs, cx, y, cw, H - y, TRUE);
    RECT tr = { 0, 0, cw, H - y }; TabCtrl_AdjustRect(htabs, FALSE, &tr);
    MoveWindow(hdetail, cx + tr.left, y + tr.top, tr.right - tr.left, tr.bottom - tr.top, TRUE);
}

static HIMAGELIST level_icons(void)
{
    int s = GetSystemMetricsForDpi(SM_CXSMICON, dpi);
    HIMAGELIST il = ImageList_Create(s, s, ILC_COLOR32 | ILC_MASK, 3, 0);
    const wchar_t *ids[] = { IDI_ERROR, IDI_WARNING, IDI_INFORMATION };
    for (int i = 0; i < 3; i++)
    {
        HICON ic = NULL;
        if (FAILED(LoadIconWithScaleDown(NULL, ids[i], s, s, &ic))) ic = LoadIconW(NULL, ids[i]);
        ImageList_AddIcon(il, ic);
    }
    return il;
}

static HWND child(const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int id)
{
    return CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)id, inst, NULL);
}

static void create_children(void)
{
    hsearch = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, IDC_SEARCH);
    SendMessageW(hsearch, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search the events: words, id:4625, level:error, source:, log:, date:today …  (F1: syntax)");
    htree = child(WC_TREEVIEWW, L"", WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS, WS_EX_CLIENTEDGE, IDC_TREE);
    SetWindowTheme(htree, L"Explorer", NULL);
    htimeline = child(TIMELINE_CLASS, L"", 0, WS_EX_CLIENTEDGE, IDC_TIMELINE);
    hlist = child(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_SINGLESEL, WS_EX_CLIENTEDGE, IDC_LIST);
    ListView_SetExtendedListViewStyle(hlist, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP);
    SetWindowTheme(hlist, L"Explorer", NULL);
    static const struct { const wchar_t *name; int w; } cols[] = {
        { L"Level", 105 }, { L"Date and Time", 140 }, { L"Source", 200 }, { L"Event ID", 65 }, { L"Task Category", 130 }, { L"Log", 160 } };
    for (int i = 0; i < 6; i++)
    {
        LVCOLUMNW c = { LVCF_TEXT | LVCF_WIDTH | LVCF_FMT };
        c.pszText = (wchar_t *)cols[i].name; c.cx = D(cols[i].w); c.fmt = i == 3 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        ListView_InsertColumn(hlist, i, &c);
    }
    ListView_SetImageList(hlist, level_icons(), LVSIL_SMALL);
    htabs = child(WC_TABCONTROLW, L"", WS_CLIPSIBLINGS, 0, IDC_TABS);
    TCITEMW ti = { TCIF_TEXT };
    ti.pszText = L"General"; TabCtrl_InsertItem(htabs, 0, &ti);
    ti.pszText = L"Details"; TabCtrl_InsertItem(htabs, 1, &ti);
    hdetail = child(L"EDIT", L"", WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, WS_EX_CLIENTEDGE, IDC_DETAIL);
    SetWindowPos(hdetail, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    hactions = child(L"LISTBOX", L"", WS_VSCROLL | LBS_NOTIFY | LBS_USETABSTOPS | LBS_NOINTEGRALHEIGHT, WS_EX_CLIENTEDGE, IDC_ACTIONS);
    for (size_t i = 0; i < sizeof(Actions) / sizeof(Actions[0]); i++) SendMessageW(hactions, LB_ADDSTRING, 0, (LPARAM)Actions[i].text);
    hstatus = child(STATUSCLASSNAMEW, L"", SBARS_SIZEGRIP, 0, IDC_STATUS);
    make_font();
}

static void build_menu(void)
{
    HMENU old = GetMenu(hwnd);
    HMENU bar = CreateMenu(), file = CreatePopupMenu(), action = CreatePopupMenu(), srch = CreatePopupMenu(), help = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, CMD_EXIT, L"E&xit");
    AppendMenuW(action, MF_STRING, CMD_REFRESH, L"&Update the index\tF5");
    AppendMenuW(action, MF_SEPARATOR, 0, NULL);
    AppendMenuW(action, MF_STRING, CMD_COPY, L"&Copy\tCtrl+C");
    AppendMenuW(action, MF_STRING, CMD_COPY_XML, L"Copy as &XML");
    AppendMenuW(srch, MF_STRING, CMD_FIND, L"&Find…\tCtrl+F");
    AppendMenuW(srch, MF_SEPARATOR, 0, NULL);
    AppendMenuW(srch, MF_STRING | (options.match_case ? MF_CHECKED : 0), CMD_CASE, L"Match &case\tCtrl+I");
    AppendMenuW(srch, MF_STRING | (options.whole_word ? MF_CHECKED : 0), CMD_WW, L"Match &whole word\tCtrl+B");
    AppendMenuW(srch, MF_STRING | (options.diacritics ? MF_CHECKED : 0), CMD_DIA, L"Match &diacritics\tCtrl+M");
    AppendMenuW(srch, MF_STRING | (options.regex ? MF_CHECKED : 0), CMD_REGEX, L"Enable &regex\tCtrl+R");
    AppendMenuW(help, MF_STRING, CMD_SYNTAX, L"&Search syntax\tF1");
    AppendMenuW(help, MF_STRING, CMD_ABOUT, L"&About QuickEventSearch");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)action, L"&Action");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)srch, L"&Search");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, L"&Help");
    SetMenu(hwnd, bar);
    if (old) DestroyMenu(old);
}

// QuickSearch's shortcuts for what M1 has (M2: all of them).
static HACCEL make_accelerators(void)
{
    ACCEL a[] = {
        { FVIRTKEY, VK_F5, CMD_REFRESH }, { FCONTROL | FVIRTKEY, 'F', CMD_FIND }, { FVIRTKEY, VK_F1, CMD_SYNTAX },
        { FCONTROL | FVIRTKEY, 'I', CMD_CASE }, { FCONTROL | FVIRTKEY, 'B', CMD_WW }, { FCONTROL | FVIRTKEY, 'M', CMD_DIA },
        { FCONTROL | FVIRTKEY, 'R', CMD_REGEX },
    };
    return CreateAcceleratorTableW(a, (int)(sizeof(a) / sizeof(a[0])));
}

// ------------------------------------------------------------------ the window

static void list_text(NMLVDISPINFOW *d)
{
    int k = d->item.iItem;
    if (k < 0 || k >= nhits) return;
    AcquireSRWLockShared(&lock);
    int e = hits[k];
    if (e >= store->n) { ReleaseSRWLockShared(&lock); return; }
    uint8_t l = store->level[e];
    if (d->item.mask & LVIF_IMAGE) d->item.iImage = l == 1 || l == 2 ? 0 : l == 3 ? 1 : 2;
    if (d->item.mask & LVIF_TEXT)
    {
        wchar_t *o = d->item.pszText; int cap = d->item.cchTextMax;
        switch (d->item.iSubItem)
        {
        case 0: wcsncpy_s(o, cap, evt_level_name(l), _TRUNCATE); break;
        case 1: evt_format_time(store->time[e], o, cap); break;
        case 2: wcsncpy_s(o, cap, store_str(store, store->provider[e]), _TRUNCATE); break;
        case 3: swprintf(o, cap, L"%u", store->id[e]); break;
        case 4: wcsncpy_s(o, cap, store_str(store, store->task_name[e]), _TRUNCATE); break;
        case 5: wcsncpy_s(o, cap, log_name(e), _TRUNCATE); break;
        }
    }
    ReleaseSRWLockShared(&lock);
}

// The index changed (new events, or renumbered by a save): search again, keeping the selected event when it is still found.
static void refresh_results(void)
{
    int sel = selected_hit();
    uint64_t rec = 0; uint16_t ch = 0;
    AcquireSRWLockShared(&lock);
    bool changed = store->gen != searched_gen;
    if (sel >= 0 && sel < store->n) { rec = store->record[sel]; ch = store->channel[sel]; }
    ReleaseSRWLockShared(&lock);
    if (!changed) { show_status(); return; }
    int top = ListView_GetTopIndex(hlist);
    search();
    if (sel >= 0)
    {
        AcquireSRWLockShared(&lock);
        int found = -1;
        for (int i = 0; i < nhits && found < 0; i++) if (store->record[hits[i]] == rec && store->channel[hits[i]] == ch) found = i;
        ReleaseSRWLockShared(&lock);
        if (found >= 0)
        {
            ListView_SetItemState(hlist, found, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            if (top > 0) ListView_EnsureVisible(hlist, found, FALSE);
        }
    }
    show_status();
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CREATE:
        hwnd = h;
        dpi = (int)GetDpiForWindow(h);
        create_children();
        build_menu();
        { HANDLE t = CreateThread(NULL, 0, channels_thread, NULL, 0, NULL); if (t) CloseHandle(t); }
        SetTimer(h, TIMER_POLL, 700, NULL);
        return 0;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO *)lp)->ptMinTrackSize.x = D(760); ((MINMAXINFO *)lp)->ptMinTrackSize.y = D(480); return 0;
    case WM_DPICHANGED:
    {
        dpi = HIWORD(wp);
        RECT *r = (RECT *)lp;
        make_font();
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_TIMER:
        // while indexing: new events show up as they come
        if (wp == TIMER_POLL) refresh_results();
        return 0;
    case WM_APP_CHANNELS:
        channels = (Channel *)lp; nchannels = (int)wp;
        if (channels) fill_tree();
        return 0;
    case WM_APP_INDEX: refresh_results(); return 0;
    case WM_APP_SHOW:
        ShowWindow(h, IsIconic(h) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(h);
        return 0;
    case WM_APP_QUIT: DestroyWindow(h); return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_SEARCH && HIWORD(wp) == EN_CHANGE) { search(); show_status(); show_detail(); return 0; }
        if (LOWORD(wp) == IDC_ACTIONS && HIWORD(wp) == LBN_DBLCLK)
        {
            int i = (int)SendMessageW(hactions, LB_GETCURSEL, 0, 0);
            if (i >= 0 && i < (int)(sizeof(Actions) / sizeof(Actions[0])) && Actions[i].cmd) command(Actions[i].cmd);
            return 0;
        }
        if (LOWORD(wp) >= CMD_EXIT) command(LOWORD(wp));
        return 0;
    case WM_NOTIFY:
    {
        NMHDR *n = (NMHDR *)lp;
        if (n->idFrom == IDC_TREE && n->code == TVN_SELCHANGEDW)
        {
            set_scope(((NMTREEVIEWW *)lp)->itemNew.hItem);
            search(); show_status(); show_detail();
            return 0;
        }
        if (n->idFrom == IDC_LIST && n->code == LVN_GETDISPINFOW) { list_text((NMLVDISPINFOW *)lp); return 0; }
        if (n->idFrom == IDC_LIST && n->code == LVN_ITEMCHANGED)
        {
            NMLISTVIEW *v = (NMLISTVIEW *)lp;
            if ((v->uNewState ^ v->uOldState) & LVIS_SELECTED) show_detail();
            return 0;
        }
        if (n->idFrom == IDC_LIST && n->code == LVN_KEYDOWN && ((NMLVKEYDOWN *)lp)->wVKey == 'C' && GetKeyState(VK_CONTROL) < 0)
        {
            copy_selected(false);
            return 0;
        }
        if (n->idFrom == IDC_TABS && n->code == TCN_SELCHANGE) { show_detail(); return 0; }
        break;
    }
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static DWORD WINAPI exit_watch(void *ev)
{
    if (WaitForSingleObject((HANDLE)ev, INFINITE) == WAIT_OBJECT_0) PostMessageW(hwnd, WM_APP_QUIT, 0, 0);
    return 0;
}

static void say(const char *s)
{
    DWORD w;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)strlen(s), &w, NULL);
}

// --self-test (setup runs it after installing): indexes the last day of the System log, searches it, saves the index
// and loads it back. Exit code 0 when it works; the problem is written to the standard output otherwise.
static int self_test(void)
{
    const char *problem = NULL;
    wchar_t tmp[MAX_PATH], path[MAX_PATH], err[400];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(path, MAX_PATH, L"%lsqes-self-test-%lu.qes", tmp, GetCurrentProcessId());
    Store *s = store_new();
    Collect c = { 0 };
    c.store = s; c.only = L"System"; c.threads = 1;
    c.since = now_filetime() - 7LL * 86400 * 10000000LL;
    collect_run(&c);
    int sys = store_find_channel(s, L"System"), n = 0;
    if (sys < 0 || s->ch[sys].error[0]) problem = "the System log could not be read";
    if (!problem && store_live(s) > 0)
    {
        wchar_t q[64]; swprintf(q, 64, L"id:%u log:system", s->id[0]);
        SearchOptions o = { 0 };
        Query *qq = query_parse(q, o, err, 400);
        int *h = qq ? query_run(qq, s, NULL, &n) : NULL;
        if (n < 1) problem = "searching the index did not find an event it holds";
        xfree(h); query_free(qq);
    }
    int events = store_live(s);
    if (!problem && store_save(s, path, err, 400)) problem = "the index could not be saved";
    if (!problem)
    {
        Store *t = store_load(path, err, 400);
        if (!t || store_live(t) != events) problem = "the saved index could not be read back";
        store_free(t);
    }
    store_free(s);
    DeleteFileW(path);
    char line[200];
    if (!problem) sprintf(line, "it read %d events of the System log, searched them, saved and loaded the index.", events);
    say(problem ? problem : line);
    say("\r\n");
    return problem ? 1 : 0;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE prev, PWSTR cmd, int show)
{
    (void)prev;
    inst = hi;
    if (cmd && wcsstr(cmd, L"--self-test")) return self_test();
    bool hidden = cmd && wcsstr(cmd, L"-hidden");
    // one instance: a second start shows the running one
    instance_mutex = CreateMutexW(NULL, TRUE, L"Local\\QuickEventSearch.Instance");
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        HWND other = FindWindowW(CLASS_NAME, NULL);
        if (other) { AllowSetForegroundWindow(ASFW_ANY); PostMessageW(other, WM_APP_SHOW, 0, 0); }
        return 0;
    }
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    // the saved index: searchable at once
    swprintf(index_path, MAX_PATH, L"%ls\\index.qes", data_dir());
    wchar_t err[400];
    store = GetFileAttributesW(index_path) != INVALID_FILE_ATTRIBUTES ? store_load(index_path, err, 400) : NULL;
    if (!store) store = store_new();

    WNDCLASSEXW tc = { sizeof(tc) };
    tc.lpfnWndProc = timeline_proc; tc.hInstance = hi; tc.lpszClassName = TIMELINE_CLASS; tc.hCursor = LoadCursorW(NULL, IDC_HAND);
    RegisterClassExW(&tc);
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = wnd_proc; wc.hInstance = hi; wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_BTNFACE);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);
    int sdpi = (int)GetDpiForSystem(), ww = MulDiv(1280, sdpi, 96), wh = MulDiv(800, sdpi, 96);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (ww > wa.right - wa.left) ww = wa.right - wa.left;
    if (wh > wa.bottom - wa.top) wh = wa.bottom - wa.top;
    CreateWindowExW(0, CLASS_NAME, L"QuickEventSearch", WS_OVERLAPPEDWINDOW, wa.left + (wa.right - wa.left - ww) / 2,
                    wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh, NULL, NULL, hi, NULL);
    if (!hwnd) return 1;
    search(); show_status();
    wake_indexer = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE idx = CreateThread(NULL, 0, indexer, NULL, 0, NULL);
    HACCEL accel = make_accelerators();
    HANDLE exit_event = CreateEventW(NULL, FALSE, FALSE, EXIT_EVENT);
    if (exit_event) { HANDLE t = CreateThread(NULL, 0, exit_watch, exit_event, 0, NULL); if (t) CloseHandle(t); }
    if (!hidden) ShowWindow(hwnd, show == SW_SHOWMINNOACTIVE ? SW_SHOWNORMAL : show);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0)
    {
        if (accel && TranslateAcceleratorW(hwnd, accel, &m)) continue;
        if (!IsDialogMessageW(hwnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    // stop the indexer (it stops between events) and keep what it read
    InterlockedExchange(&stop_indexing, 1);
    SetEvent(wake_indexer);
    if (idx) { WaitForSingleObject(idx, 30000); CloseHandle(idx); }
    save_index();
    if (instance_mutex) CloseHandle(instance_mutex);
    return 0;
}
