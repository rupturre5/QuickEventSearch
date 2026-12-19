// QuickEventSearch.exe: the window laid out like Event Viewer, with QuickSearch's search box on top.
//   left    the logs: Windows Logs, then Applications and Services Logs grouped as Event Viewer groups them; the log
//           or folder chosen is where the search looks (Event Viewer (Local): every log)
//   centre  the search box with the filter and the time window, the timeline of the events found, the events found
//           and the selected event (General: its message; Details: its XML)
//   right   Actions
// The panes are resized by dragging the bars between them. Themes (System, Light, Dark, Gray, Black), menus and
// shortcuts are QuickSearch's. The index (index.qes in data_dir()) is loaded at start and searchable at once; a
// thread keeps it up to date and saves it. Searches run on a thread of their own.
// Command line: -hidden (start in the tray), --self-test (setup runs it after installing).
#include "app.h"
#include "version.h"
#include <commctrl.h>
#include <commdlg.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define CLASS_NAME  L"QuickEventSearch.Main"
#define TABS_CLASS  L"QuickEventSearch.Tabs"
#define EXIT_EVENT  L"Global\\QuickEventSearch.Exit"   // setup asks running copies to exit (setup.h)
#define IDI_APP 1
#define UPDATE_EVERY (5 * 60 * 1000)   // ms between full updates (new logs); events come live meanwhile
#define SAVE_EVERY (5 * 60 * 1000)     // live changes are saved at most this often (the file is large)
#define HOTKEY_ID 1

enum { IDC_SEARCH = 100, IDC_FILTER, IDC_WHEN, IDC_TREE, IDC_TIMELINE, IDC_LIST, IDC_TABS, IDC_DETAIL, IDC_ACTIONS, IDC_CSUM, IDC_CLIST, IDC_CDETAIL, IDC_GSEARCH, IDC_GLIST, IDC_GDETAIL };
enum {
    CMD_EXIT = 1000, CMD_REFRESH, CMD_COPY, CMD_COPY_XML, CMD_FIND, CMD_ABOUT, CMD_CASE, CMD_WW, CMD_DIA, CMD_REGEX, CMD_SYNTAX,
    CMD_SETTINGS, CMD_SETTINGS2, CMD_REBUILD, CMD_ADMIN, CMD_ADVANCED, CMD_HISTORY, CMD_BACK, CMD_FORWARD, CMD_ADD_BOOKMARK,
    CMD_ORGANIZE_BOOKMARKS, CMD_ADD_FILTER, CMD_ORGANIZE_FILTERS, CMD_PROPERTIES, CMD_SHOW, CMD_ASC, CMD_DESC,
    CMD_CLEAR_RANGE, CMD_ZOOM_RANGE, CMD_RESET_ZOOM,
    CMD_FILTER_SOURCE, CMD_FILTER_ID, CMD_AROUND, CMD_LOG_PROPS, CMD_CLEAR_LOG, CMD_SAVE_LOG, CMD_OPEN_SAVED, CMD_EXPORT_CSV, CMD_EXPORT_XML, CMD_REMOVE_SAVED, CMD_GUIDE, CMD_REPORT, CMD_CRASH, CMD_CRASH_DUMP, CMD_TOGGLE_LEFT, CMD_TOGGLE_RIGHT, CMD_CRASH_FOLDER, CMD_CRASH_SYMBOLS, CMD_CRASH_PDF, CMD_CRASH_CSV, CMD_VIEW_EVENTS, CMD_VIEW_CRASH, CMD_VIEW_CODES, CMD_CODE_DOCS, CMD_CODE_COPY, CMD_CODE_LOOKUP, CMD_STRIP_MORE,
    CMD_THEME = 1900, CMD_CHART = 1110, CMD_WHEN = 1120, CMD_COLUMN = 1200, CMD_SORT = 1230, CMD_FILTER = 1300, CMD_BOOKMARK = 1500, CMD_LAST = 1999,
};
enum { WM_APP_CHANNELS = WM_APP + 1, WM_APP_INDEX, WM_APP_SHOW, WM_APP_QUIT, WM_APP_RESULTS, WM_APP_TRAY, WM_APP_SAVED, WM_APP_CRASH, WM_APP_FOCUS };
enum { TIMER_POLL = 1, TIMER_COMMIT };
enum { SPLIT_NONE = -1, SPLIT_LEFT, SPLIT_RIGHT, SPLIT_TIMELINE, SPLIT_DETAIL, SPLIT_COUNT };

static HINSTANCE inst;
static HWND hwnd, hsearch, hfilter, hwhen, htree, htimeline, hlist, htabs, hdetail, hactions;
static HWND hcsum, hclist, hcdetail;          // the CrashForensics tab: summary, findings, the finding's detail
static HWND hgsearch, hglist, hgdetail;       // the Error codes tab: its search, the codes, the code's text
static int *ghits, nghits;                    // the codes found (indexes into the glossary)
static HFONT mono_font, search_font;
static RECT search_frame, gsearch_frame;    // the search boxes' frames (drawn by the window; the edits sit inside)
static int view_mode;                         // 0 Events, 1 CrashForensics, 2 Error codes
static RECT strip_rect;                       // the view strip (Events | CrashForensics)
static HFONT font, bold_font;
static int dpi = 96;
static HANDLE instance_mutex;
static wchar_t instance_name[80];      // the mutex of this data folder (one instance per folder)
static uintptr_t instance_tag;         // ... and the mark on the main window, so that a second start finds this folder's window
#define INSTANCE_PROP L"QuickEventSearch.Instance"
static void note_exit(const wchar_t *why);
static ULONGLONG menu_closed_at;   // when a menu (the window's or the tray's) last closed: Exit from a menu comes right after
static AppSettings S;
static HistItem *hist; static int nhist;
static NOTIFYICONDATAW tray;
static UINT taskbar_created;

// theme
static bool dark;
static COLORREF fg, bg, edit_bg, dim, hot_bg, line_color, accent;
static bool extra_theme; static COLORREF row_sel, row_sel_text, surface_2;   // an extra theme (themes.h): its selection and band colours
static HBRUSH bg_brush, edit_brush;

// the index, shared with the indexer thread
static Store *store;
static SRWLOCK lock = SRWLOCK_INIT;
static Collect collect;                       // the update running (its progress)
static volatile LONG indexing, stop_indexing, rebuild_requested, retention_days = 90;
static HANDLE wake_indexer;                   // F5: update now
static HANDLE live_wake;                      // a subscribed log has new events
static volatile LONG live_logs;               // the logs subscribed to
static volatile LONG denied_logs;             // the logs the last full update could not read (rights)
static wchar_t index_path[MAX_PATH];

static Channel *channels; static int nchannels;   // the logs of this computer (the tree)
static wchar_t **scope; static int nscope; static bool scoped;   // the logs the search looks in (not scoped: every log)
static wchar_t *scope_log;                        // the log chosen in the tree, when it is one log
static bool scope_saved;                          // ... and it is a saved log (.evtx) opened
static wchar_t **saved_names; static int nsaved;  // the saved logs opened ("Saved: name.evtx"), in the tree
static bool around_view;   // "Events around this one" shown (its time range set, its empty search not kept for Back)
static uint64_t around_rec; static int around_ch = -1;   // Events around this one: the event to select
static HTREEITEM menu_item;                       // the tree item a context menu is for

// the results: every event found (all), and those of the time range chosen on the timeline (hits)
static int *all; static int64_t *all_t; static int nall;
static int *hits; static int nhits;
static int64_t range_lo, range_hi;                // hi 0: no range
static LONG64 result_gen = -1;                    // the index's gen the results are from
static double search_ms;
static wchar_t search_error[300];
static bool search_partial;   // the last results gave up on a too costly regular expression (shown in red)
static wchar_t notice[200]; static ULONGLONG notice_until;   // a one-off answer kept a few seconds (live updates would hide it)
static volatile LONG search_id, pending;          // the newest search asked; searches not answered yet
static wchar_t status_text[600];

// back and forward
static wchar_t **nav; static int nnav, navpos = -1;
static bool navigating;

static int detail_tab;                            // 0 General, 1 Details
static RECT splits[SPLIT_COUNT], status_rect;
static int dragging = SPLIT_NONE;

static int shown[COL_COUNT], nshown;              // the list's columns, in order

static const int DefaultWidths[COL_COUNT] = { 105, 140, 200, 65, 130, 170, 160, 120, 80, 80, 400 };
static const wchar_t *const WhenNames[] = { L"All", L"Last hour", L"Last 4 hours", L"Last day", L"Last week", L"Last year" };
static const int64_t WhenSpan[] = { 0, 3600, 4 * 3600, 86400, 7 * 86400, 365 * 86400 };

static int D(int v) { return MulDiv(v, dpi, 96); }
static int U(int px) { return MulDiv(px, 96, dpi); }   // pixels back to 96-dpi units

static bool status_bad;   // the status is a search's error: shown in red

static void status(const wchar_t *fmt, ...)
{
    status_bad = false;
    va_list a; va_start(a, fmt); vswprintf(status_text, 600, fmt, a); va_end(a);
    InvalidateRect(hwnd, &status_rect, FALSE);
}

static void thousands(int64_t v, wchar_t *out, int cap)
{
    wchar_t raw[32]; swprintf(raw, 32, L"%lld", (long long)v);
    int n = (int)wcslen(raw), k = 0;
    for (int i = 0; i < n && k < cap - 1; i++) { if (i && (n - i) % 3 == 0 && raw[i - 1] != '-' && k < cap - 2) out[k++] = ','; out[k++] = raw[i]; }
    out[k] = 0;
}

static int64_t now_filetime(void) { FILETIME f; GetSystemTimeAsFileTime(&f); return ((int64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; }

static bool is_admin(void)
{
    HANDLE t; TOKEN_ELEVATION e = { 0 }; DWORD n = 0;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) return false;
    GetTokenInformation(t, TokenElevation, &e, sizeof(e), &n);
    CloseHandle(t);
    return e.TokenIsElevated != 0;
}

static void save_settings(void)
{
    wchar_t err[300];
    if (!settings_save(&S, err, 300)) OutputDebugStringW(err);
}

// ------------------------------------------------------------------ the indexer

static void save_index(void)
{
    wchar_t err[400];
    AcquireSRWLockExclusive(&lock);   // compaction renumbers the texts: no search meanwhile
    int r = store_save(store, index_path, err, 400);
    ReleaseSRWLockExclusive(&lock);
    if (r) OutputDebugStringW(err);
}

// The logs the live subscriptions cover: every log of the index read without error (not the saved ones).
static Live *start_live(void)
{
    AcquireSRWLockShared(&lock);
    wchar_t **names = xmalloc((size_t)(store->nch ? store->nch : 1) * sizeof(wchar_t *));
    int n = 0;
    for (int c = 0; c < store->nch; c++)
        if (!store->ch[c].saved && !store->ch[c].error[0] && store->ch[c].last_record > 0) names[n++] = wdup(store_str(store, store->ch[c].name));
    ReleaseSRWLockShared(&lock);
    Live *l = live_start((const wchar_t *const *)names, n, live_wake);
    for (int i = 0; i < n; i++) xfree(names[i]);
    xfree(names);
    InterlockedExchange(&live_logs, live_count(l));
    return l;
}

static DWORD WINAPI indexer(void *p)
{
    (void)p;
    Live *live = NULL;
    bool full = true;
    ULONGLONG saved_at = GetTickCount64();
    for (;;)
    {
        if (InterlockedExchange(&rebuild_requested, 0))
        {
            AcquireSRWLockExclusive(&lock);
            for (int c = 0; c < store->nch; c++) if (!store->ch[c].saved) store_remove_channel(store, c, UINT64_MAX);
            store_compact(store);
            ReleaseSRWLockExclusive(&lock);
            full = true;
        }
        wchar_t **changed = NULL; int nchanged = 0;
        if (!full && live) { Sleep(300); changed = live_take(live, &nchanged); }   // a moment: the events of a burst come together
        if (full || nchanged)
        {
            memset(&collect, 0, sizeof(collect));
            collect.store = store; collect.lock = &lock; collect.stop = &stop_indexing;
            collect.since = now_filetime() - (int64_t)retention_days * 86400 * 10000000LL;
            if (!full) { collect.only_list = (const wchar_t *const *)changed; collect.nonly = nchanged; collect.threads = 2; }
            InterlockedExchange(&indexing, full);
            PostMessageW(hwnd, WM_APP_INDEX, 0, 0);
            LONG64 before = store->gen;
            collect_run(&collect);
            InterlockedExchange(&indexing, 0);
            if (full) InterlockedExchange(&denied_logs, collect.denied);
            if (stop_indexing) { xfree(changed); live_stop(live); return 0; }
            if (store->gen != before && (full || GetTickCount64() - saved_at > SAVE_EVERY)) { save_index(); saved_at = GetTickCount64(); }
            PostMessageW(hwnd, WM_APP_INDEX, 1, 0);
            if (full) { live_stop(live); live = start_live(); }   // new logs get a subscription too
        }
        xfree(changed);
        HANDLE w[2] = { wake_indexer, live_wake };
        DWORD r = WaitForMultipleObjects(2, w, FALSE, UPDATE_EVERY);
        if (stop_indexing) { live_stop(live); return 0; }
        full = r != WAIT_OBJECT_0 + 1;   // F5, the time, a rebuild: everything; a subscription: its logs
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
        if (evt_is_windows_log(c->name) || c->type == CHANNEL_ANALYTIC || c->type == CHANNEL_DEBUG) continue;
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
    // the saved logs opened (kept in the index)
    // the names stay allocated: a search waiting on its thread may hold them (a few bytes each time a log is opened)
    nsaved = 0;
    saved_names = NULL;
    AcquireSRWLockShared(&lock);
    for (int c = 0; c < store->nch; c++)
        if (store->ch[c].saved)
        {
            saved_names = xrealloc(saved_names, ((size_t)nsaved + 1) * sizeof(wchar_t *));
            saved_names[nsaved++] = wdup(store_str(store, store->ch[c].name));
        }
    ReleaseSRWLockShared(&lock);
    if (nsaved)
    {
        HTREEITEM sv = tree_add(top, L"Saved Logs", 0);
        for (int k = 0; k < nsaved; k++) tree_add(sv, saved_names[k] + 7, -(k + 1));   // without "Saved: "
        TreeView_Expand(htree, sv, TVE_EXPAND);
    }
    TreeView_Expand(htree, top, TVE_EXPAND);
    TreeView_Expand(htree, win, TVE_EXPAND);
    SendMessageW(htree, WM_SETREDRAW, TRUE, 0);
    TreeView_SelectItem(htree, top);
}

// The log a tree item is (NULL for a folder); *saved: a saved log.
static const wchar_t *item_log(HTREEITEM item, bool *saved)
{
    TVITEMW it = { TVIF_PARAM, item };
    if (saved) *saved = false;
    if (!item || !TreeView_GetItem(htree, &it)) return NULL;
    if (it.lParam > 0 && it.lParam <= nchannels) return channels[it.lParam - 1].name;
    if (it.lParam < 0 && -it.lParam <= nsaved) { if (saved) *saved = true; return saved_names[-it.lParam - 1]; }
    return NULL;
}

static DWORD WINAPI channels_thread(void *p)
{
    (void)p;
    int n = 0;
    Channel *c = evt_channels(&n, false);
    PostMessageW(hwnd, WM_APP_CHANNELS, (WPARAM)n, (LPARAM)c);
    return 0;
}

static void collect_scope(HTREEITEM item)
{
    const wchar_t *log = item_log(item, NULL);
    if (log)
    {
        scope = xrealloc(scope, (size_t)(nscope + 1) * sizeof(wchar_t *));
        scope[nscope++] = (wchar_t *)log;
    }
    for (HTREEITEM c = TreeView_GetChild(htree, item); c; c = TreeView_GetNextSibling(htree, c)) collect_scope(c);
}

static void set_scope(HTREEITEM item)
{
    xfree(scope); scope = NULL; nscope = 0; scoped = false; scope_log = NULL;
    if (!item || !TreeView_GetParent(htree, item)) return;   // the root: every log
    scoped = true;
    collect_scope(item);
    scope_log = (wchar_t *)item_log(item, &scope_saved);
}

// ------------------------------------------------------------------ searching (on a thread of its own)

typedef struct {
    Query *q; LONG id; bool keep;
    wchar_t **scope; int nscope; bool scoped;
    int sort; bool desc; int64_t since;
} Request;

typedef struct {
    LONG id; bool keep;
    int *hits; int64_t *times; uint8_t *levels; int n;
    LONG64 gen; double ms;
    bool partial;   // a regular expression too costly for every event: the search stopped early
} Result;

static CRITICAL_SECTION req_cs;
static Request *next_req;
static HANDLE search_wake;

static DWORD WINAPI searcher(void *p)
{
    (void)p;
    for (;;)
    {
        WaitForSingleObject(search_wake, INFINITE);
        for (;;)
        {
            EnterCriticalSection(&req_cs);
            Request *r = next_req; next_req = NULL;
            LeaveCriticalSection(&req_cs);
            if (!r) break;
            LARGE_INTEGER f, t0, t1; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
            Result *res = xcalloc(1, sizeof(Result));
            res->id = r->id; res->keep = r->keep;
            AcquireSRWLockShared(&lock);
            res->gen = store->gen;
            uint8_t *only = NULL;
            if (r->scoped)
            {
                only = xcalloc((size_t)(store->nch ? store->nch : 1), 1);
                for (int k = 0; k < r->nscope; k++) { int c = store_find_channel(store, r->scope[k]); if (c >= 0) only[c] = 1; }
            }
            int n = 0;
            int *h = query_run(r->q, store, only, r->since, INT64_MAX, &n);
            res->partial = query_incomplete(r->q);
            int limit = query_limit(r->q);
            if (limit >= 0 && n > limit) n = limit;   // the newest
            if (r->sort != COL_TIME || !r->desc) results_sort(h, n, store, r->sort, r->desc);
            res->times = xmalloc((size_t)(n ? n : 1) * sizeof(int64_t));
            res->levels = xmalloc((size_t)(n ? n : 1));
            for (int i = 0; i < n; i++) { res->times[i] = store->time[h[i]]; res->levels[i] = store->level[h[i]]; }
            ReleaseSRWLockShared(&lock);
            res->hits = h; res->n = n;
            xfree(only);
            query_free(r->q); xfree(r->scope); xfree(r);
            QueryPerformanceCounter(&t1);
            res->ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
            if (!PostMessageW(hwnd, WM_APP_RESULTS, 0, (LPARAM)res)) { xfree(res->hits); xfree(res->times); xfree(res->levels); xfree(res); }
        }
    }
}

static wchar_t *search_text(void)
{
    int len = GetWindowTextLengthW(hsearch);
    wchar_t *t = xmalloc(((size_t)len + 1) * sizeof(wchar_t));
    GetWindowTextW(hsearch, t, len + 1);
    return t;
}

// Asks for a search. keep: the index changed under the same search (keep the selection and the view).
static void search_ex(bool keep)
{
    wchar_t *text = search_text();
    const Filter *f = S.filter >= 0 && S.filter < S.nfilters ? &S.filters[S.filter] : NULL;
    int nm = 0;
    Macro *m = settings_macros(&S, &nm);
    wchar_t err[300] = L"";   // not search_error itself: a search that builds must not wipe the message shown
    Query *q = query_build(text, S.options, f ? f->search : NULL, f ? f->opts : S.options, m, nm, err, 300);
    xfree(m); xfree(text);
    if (!q)
    {
        // a slower search still running for the old text must not come back and replace this message
        InterlockedIncrement(&search_id);
        EnterCriticalSection(&req_cs);
        if (next_req) { query_free(next_req->q); xfree(next_req->scope); xfree(next_req); next_req = NULL; InterlockedDecrement(&pending); }
        LeaveCriticalSection(&req_cs);
        wcscpy_s(search_error, 300, err);
        // the results stay; the status says what is wrong
        wchar_t found[32]; thousands(nhits, found, 32);
        // Enable regex: | and spaces still split the search; a pattern with them goes in quotes
        if (S.options.regex && !wcsncmp(search_error, L"Bad regex", 9) && wcslen(search_error) < 200)
            wcscat_s(search_error, 300, L"  (With Enable regex, | and spaces still split the search: quote the pattern, \"fail(ed|ure)\".)");
        status(L"%ls", search_error);
        status_bad = true;
        return;
    }
    Request *r = xcalloc(1, sizeof(Request));
    r->q = q; r->id = InterlockedIncrement(&search_id); r->keep = keep;
    r->scoped = scoped; r->nscope = nscope;
    r->scope = xmalloc((size_t)(nscope ? nscope : 1) * sizeof(wchar_t *));
    if (nscope) memcpy(r->scope, scope, (size_t)nscope * sizeof(wchar_t *));
    r->sort = S.sort; r->desc = S.sort_desc;
    r->since = S.when > 0 ? now_filetime() - WhenSpan[S.when] * 10000000LL : 0;
    InterlockedIncrement(&pending);
    EnterCriticalSection(&req_cs);
    if (next_req) { query_free(next_req->q); xfree(next_req->scope); xfree(next_req); InterlockedDecrement(&pending); }
    next_req = r;
    LeaveCriticalSection(&req_cs);
    SetEvent(search_wake);
}

static void search(void) { search_ex(false); }

static const wchar_t *log_name(int i) { return store_str(store, store->ch[store->channel[i]].name); }

static int nghits_shown(void);

// A one-off answer to a command, kept a few seconds in the status bar (live updates would hide it at once).
static void tell(const wchar_t *text)
{
    wcscpy_s(notice, 200, text);
    notice_until = GetTickCount64() + 6000;
    status(L"%ls", notice);
}

static void show_status(void)
{
    if (notice[0] && GetTickCount64() < notice_until) { status(L"%ls", notice); return; }   // in every view
    if (view_mode == 2) { status(L"Error codes: %d of %d.", nghits_shown(), err_count()); return; }   // the glossary's own count
    if (search_error[0] && view_mode == 0) { status(L"%ls", search_error); status_bad = true; return; }   // until the search is fixed
    if (search_partial && view_mode == 0)
    {
        wchar_t found[32]; thousands(nhits, found, 32);
        status(L"%ls events found, but the regular expression is too costly to try on every event: the search stopped early and its results are incomplete. Make it simpler (no repeat inside a repeat, such as (.*)*).", found);
        status_bad = true;
        return;
    }
    wchar_t total[32], found[32], logs[32];
    AcquireSRWLockShared(&lock);
    thousands(store_live(store), total, 32);
    int with = 0; for (int c = 0; c < store->nch; c++) with += store->ch[c].last_record > 0;
    ReleaseSRWLockShared(&lock);
    thousands(nhits, found, 32); thousands(with, logs, 32);
    wchar_t idx[200] = L"", rng[120] = L"";
    if (indexing) swprintf(idx, 200, L"  ·  indexing: %ld of %ld logs, %lld new events", collect.channels_done, collect.channels_total, (long long)collect.events_added);
    else if (denied_logs && !is_admin()) swprintf(idx, 200, L"  ·  live: %ld logs  ·  %ld log(s) need administrator rights (File > Restart as administrator)", live_logs, denied_logs);
    else if (live_logs) swprintf(idx, 200, L"  ·  live: %ld logs", live_logs);
    if (range_hi)
    {
        wchar_t a[32], b[32]; evt_format_time(range_lo, a, 32); evt_format_time(range_hi, b, 32);
        swprintf(rng, 120, L"  ·  time range %ls – %ls (Esc on the timeline clears it)", a, b);
    }
    const wchar_t *f = S.filter > 0 && S.filter < S.nfilters ? S.filters[S.filter].name : NULL;
    wchar_t fl[120] = L"";
    if (f) swprintf(fl, 120, L"  ·  filter: %ls", f);
    if (S.when > 0) { wcscat_s(fl, 120, L"  ·  "); wcscat_s(fl, 120, WhenNames[S.when]); }
    if (scoped)
    {
        // the log or folder chosen in the tree
        wchar_t name[100] = L"";
        TVITEMW it = { TVIF_TEXT }; it.hItem = TreeView_GetSelection(htree); it.pszText = name; it.cchTextMax = 100;
        if (it.hItem) TreeView_GetItem(htree, &it);
        if (name[0]) { wchar_t t[140]; swprintf(t, 140, L"  ·  in %ls", name); if (wcslen(fl) + wcslen(t) < 120) wcscat_s(fl, 120, t); }
    }
    status(nhits == 1 ? L"%ls event found in %.0f ms%ls%ls  ·  %ls events in %ls logs indexed%ls" : L"%ls events found in %.0f ms%ls%ls  ·  %ls events in %ls logs indexed%ls", found, search_ms, fl, rng, total, logs, idx);
}

static void prop_retitle(void);

// The events of the time range chosen (all of them when none).
static void apply_range(void)
{
    xfree(hits);
    hits = xmalloc((size_t)(nall ? nall : 1) * sizeof(int));
    nhits = 0;
    for (int i = 0; i < nall; i++) if (!range_hi || (all_t[i] >= range_lo && all_t[i] < range_hi)) hits[nhits++] = all[i];
    prop_retitle();
}

// ------------------------------------------------------------------ the selected event

static int selected_row(void) { return ListView_GetNextItem(hlist, -1, LVNI_SELECTED); }
static int selected_hit(void) { int i = selected_row(); return i >= 0 && i < nhits ? hits[i] : -1; }

static void select_row(int r)
{
    ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (r < 0) return;
    ListView_SetItemState(hlist, r, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(hlist, r, FALSE);
}

static void crlf(WBuf *b, const wchar_t *s)
{
    for (const wchar_t *c = s; *c; c++) { if (*c == '\n' && (c == s || c[-1] != '\r')) wb_addc(b, '\r'); wb_addc(b, *c); }
}

// General: a summary like Event Viewer's, then the message (or the event's data when the source has no message).
static wchar_t *event_text(int i)
{
    wchar_t when[32], head[1500];
    AcquireSRWLockShared(&lock);
    if (i >= store->n) { ReleaseSRWLockShared(&lock); return wdup(L""); }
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
    wchar_t name[300]; uint64_t record; bool saved;
    AcquireSRWLockShared(&lock);
    if (i >= store->n) { ReleaseSRWLockShared(&lock); return wdup(L""); }
    wcsncpy_s(name, 300, log_name(i), _TRUNCATE); record = store->record[i]; saved = store->ch[store->channel[i]].saved;
    ReleaseSRWLockShared(&lock);
    wchar_t *xml = saved ? wdup(L"") : evt_xml(name, record);
    WBuf b; wb_init(&b);   // one element a line
    if (!*xml) wb_add(&b, saved ? L"The XML of an event of a saved log is not kept." : L"The event is no longer in the log.");
    for (const wchar_t *c = xml; *c; c++) { if (*c == '<' && c != xml && c[-1] == '>') wb_add(&b, L"\r\n"); wb_addc(&b, *c); }
    xfree(xml);
    return b.s;
}

static void show_detail(void)
{
    int i = selected_hit();
    if (i < 0) { SetWindowTextW(hdetail, L""); return; }
    wchar_t *t = detail_tab == 1 ? event_xml(i) : event_text(i);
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

static Theme theme_now(void)
{
    Theme t = { font, dpi, dark, fg, bg, dim, edit_bg, accent, bg_brush, edit_brush };
    return t;
}

// Event Properties asks for row k (its last row ± 1). The results may have changed under it (the live index adds
// events at the top): the step is taken from where the event it shows is now.
static int prop_event = -1, prop_asked;   // the event shown, and the row the dialog asked for it (its own count)
static uint64_t prop_rec; static int prop_ch;   // the event by its log and record (a row of the index can move when it is tidied)

// Where the event shown is in the results now (-1: not in them). From the UI thread, without the lock held.
static int prop_row(void)
{
    if (prop_event < 0) return -1;
    int row = -1;
    AcquireSRWLockShared(&lock);
    for (int i = 0; i < nhits && row < 0; i++)
    {
        int e = hits[i];
        if (e < store->n && store->record[e] == prop_rec && store->channel[e] == prop_ch) { prop_event = e; row = i; }
    }
    ReleaseSRWLockShared(&lock);
    return row;
}

static bool get_event(int k, wchar_t **title, wchar_t **text, wchar_t **xml)
{
    int asked = k;
    if (prop_event >= 0)
    {
        int now = prop_row();
        if (now >= 0) k = now + (asked - prop_asked);
    }
    if (k < 0 || k >= nhits) return false;
    prop_event = hits[k]; prop_asked = asked;
    AcquireSRWLockShared(&lock);
    if (prop_event < store->n) { prop_rec = store->record[prop_event]; prop_ch = store->channel[prop_event]; }
    ReleaseSRWLockShared(&lock);
    select_row(k);
    wchar_t t[120]; swprintf(t, 120, L"Event Properties  (%d of %d)", k + 1, nhits);
    *title = wdup(t);
    dlg_event_nav(k > 0, k + 1 < nhits);
    *text = event_text(hits[k]);
    *xml = event_xml(hits[k]);
    return true;
}

// The results changed under an open Event Properties: its "k of N" follows the event it shows.
static void prop_retitle(void)
{
    if (prop_event < 0) return;
    int now = prop_row();
    wchar_t t[120];
    if (now >= 0) swprintf(t, 120, L"Event Properties  (%d of %d)", now + 1, nhits);
    else swprintf(t, 120, L"Event Properties  (not in the %d results now)", nhits);
    dlg_event_nav(now > 0, now >= 0 && now + 1 < nhits);
    if (!dlg_event_retitle(t)) prop_event = -1;   // closed: stop following
}

static void properties(void)
{
    int r = selected_row();
    if (r < 0) return;
    Theme t = theme_now();
    prop_event = -1;
    dlg_event(hwnd, &t, r, get_event);
}

// ------------------------------------------------------------------ back, forward, history

static void set_search(const wchar_t *text)
{
    navigating = true;
    SetWindowTextW(hsearch, text);
    SendMessageW(hsearch, EM_SETSEL, wcslen(text), wcslen(text));
    navigating = false;
    KillTimer(hwnd, TIMER_COMMIT);
    search();
}

// The search is kept for Back and in the history once it has stayed a moment (or on Enter).
static void commit_search(void)
{
    KillTimer(hwnd, TIMER_COMMIT);
    wchar_t *t = search_text();
    if (!t[0] || (navpos >= 0 && !wcscmp(nav[navpos], t))) { xfree(t); return; }
    for (int i = navpos + 1; i < nnav; i++) xfree(nav[i]);
    nnav = navpos + 1;
    nav = xrealloc(nav, ((size_t)nnav + 1) * sizeof(wchar_t *));
    nav[nnav++] = wdup(t);
    navpos = nnav - 1;
    around_view = false;
    if (S.history_enabled) { history_add(&hist, &nhist, t); history_save(hist, nhist); }
    xfree(t);
}

static void go(int delta)
{
    commit_search();
    int to = navpos + delta;
    if (delta < 0 && navpos >= 0)
    {   // a search not kept (emptied, or "Events around"): Back returns to the last one kept, not the one before it
        wchar_t *t = search_text();
        if (wcscmp(t, nav[navpos])) to = navpos;
        xfree(t);
    }
    if (around_view)
    {   // Back from "Events around this one": the search it was opened from, without its time range
        around_view = false;
        range_lo = range_hi = 0; timeline_set_range(0, 0);
        if (delta < 0) to = navpos;
        if (to < 0 || to >= nnav) { search(); return; }   // nothing to go back to: the range only is gone
    }
    if (to < 0 || to >= nnav) return;
    navpos = to;
    set_search(nav[navpos]);
}

// ------------------------------------------------------------------ theme

static bool system_dark(void)
{
    DWORD v = 1, size = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &size);
    return v == 0;
}

// Windows draws the menu bar light: in dark mode it is painted here (the undocumented "UAH" messages that
// Explorer-style apps use), and the drop-down menus are switched to dark through uxtheme. QuickSearchN's code.
#define WM_UAHDRAWMENU 0x0091
#define WM_UAHDRAWMENUITEM 0x0092
typedef struct { HMENU hmenu; HDC hdc; DWORD flags; } UAHMENU;
typedef struct { int position; union { struct { DWORD cx, cy; } bar[5]; struct { DWORD cx, cy; } popup[4]; } metrics; struct { DWORD cx[4]; DWORD update : 2; } popupmetrics; } UAHMENUITEM;
typedef struct { DRAWITEMSTRUCT dis; UAHMENU um; UAHMENUITEM umi; } UAHDRAWMENUITEM;

static void dark_menus(bool on)
{
    HMODULE ux = GetModuleHandleW(L"uxtheme.dll");
    if (!ux) return;
    typedef int (WINAPI *SetPreferredAppMode)(int mode);   // ordinal 135: 2 = force dark, 3 = force light
    typedef void (WINAPI *FlushMenuThemes)(void);          // ordinal 136
    SetPreferredAppMode set = (SetPreferredAppMode)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(135));
    FlushMenuThemes flush = (FlushMenuThemes)(void *)GetProcAddress(ux, MAKEINTRESOURCEA(136));
    if (set) set(on ? 2 : 3);
    if (flush) flush();
}

static bool draw_menu_bar(UINT msg, LPARAM l)
{
    if (!dark && !extra_theme) return false;
    if (msg == WM_UAHDRAWMENU)
    {
        UAHMENU *um = (UAHMENU *)l;
        MENUBARINFO mbi = { sizeof(mbi) };
        GetMenuBarInfo(hwnd, OBJID_MENU, 0, &mbi);
        RECT wr; GetWindowRect(hwnd, &wr);
        RECT r = mbi.rcBar;
        OffsetRect(&r, -wr.left, -wr.top);
        r.top -= 1;
        FillRect(um->hdc, &r, bg_brush);
        return true;
    }
    UAHDRAWMENUITEM *d = (UAHDRAWMENUITEM *)l;
    wchar_t text[64] = L"";
    MENUITEMINFOW mi = { sizeof(mi), MIIM_STRING };
    mi.dwTypeData = text; mi.cch = 63;
    GetMenuItemInfoW(d->um.hmenu, (UINT)d->umi.position, TRUE, &mi);
    UINT st = d->dis.itemState;
    bool hot = (st & (ODS_HOTLIGHT | ODS_SELECTED)) != 0;
    HBRUSH b = hot ? CreateSolidBrush(hot_bg) : NULL;
    FillRect(d->um.hdc, &d->dis.rcItem, hot ? b : bg_brush);
    if (b) DeleteObject(b);
    SetBkMode(d->um.hdc, TRANSPARENT);
    SetTextColor(d->um.hdc, (st & (ODS_INACTIVE | ODS_GRAYED | ODS_DISABLED)) ? dim : fg);
    DrawTextW(d->um.hdc, text, -1, &d->dis.rcItem, DT_CENTER | DT_SINGLELINE | DT_VCENTER | ((st & ODS_NOACCEL) ? DT_HIDEPREFIX : 0));
    return true;
}

static void paint_menu_line(void)
{
    if (!dark) return;
    RECT cr; GetClientRect(hwnd, &cr);
    MapWindowPoints(hwnd, NULL, (POINT *)&cr, 2);
    RECT wr; GetWindowRect(hwnd, &wr);
    OffsetRect(&cr, -wr.left, -wr.top);
    RECT line = cr; line.bottom = line.top; line.top--;
    HDC dc = GetWindowDC(hwnd);
    FillRect(dc, &line, bg_brush);
    ReleaseDC(hwnd, dc);
}

// The list's header text in the theme's color (the dark header theme alone draws it dim).
static LRESULT CALLBACK header_text(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data)
{
    (void)id; (void)data;
    if (msg == WM_NOTIFY && ((NMHDR *)l)->hwndFrom == ListView_GetHeader(h) && ((NMHDR *)l)->code == NM_CUSTOMDRAW && dark)
    {
        NMCUSTOMDRAW *cd = (NMCUSTOMDRAW *)l;
        if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) { SetTextColor(cd->hdc, fg); return CDRF_DODEFAULT; }
    }
    return DefSubclassProc(h, msg, w, l);
}

static void timeline_theme(void)
{
    TimelineStyle st = { font, dpi, S.chart, edit_bg, extra_theme ? surface_2 : dark ? RGB(GetRValue(edit_bg) + 10, GetGValue(edit_bg) + 10, GetBValue(edit_bg) + 10) : RGB(238, 241, 246),
                         fg, dim, line_color, accent };
    timeline_style(&st);
}

static void apply_theme(void)
{
    // themes: 0 follow Windows, 1 Light, 2 Dark, 3 Gray, 4 Black (light yellow text)
    dark = S.theme >= 2 || (S.theme == 0 && system_dark());
    fg = dark ? RGB(230, 230, 230) : GetSysColor(COLOR_WINDOWTEXT);
    bg = dark ? RGB(32, 32, 32) : GetSysColor(COLOR_BTNFACE);
    edit_bg = dark ? RGB(45, 45, 45) : GetSysColor(COLOR_WINDOW);
    dim = dark ? RGB(170, 170, 170) : RGB(90, 90, 90);
    hot_bg = RGB(62, 62, 62);
    line_color = dark ? RGB(70, 70, 70) : RGB(200, 200, 200);
    accent = dark ? RGB(80, 160, 245) : RGB(20, 93, 191);
    if (S.theme == 3) { bg = RGB(60, 60, 60); edit_bg = RGB(74, 74, 74); dim = RGB(180, 180, 180); hot_bg = RGB(90, 90, 90); line_color = RGB(95, 95, 95); }
    if (S.theme == 4)
    {
        fg = RGB(255, 242, 176); bg = RGB(0, 0, 0); edit_bg = RGB(22, 22, 22); dim = RGB(200, 186, 122);
        hot_bg = RGB(44, 44, 44); line_color = RGB(60, 60, 60); accent = RGB(255, 200, 60);
    }
    ThemeColors tc;
    extra_theme = theme_colors(S.theme, &tc);
    if (extra_theme)
    {
        dark = tc.dark; fg = tc.text; bg = tc.bg; edit_bg = tc.surface; dim = tc.muted; hot_bg = tc.hover;
        line_color = tc.border; accent = tc.accent; row_sel = tc.row_sel; row_sel_text = tc.row_sel_text; surface_2 = tc.surface_2;
    }
    if (bg_brush) DeleteObject(bg_brush);
    if (edit_brush) DeleteObject(edit_brush);
    bg_brush = CreateSolidBrush(bg); edit_brush = CreateSolidBrush(edit_bg);
    BOOL on = dark;
    DwmSetWindowAttribute(hwnd, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &on, sizeof(on));
    // Windows 11: the caption in the theme's own colours (Windows 10 ignores these: black or white only)
    COLORREF cap = extra_theme ? bg : 0xFFFFFFFF /* DWMWA_COLOR_DEFAULT */, capt = extra_theme ? fg : 0xFFFFFFFF;
    DwmSetWindowAttribute(hwnd, 35 /* DWMWA_CAPTION_COLOR */, &cap, sizeof(cap));
    DwmSetWindowAttribute(hwnd, 36 /* DWMWA_TEXT_COLOR */, &capt, sizeof(capt));
    // the title bar takes the new mode only when its frame is drawn again
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    // DWM repaints the caption only when it changes state: switch the active look away and back
    if (IsWindowVisible(hwnd))
    {
        BOOL act = GetForegroundWindow() == hwnd;
        SendMessageW(hwnd, WM_NCACTIVATE, !act, 0);
        SendMessageW(hwnd, WM_NCACTIVATE, act, 0);
        RedrawWindow(hwnd, NULL, NULL, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW);
    }
    const wchar_t *ex = dark ? L"DarkMode_Explorer" : L"Explorer";
    SetWindowTheme(hlist, ex, NULL);
    SetWindowTheme(ListView_GetHeader(hlist), dark ? L"DarkMode_ItemsView" : NULL, NULL);
    SetWindowTheme(htree, ex, NULL);
    SetWindowTheme(hsearch, dark ? L"DarkMode_CFD" : NULL, NULL);
    SetWindowTheme(hgsearch, dark ? L"DarkMode_CFD" : NULL, NULL);
    SetWindowTheme(hfilter, dark ? L"DarkMode_CFD" : NULL, NULL);
    SetWindowTheme(hwhen, dark ? L"DarkMode_CFD" : NULL, NULL);
    SetWindowTheme(hdetail, dark ? L"DarkMode_Explorer" : NULL, NULL);
    SetWindowTheme(hactions, dark ? L"DarkMode_Explorer" : NULL, NULL);
    ListView_SetBkColor(hlist, edit_bg); ListView_SetTextBkColor(hlist, edit_bg); ListView_SetTextColor(hlist, fg);
    SetWindowTheme(hclist, ex, NULL);
    SetWindowTheme(ListView_GetHeader(hclist), dark ? L"DarkMode_ItemsView" : NULL, NULL);
    SetWindowTheme(hcsum, dark ? L"DarkMode_Explorer" : NULL, NULL);
    SetWindowTheme(hcdetail, dark ? L"DarkMode_Explorer" : NULL, NULL);
    ListView_SetBkColor(hclist, edit_bg); ListView_SetTextBkColor(hclist, edit_bg); ListView_SetTextColor(hclist, fg);
    SetWindowTheme(hglist, ex, NULL);
    SetWindowTheme(ListView_GetHeader(hglist), dark ? L"DarkMode_ItemsView" : NULL, NULL);
    SetWindowTheme(hgdetail, dark ? L"DarkMode_Explorer" : NULL, NULL);
    ListView_SetBkColor(hglist, edit_bg); ListView_SetTextBkColor(hglist, edit_bg); ListView_SetTextColor(hglist, fg);
    TreeView_SetBkColor(htree, edit_bg); TreeView_SetTextColor(htree, fg); TreeView_SetLineColor(htree, line_color);
    timeline_theme();
    dark_menus(dark);
    DrawMenuBar(hwnd);
    RedrawWindow(hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}

// ------------------------------------------------------------------ the General / Details tabs

static LRESULT CALLBACK tabs_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    static const wchar_t *const Names[] = { L"General", L"Details" };
    switch (msg)
    {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, bg_brush);
        HGDIOBJ of = SelectObject(dc, font);
        SetBkMode(dc, TRANSPARENT);
        int x = 0;
        for (int k = 0; k < 2; k++)
        {
            SIZE sz; GetTextExtentPoint32W(dc, Names[k], (int)wcslen(Names[k]), &sz);
            RECT t = { x, 0, x + sz.cx + D(24), rc.bottom };
            if (k == detail_tab)
            {
                FillRect(dc, &t, edit_brush);
                RECT u = { t.left, t.bottom - D(2), t.right, t.bottom };
                HBRUSH a = CreateSolidBrush(accent); FillRect(dc, &u, a); DeleteObject(a);
            }
            SetTextColor(dc, k == detail_tab ? fg : dim);
            DrawTextW(dc, Names[k], -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            x = t.right + D(2);
        }
        SelectObject(dc, of);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    {
        HDC dc = GetDC(h);
        HGDIOBJ of = SelectObject(dc, font);
        SIZE sz; GetTextExtentPoint32W(dc, Names[0], (int)wcslen(Names[0]), &sz);
        SelectObject(dc, of); ReleaseDC(h, dc);
        int t = GET_X_LPARAM(lp) < sz.cx + D(24) ? 0 : 1;
        if (t != detail_tab) { detail_tab = t; InvalidateRect(h, NULL, FALSE); show_detail(); }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ------------------------------------------------------------------ Actions (Event Viewer's Actions pane)

static const struct { const wchar_t *text; int cmd; } Actions[] = {
    { L"Search", 0 }, { L"Find…", CMD_FIND }, { L"Filter Current Log…", CMD_ADVANCED }, { L"Search history…", CMD_HISTORY },
    { L"Search syntax", CMD_SYNTAX }, { L"Update the index", CMD_REFRESH },
    { L"Filters", 0 }, { L"Add to filters…", CMD_ADD_FILTER }, { L"Organize filters…", CMD_ORGANIZE_FILTERS },
    { L"Bookmarks", 0 }, { L"Add to bookmarks…", CMD_ADD_BOOKMARK }, { L"Organize bookmarks…", CMD_ORGANIZE_BOOKMARKS },
    { L"Log", 0 }, { L"Open Saved Log…", CMD_OPEN_SAVED }, { L"Save All Events As…", CMD_SAVE_LOG }, { L"Clear Log…", CMD_CLEAR_LOG },
    { L"Properties", CMD_LOG_PROPS },
    { L"Events found", 0 }, { L"Save as CSV…", CMD_EXPORT_CSV }, { L"Save as XML…", CMD_EXPORT_XML },
    { L"Event", 0 }, { L"Event Properties", CMD_PROPERTIES }, { L"Copy", CMD_COPY }, { L"Copy as XML", CMD_COPY_XML },
    { L"Filter by this source", CMD_FILTER_SOURCE }, { L"Filter by this event ID", CMD_FILTER_ID }, { L"Events around this one", CMD_AROUND },
    { L"Timeline", 0 }, { L"Clear the time range", CMD_CLEAR_RANGE }, { L"Show everything", CMD_RESET_ZOOM }, { L"Timeline report…", CMD_REPORT },
    { L"CrashForensics", 0 }, { L"Analyze this computer", CMD_CRASH }, { L"Analyze a dump file…", CMD_CRASH_DUMP }, { L"Analyze a folder…", CMD_CRASH_FOLDER },
    { L"Error codes", 0 }, { L"Glossary", CMD_VIEW_CODES }, { L"Look up this event's codes", CMD_CODE_LOOKUP },
    { L"QuickEventSearch", 0 }, { L"Settings…", CMD_SETTINGS }, { L"User guide", CMD_GUIDE }, { L"Restart as administrator", CMD_ADMIN }, { L"About", CMD_ABOUT },
};
#define NACTIONS ((int)(sizeof(Actions) / sizeof(Actions[0])))

static void draw_action(DRAWITEMSTRUCT *d)
{
    if (d->itemID >= (UINT)NACTIONS) return;
    bool head = Actions[d->itemID].cmd == 0, sel = (d->itemState & ODS_SELECTED) && !head;
    HBRUSH b = sel ? CreateSolidBrush(dark ? hot_bg : RGB(204, 228, 247)) : NULL;
    FillRect(d->hDC, &d->rcItem, sel ? b : edit_brush);
    if (b) DeleteObject(b);
    RECT r = d->rcItem; r.left += head ? D(6) : D(18);
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, head ? fg : (dark ? accent : RGB(0, 70, 160)));
    HGDIOBJ of = SelectObject(d->hDC, head ? bold_font : font);
    if (head && d->itemID) { RECT l = { d->rcItem.left + D(4), d->rcItem.top + D(1), d->rcItem.right - D(4), d->rcItem.top + D(2) }; HBRUSH lb = CreateSolidBrush(line_color); FillRect(d->hDC, &l, lb); DeleteObject(lb); }
    DrawTextW(d->hDC, Actions[d->itemID].text, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(d->hDC, of);
    if (sel && GetFocus() == d->hwndItem)
    {   // the keyboard is here: a frame round the action, visible in every theme
        RECT f = d->rcItem; InflateRect(&f, -D(1), -D(1));
        HBRUSH fb = CreateSolidBrush(dark ? accent : RGB(0, 90, 200)); FrameRect(d->hDC, &f, fb); DeleteObject(fb);
    }
}

// ------------------------------------------------------------------ columns and sorting

static int col_width(int c) { return D(S.widths[c] > 0 ? S.widths[c] : DefaultWidths[c]); }

static void read_widths(void)
{
    for (int k = 0; k < nshown; k++) { int w = ListView_GetColumnWidth(hlist, k); if (w > 0) S.widths[shown[k]] = U(w); }
}

static void sort_arrow(void)
{
    HWND hd = ListView_GetHeader(hlist);
    for (int k = 0; k < nshown; k++)
    {
        HDITEMW it = { HDI_FORMAT };
        Header_GetItem(hd, k, &it);
        it.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (shown[k] == S.sort) it.fmt |= S.sort_desc ? HDF_SORTDOWN : HDF_SORTUP;
        Header_SetItem(hd, k, &it);
    }
}

static void build_columns(void)
{
    if (nshown) read_widths();
    while (ListView_DeleteColumn(hlist, 0)) {}
    nshown = 0;
    for (int c = 0; c < COL_COUNT; c++) if (c < COL_FIXED || S.columns[c]) shown[nshown++] = c;
    for (int k = 0; k < nshown; k++)
    {
        int c = shown[k];
        LVCOLUMNW lc = { LVCF_TEXT | LVCF_WIDTH | LVCF_FMT };
        lc.pszText = (wchar_t *)column_label(c); lc.cx = col_width(c);
        lc.fmt = c == COL_ID || c == COL_PID || c == COL_RECORD ? LVCFMT_RIGHT : LVCFMT_LEFT;
        ListView_InsertColumn(hlist, k, &lc);
    }
    sort_arrow();
}

static void set_sort(int col, int dir)   // dir: 1 descending, 0 ascending, -1 toggle (or the column's natural order)
{
    if (col < 0 || col >= COL_COUNT) return;
    if (dir < 0) S.sort_desc = col == S.sort ? !S.sort_desc : (col == COL_TIME || col == COL_RECORD);
    else S.sort_desc = dir == 1;
    S.sort = col;
    sort_arrow();
    save_settings();
    search();
}

// ------------------------------------------------------------------ menus

static void item(HMENU m, UINT id, const wchar_t *text, bool checked) { AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), id, text); }

static void fill_filters(void)
{
    SendMessageW(hfilter, CB_RESETCONTENT, 0, 0);
    for (int i = 0; i < S.nfilters; i++) SendMessageW(hfilter, CB_ADDSTRING, 0, (LPARAM)S.filters[i].name);
    SendMessageW(hfilter, CB_SETCURSEL, (WPARAM)S.filter, 0);
}

static void build_menu(void)
{
    HMENU old = GetMenu(hwnd);
    HMENU bar = CreateMenu(), file = CreatePopupMenu(), edit = CreatePopupMenu(), view = CreatePopupMenu(), srch = CreatePopupMenu(),
          bm = CreatePopupMenu(), help = CreatePopupMenu(), colsm = CreatePopupMenu(), sortm = CreatePopupMenu(), whenm = CreatePopupMenu(),
          chartm = CreatePopupMenu();
    item(file, CMD_OPEN_SAVED, L"&Open Saved Log…", false);
    item(file, CMD_EXPORT_CSV, L"Save the events found as &CSV…", false);
    item(file, CMD_EXPORT_XML, L"Save the events found as &XML…", false);
    AppendMenuW(file, MF_SEPARATOR, 0, NULL);
    item(file, CMD_SETTINGS, L"&Settings…\tCtrl+P", false);
    item(file, CMD_REFRESH, L"&Update the index\tF5", false);
    item(file, CMD_REBUILD, L"&Rebuild the index", false);
    if (!is_admin()) item(file, CMD_ADMIN, L"Restart as &administrator", false);
    AppendMenuW(file, MF_SEPARATOR, 0, NULL);
    item(file, CMD_EXIT, L"E&xit", false);

    item(edit, CMD_PROPERTIES, L"Event &Properties\tEnter", false);
    item(edit, CMD_COPY, L"&Copy\tCtrl+C", false);
    item(edit, CMD_COPY_XML, L"Copy as &XML\tCtrl+Shift+C", false);
    AppendMenuW(edit, MF_SEPARATOR, 0, NULL);
    item(edit, CMD_FILTER_SOURCE, L"Filter by this &source", false);
    item(edit, CMD_FILTER_ID, L"Filter by this event &ID", false);
    item(edit, CMD_AROUND, L"Events &around this one", false);
    AppendMenuW(edit, MF_SEPARATOR, 0, NULL);
    item(edit, CMD_LOG_PROPS, L"&Log Properties", false);
    item(edit, CMD_SAVE_LOG, L"Save All Events in the Log &As…", false);
    item(edit, CMD_CLEAR_LOG, L"Clea&r Log…", false);

    for (int c = COL_FIXED; c < COL_COUNT; c++) item(colsm, CMD_COLUMN + c, column_label(c), S.columns[c]);
    AppendMenuW(view, MF_POPUP, (UINT_PTR)colsm, L"&Columns");
    for (int c = 0; c < COL_COUNT; c++)
    {
        wchar_t t[64];
        if (c < 9) swprintf(t, 64, L"%ls\tCtrl+%d", column_label(c), c + 1); else wcscpy(t, column_label(c));
        item(sortm, CMD_SORT + c, t, S.sort == c);
    }
    AppendMenuW(sortm, MF_SEPARATOR, 0, NULL);
    item(sortm, CMD_ASC, L"&Ascending", !S.sort_desc);
    item(sortm, CMD_DESC, L"&Descending", S.sort_desc);
    AppendMenuW(view, MF_POPUP, (UINT_PTR)sortm, L"&Sort by");
    static const wchar_t *const Charts[] = { L"&Bars", L"&Lines", L"&Area", L"&Heat map (day × hour)" };
    for (int k = 0; k < 4; k++) item(chartm, CMD_CHART + k, Charts[k], S.chart == k);
    AppendMenuW(chartm, MF_SEPARATOR, 0, NULL);
    item(chartm, CMD_RESET_ZOOM, L"&Show everything", false);
    item(chartm, CMD_ZOOM_RANGE, L"&Zoom to the time range", false);
    item(chartm, CMD_CLEAR_RANGE, L"&Clear the time range", false);
    AppendMenuW(chartm, MF_SEPARATOR, 0, NULL);
    item(chartm, CMD_REPORT, L"Timeline &report (PDF, CSV)…", false);
    AppendMenuW(view, MF_POPUP, (UINT_PTR)chartm, L"&Timeline");
    item(view, CMD_VIEW_EVENTS, L"&Events\tCtrl+Shift+E", view_mode == 0);
    item(view, CMD_VIEW_CRASH, L"&CrashForensics\tCtrl+Shift+K", view_mode == 1);
    item(view, CMD_VIEW_CODES, L"Error c&odes\tCtrl+Shift+G", view_mode == 2);
    AppendMenuW(view, MF_SEPARATOR, 0, NULL);
    item(view, CMD_TOGGLE_LEFT, L"Log &tree\tCtrl+Alt+Left", !S.hide_left);
    item(view, CMD_TOGGLE_RIGHT, L"&Actions pane\tCtrl+Alt+Right", !S.hide_right);
    AppendMenuW(view, MF_SEPARATOR, 0, NULL);
    // Theme: the app's five, then the extra themes, light and dark apart
    HMENU themem = CreatePopupMenu(), lightm = CreatePopupMenu(), darkm = CreatePopupMenu();
    static const wchar_t *const Themes[] = { L"&System theme", L"&Light", L"&Dark", L"&Gray", L"&Black" };
    for (int k = 0; k < 5; k++) item(themem, CMD_THEME + k, Themes[k], S.theme == k);
    for (int k = 5; k < theme_count(); k++) item(theme_is_dark(k) ? darkm : lightm, CMD_THEME + k, theme_name(k), S.theme == k);
    AppendMenuW(themem, MF_SEPARATOR, 0, NULL);
    AppendMenuW(themem, MF_POPUP, (UINT_PTR)lightm, L"More &light themes");
    AppendMenuW(themem, MF_POPUP, (UINT_PTR)darkm, L"More da&rk themes");
    AppendMenuW(view, MF_POPUP, (UINT_PTR)themem, L"T&heme");

    item(srch, CMD_FIND, L"&Find…\tCtrl+F", false);
    AppendMenuW(srch, MF_SEPARATOR, 0, NULL);
    item(srch, CMD_CASE, L"Match &case\tCtrl+I", S.options.match_case);
    item(srch, CMD_WW, L"Match &whole word\tCtrl+B", S.options.whole_word);
    item(srch, CMD_DIA, L"Match &diacritics\tCtrl+M", S.options.diacritics);
    item(srch, CMD_REGEX, L"Enable &regex\tCtrl+R", S.options.regex);
    AppendMenuW(srch, MF_SEPARATOR, 0, NULL);
    for (int k = 0; k < 6; k++) item(whenm, CMD_WHEN + k, WhenNames[k], S.when == k);
    AppendMenuW(srch, MF_POPUP, (UINT_PTR)whenm, L"&When");
    for (int i = 0; i < S.nfilters && i < 200; i++)
    {
        WBuf t; wb_init(&t);
        for (const wchar_t *c = S.filters[i].name; *c; c++) { if (*c == '&') wb_addc(&t, '&'); wb_addc(&t, *c); }
        item(srch, CMD_FILTER + i, t.s, S.filter == i);
        wb_free(&t);
    }
    if (S.nfilters > 200)
    {   // the menu holds 200: the others are in the filter list by the search box (they were left out unsaid)
        wchar_t more[120]; swprintf(more, 120, L"%d more filters: in the list by the search box", S.nfilters - 200);
        AppendMenuW(srch, MF_STRING | MF_GRAYED, 0, more);
    }
    AppendMenuW(srch, MF_SEPARATOR, 0, NULL);
    item(srch, CMD_ADVANCED, L"Filter Current &Log…\tCtrl+Shift+F", false);
    item(srch, CMD_ADD_FILTER, L"&Add to filters…", false);
    item(srch, CMD_ORGANIZE_FILTERS, L"&Organize filters…", false);
    AppendMenuW(srch, MF_SEPARATOR, 0, NULL);
    item(srch, CMD_HISTORY, L"Search &history…\tCtrl+H", false);
    item(srch, CMD_BACK, L"&Back\tAlt+Left", false);
    item(srch, CMD_FORWARD, L"&Forward\tAlt+Right", false);

    item(bm, CMD_ADD_BOOKMARK, L"&Add to bookmarks…\tCtrl+D", false);
    item(bm, CMD_ORGANIZE_BOOKMARKS, L"&Organize bookmarks…\tCtrl+Shift+B", false);
    if (S.nbookmarks > 0) AppendMenuW(bm, MF_SEPARATOR, 0, NULL);
    for (int i = 0; i < S.nbookmarks && i < 400; i++)
    {
        WBuf t; wb_init(&t);
        for (const wchar_t *c = S.bookmarks[i].name; *c; c++) { if (*c == '&') wb_addc(&t, '&'); wb_addc(&t, *c); }
        item(bm, CMD_BOOKMARK + i, t.s, false);
        wb_free(&t);
    }
    if (S.nbookmarks > 400)
    {   // the menu holds 400: the others open from Organize bookmarks
        wchar_t more[120]; swprintf(more, 120, L"%d more bookmarks: open them from Organize bookmarks", S.nbookmarks - 400);
        AppendMenuW(bm, MF_STRING | MF_GRAYED, 0, more);
    }

    item(help, CMD_GUIDE, L"&User guide (PDF)", false);
    item(help, CMD_SYNTAX, L"&Search syntax\tF1", false);
    item(help, CMD_ABOUT, L"&About QuickEventSearch", false);

    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)edit, L"&Edit");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)view, L"&View");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)srch, L"&Search");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)bm, L"&Bookmarks");
    HMENU tools = CreatePopupMenu();
    item(tools, CMD_CRASH, L"&CrashForensics: analyze this computer\tCtrl+Shift+A", false);
    item(tools, CMD_CRASH_DUMP, L"Analyze a &dump file…", false);
    item(tools, CMD_CRASH_FOLDER, L"Analyze a &folder of dumps…", false);
    item(tools, CMD_CRASH_PDF, L"Save the crash report as &PDF…", false);   // also on the strip (cut off in a narrow window)
    item(tools, CMD_CRASH_CSV, L"Save the crash report as &CSV…", false);
    AppendMenuW(tools, MF_SEPARATOR, 0, NULL);
    item(tools, CMD_VIEW_CODES, L"Error &codes glossary\tCtrl+Shift+G", false);
    item(tools, CMD_CODE_LOOKUP, L"&Look up the error codes of this event\tCtrl+Shift+L", false);
    AppendMenuW(tools, MF_SEPARATOR, 0, NULL);
    item(tools, CMD_REPORT, L"&Timeline report (PDF, CSV)…", false);
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)tools, L"&Tools");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, L"&Help");
    SetMenu(hwnd, bar);
    if (old) DestroyMenu(old);
}

static void update_menu(HMENU m)
{
    EnableMenuItem(m, CMD_BACK, MF_BYCOMMAND | (navpos > 0 ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, CMD_FORWARD, MF_BYCOMMAND | (navpos + 1 < nnav ? MF_ENABLED : MF_GRAYED));
    bool sel = view_mode == 0 && selected_hit() >= 0;   // the Events list's: hidden in the other views
    UINT e = MF_BYCOMMAND | (sel ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, CMD_PROPERTIES, e); EnableMenuItem(m, CMD_COPY, e); EnableMenuItem(m, CMD_COPY_XML, e);
    EnableMenuItem(m, CMD_FILTER_SOURCE, e); EnableMenuItem(m, CMD_FILTER_ID, e); EnableMenuItem(m, CMD_AROUND, e);
    UINT ev = MF_BYCOMMAND | (view_mode == 0 ? MF_ENABLED : MF_GRAYED);   // the events found: the Events list's
    EnableMenuItem(m, CMD_EXPORT_CSV, ev); EnableMenuItem(m, CMD_EXPORT_XML, ev); EnableMenuItem(m, CMD_REPORT, ev);   // the timeline's report too
    bool saved = false;
    const wchar_t *log = item_log(menu_item ? menu_item : TreeView_GetSelection(htree), &saved);
    UINT l = MF_BYCOMMAND | (log ? MF_ENABLED : MF_GRAYED), lc = MF_BYCOMMAND | (log && !saved ? MF_ENABLED : MF_GRAYED);
    EnableMenuItem(m, CMD_LOG_PROPS, l); EnableMenuItem(m, CMD_SAVE_LOG, lc); EnableMenuItem(m, CMD_CLEAR_LOG, lc);
    EnableMenuItem(m, CMD_REMOVE_SAVED, MF_BYCOMMAND | (log && saved ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, CMD_CLEAR_RANGE, MF_BYCOMMAND | (range_hi ? MF_ENABLED : MF_GRAYED));
    EnableMenuItem(m, CMD_ZOOM_RANGE, MF_BYCOMMAND | (range_hi ? MF_ENABLED : MF_GRAYED));
}

static HACCEL make_accelerators(void)
{
    ACCEL a[] = {
        { FCONTROL | FVIRTKEY, 'P', CMD_SETTINGS }, { FCONTROL | FVIRTKEY, VK_OEM_COMMA, CMD_SETTINGS2 },
        { FCONTROL | FSHIFT | FVIRTKEY, 'C', CMD_COPY_XML }, { FVIRTKEY, VK_F5, CMD_REFRESH }, { FCONTROL | FVIRTKEY, 'F', CMD_FIND },
        { FCONTROL | FVIRTKEY, 'I', CMD_CASE }, { FCONTROL | FVIRTKEY, 'B', CMD_WW },
        { FCONTROL | FVIRTKEY, 'M', CMD_DIA }, { FCONTROL | FVIRTKEY, 'R', CMD_REGEX },
        { FCONTROL | FSHIFT | FVIRTKEY, 'F', CMD_ADVANCED }, { FCONTROL | FSHIFT | FVIRTKEY, 'A', CMD_CRASH }, { FCONTROL | FSHIFT | FVIRTKEY, 'E', CMD_VIEW_EVENTS }, { FCONTROL | FSHIFT | FVIRTKEY, 'K', CMD_VIEW_CRASH }, { FCONTROL | FSHIFT | FVIRTKEY, 'G', CMD_VIEW_CODES }, { FCONTROL | FSHIFT | FVIRTKEY, 'L', CMD_CODE_LOOKUP }, { FCONTROL | FALT | FVIRTKEY, VK_LEFT, CMD_TOGGLE_LEFT }, { FCONTROL | FALT | FVIRTKEY, VK_RIGHT, CMD_TOGGLE_RIGHT }, { FCONTROL | FVIRTKEY, 'H', CMD_HISTORY },
        { FALT | FVIRTKEY, VK_LEFT, CMD_BACK }, { FALT | FVIRTKEY, VK_RIGHT, CMD_FORWARD },
        { FCONTROL | FVIRTKEY, 'D', CMD_ADD_BOOKMARK }, { FCONTROL | FSHIFT | FVIRTKEY, 'B', CMD_ORGANIZE_BOOKMARKS },
        { FVIRTKEY, VK_F1, CMD_SYNTAX },
        { FCONTROL | FVIRTKEY, '1', CMD_SORT + 0 }, { FCONTROL | FVIRTKEY, '2', CMD_SORT + 1 }, { FCONTROL | FVIRTKEY, '3', CMD_SORT + 2 },
        { FCONTROL | FVIRTKEY, '4', CMD_SORT + 3 }, { FCONTROL | FVIRTKEY, '5', CMD_SORT + 4 }, { FCONTROL | FVIRTKEY, '6', CMD_SORT + 5 },
        { FCONTROL | FVIRTKEY, '7', CMD_SORT + 6 }, { FCONTROL | FVIRTKEY, '8', CMD_SORT + 7 }, { FCONTROL | FVIRTKEY, '9', CMD_SORT + 8 },
    };
    return CreateAcceleratorTableW(a, (int)(sizeof(a) / sizeof(a[0])));
}

// ------------------------------------------------------------------ tray, hotkey, restart

static void tray_add(void)
{
    memset(&tray, 0, sizeof(tray));
    tray.cbSize = sizeof(tray);
    tray.hWnd = hwnd; tray.uID = 1;
    tray.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    tray.uCallbackMessage = WM_APP_TRAY;
    tray.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wcscpy(tray.szTip, L"QuickEventSearch");
    Shell_NotifyIconW(NIM_ADD, &tray);
}

static bool maximize_when_shown;   // started hidden while the window was saved maximized

static void show_window(void)
{
    if (maximize_when_shown) { maximize_when_shown = false; ShowWindow(hwnd, SW_SHOWMAXIMIZED); }
    else ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    HWND pop = GetLastActivePopup(hwnd);   // a dialog open: it comes forward with the keyboard (the window waits for it)
    if (pop && pop != hwnd && IsWindowVisible(pop) && IsWindowEnabled(pop)) { SetForegroundWindow(pop); return; }
    SetForegroundWindow(hwnd);
    SetFocus(hsearch);
}

static void hide_window(void) { ShowWindow(hwnd, SW_HIDE); }

static void register_hotkey(void)
{
    UnregisterHotKey(hwnd, HOTKEY_ID);
    if (S.hotkey_enabled && S.hotkey_vk && !RegisterHotKey(hwnd, HOTKEY_ID, S.hotkey_mods | MOD_NOREPEAT, S.hotkey_vk))
    {   // kept a few seconds: the search that follows (Settings OK, the start) rewrote the status bar at once
        wchar_t t[200]; swprintf(t, 200, L"The hotkey %ls is used by another program.", S.hotkey); tell(t);
    }
}

static void restart_as_admin(void)
{
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(NULL, exe, MAX_PATH);
    save_settings();
    if (instance_mutex) { CloseHandle(instance_mutex); instance_mutex = NULL; }   // the new copy must not find this one
    SHELLEXECUTEINFOW se = { sizeof(se) };
    se.lpVerb = L"runas"; se.lpFile = exe; se.nShow = SW_SHOWNORMAL; se.hwnd = hwnd;
    if (ShellExecuteExW(&se)) { note_exit(L"Restart as administrator: the new copy was started"); DestroyWindow(hwnd); return; }
    instance_mutex = CreateMutexW(NULL, TRUE, instance_name);
    status(L"Not restarted: %ls", GetLastError() == ERROR_CANCELLED ? L"cancelled." : L"Windows refused.");
}

// ------------------------------------------------------------------ commands

static void open_bookmark(int i)
{
    if (i < 0 || i >= S.nbookmarks) return;
    Bookmark *b = &S.bookmarks[i];
    if (b->filter && b->filter[0])
        for (int k = 0; k < S.nfilters; k++) if (!wcscmp(S.filters[k].name, b->filter)) { S.filter = k; SendMessageW(hfilter, CB_SETCURSEL, (WPARAM)k, 0); }
    if (b->sort >= 0 && b->sort < COL_COUNT) { S.sort = b->sort; S.sort_desc = b->desc; sort_arrow(); }
    if (b->search) set_search(b->search);   // a bookmark that did not keep the search leaves it as it is
    else search();                          // (its filter or sort still apply)
    commit_search();
    build_menu();
}

// ------------------------------------------------------------------ Event Viewer's actions (M4)

static bool file_dialog(bool save, const wchar_t *filter, const wchar_t *ext, const wchar_t *suggest, wchar_t *out)
{
    wcsncpy_s(out, MAX_PATH, suggest ? suggest : L"", _TRUNCATE);
    for (wchar_t *c = out; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '-';
    OPENFILENAMEW o = { sizeof(o) };
    o.hwndOwner = hwnd; o.lpstrFilter = filter; o.lpstrFile = out; o.nMaxFile = MAX_PATH; o.lpstrDefExt = ext;
    o.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    return save ? GetSaveFileNameW(&o) != FALSE : GetOpenFileNameW(&o) != FALSE;
}

// A save dialog of several file types: a name typed without an extension gets the type chosen (exts[k] for the
// k-th type), not always the first type's (CSV report wrote a PDF)
static bool save_dialog_typed(const wchar_t *filter, const wchar_t *const *exts, int nexts, const wchar_t *suggest, wchar_t *out, int *type)
{
    wcsncpy_s(out, MAX_PATH, suggest ? suggest : L"", _TRUNCATE);
    for (wchar_t *c = out; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '-';
    OPENFILENAMEW o = { sizeof(o) };
    o.hwndOwner = hwnd; o.lpstrFilter = filter; o.lpstrFile = out; o.nMaxFile = MAX_PATH; o.lpstrDefExt = NULL;
    o.Flags = OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_OVERWRITEPROMPT;
    if (!GetSaveFileNameW(&o)) return false;
    int k = o.nFilterIndex >= 1 && (int)o.nFilterIndex <= nexts ? (int)o.nFilterIndex - 1 : 0;
    const wchar_t *dot = wcsrchr(out, '.'), *slash = wcsrchr(out, '\\');
    for (int j = 0; dot && (!slash || dot > slash) && j < nexts; j++)
        if (!_wcsicmp(dot + 1, exts[j])) { *type = j; return true; }   // its own extension says which
    if (wcslen(out) + wcslen(exts[k]) + 2 > MAX_PATH) return false;
    wcscat_s(out, MAX_PATH, L"."); wcscat_s(out, MAX_PATH, exts[k]);
    *type = k;
    // the dialog asked about the name without its extension: ask about this one
    if (GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES)
    {
        wchar_t q[MAX_PATH + 80]; swprintf(q, MAX_PATH + 80, L"%ls already exists.\nDo you want to replace it?", out);
        if (MessageBoxW(hwnd, q, L"Confirm Save As", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return false;
    }
    return true;
}

static void quoted(WBuf *b, const wchar_t *s)
{
    wb_addc(b, '"');
    for (; *s; s++) { if (*s == '"') wb_addc(b, '"'); wb_addc(b, *s); }
    wb_addc(b, '"');
}

static void xml_text(WBuf *b, const wchar_t *s)
{
    for (; *s; s++)
        switch (*s)
        {
        case '<': wb_add(b, L"&lt;"); break;
        case '>': wb_add(b, L"&gt;"); break;
        case '&': wb_add(b, L"&amp;"); break;
        case '"': wb_add(b, L"&quot;"); break;
        default: if (*s >= 0x20 || *s == '\t' || *s == '\n' || *s == '\r') wb_addc(b, *s);   // XML 1.0 allows no other control characters
        }
}

static void xml_field(WBuf *b, const wchar_t *tag, const wchar_t *v)
{
    wb_add(b, L"    <"); wb_add(b, tag); wb_addc(b, '>'); xml_text(b, v); wb_add(b, L"</"); wb_add(b, tag); wb_add(b, L">\r\n");
}

bool write_utf8(const wchar_t *path, const wchar_t *text, wchar_t *err, int errcap)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    char *u = xmalloc((size_t)n + 3);
    u[0] = (char)0xEF; u[1] = (char)0xBB; u[2] = (char)0xBF;   // a BOM: Excel then reads UTF-8
    WideCharToMultiByte(CP_UTF8, 0, text, -1, u + 3, n, NULL, NULL);
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD w = 0;
    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, u, (DWORD)(n - 1 + 3), &w, NULL) && w == (DWORD)(n - 1 + 3);
    if (!ok) swprintf(err, errcap, L"Could not write %ls (error %lu).", path, GetLastError());
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    xfree(u);
    return ok;
}

// The events of the list (in its order) as CSV or XML.
static void export_results(bool xml)
{
    if (!nhits) { tell(L"No events to save."); return; }
    wchar_t path[MAX_PATH];
    if (!file_dialog(true, xml ? L"XML files (*.xml)\0*.xml\0All files\0*.*\0" : L"CSV files (*.csv)\0*.csv\0All files\0*.*\0",
                     xml ? L"xml" : L"csv", xml ? L"events.xml" : L"events.csv", path)) return;
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    WBuf b; wb_init(&b);
    if (xml) wb_add(&b, L"<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<Events>\r\n");
    else wb_add(&b, L"Level,Date and Time,Source,Event ID,Task Category,Log,User,Computer,Process ID,Record,Message,Data\r\n");
    AcquireSRWLockShared(&lock);
    for (int k = 0; k < nhits; k++)
    {
        int e = hits[k];
        if (e >= store->n) continue;
        wchar_t when[32], id[16], pid[16], rec[32];
        evt_format_time(store->time[e], when, 32);
        swprintf(id, 16, L"%u", store->id[e]); swprintf(pid, 16, L"%u", store->pid[e]); swprintf(rec, 32, L"%llu", (unsigned long long)store->record[e]);
        const wchar_t *f[12] = { evt_level_name(store->level[e]), when, store_str(store, store->provider[e]), id, store_str(store, store->task_name[e]),
                                 log_name(e), store_str(store, store->user[e]), store_str(store, store->computer[e]), pid, rec,
                                 store_str(store, store->message[e]), store_str(store, store->data[e]) };
        if (xml)
        {
            static const wchar_t *const Tags[12] = { L"Level", L"TimeCreated", L"Provider", L"EventID", L"Task", L"Channel", L"User", L"Computer",
                                                      L"ProcessID", L"EventRecordID", L"Message", L"Data" };
            wb_add(&b, L"  <Event>\r\n");
            for (int c = 0; c < 12; c++) xml_field(&b, Tags[c], f[c]);
            wb_add(&b, L"  </Event>\r\n");
        }
        else
        {
            for (int c = 0; c < 12; c++) { if (c) wb_addc(&b, ','); if (c == 3 || c == 8 || c == 9) wb_add(&b, f[c]); else quoted(&b, f[c]); }
            wb_add(&b, L"\r\n");
        }
    }
    ReleaseSRWLockShared(&lock);
    if (xml) wb_add(&b, L"</Events>\r\n");
    wchar_t err[400];
    if (write_utf8(path, b.s, err, 400)) { wchar_t n[32]; thousands(nhits, n, 32); status(L"%ls events saved in %ls", n, path); }
    else MessageBoxW(hwnd, err, L"QuickEventSearch", MB_ICONWARNING);
    wb_free(&b);
    SetCursor(old);
}

// The timeline report (report.c) of the events found, as PDF or CSV.
static void timeline_report(void)
{
    if (!nhits) { tell(range_hi ? L"No events in the time range: nothing to report on." : L"No events to report on."); return; }
    wchar_t path[MAX_PATH];
    static const wchar_t *const exts[] = { L"pdf", L"csv" };
    int type = 0;
    if (!save_dialog_typed(L"PDF report (*.pdf)\0*.pdf\0CSV report (*.csv)\0*.csv\0", exts, 2, L"timeline-report", path, &type)) return;
    bool pdf = type == 0;
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    wchar_t *text = search_text(), range[80] = L"(none)", err[400];
    if (range_hi) { wchar_t a[32], b[32]; evt_format_time(range_lo, a, 32); evt_format_time(range_hi, b, 32); swprintf(range, 80, L"%ls to %ls", a, b); }
    const wchar_t *filter = S.filter >= 0 && S.filter < S.nfilters ? S.filters[S.filter].name : L"Everything";
    AcquireSRWLockShared(&lock);
    ReportInfo ri = { store, hits, nhits, text, filter, WhenNames[S.when], range };
    bool ok = report_timeline(&ri, path, pdf, err, 400);
    ReleaseSRWLockShared(&lock);
    xfree(text);
    SetCursor(old);
    if (ok) status(L"The timeline report was saved in %ls", path);
    else MessageBoxW(hwnd, err, L"QuickEventSearch", MB_ICONWARNING);
}

static void filter_by(bool with_id)
{
    int e = selected_hit();
    if (e < 0) return;
    WBuf b; wb_init(&b);
    AcquireSRWLockShared(&lock);
    wb_add(&b, L"source:"); quoted(&b, store_str(store, store->provider[e]));
    if (with_id) { wchar_t t[24]; swprintf(t, 24, L" id:%u", store->id[e]); wb_add(&b, t); }
    ReleaseSRWLockShared(&lock);
    set_search(b.s);
    commit_search();
    wb_free(&b);
}

// Every event of every log logged within 5 minutes of this one, the event selected.
static void events_around(void)
{
    int e = selected_hit();
    if (e < 0) return;
    AcquireSRWLockShared(&lock);
    int64_t t = store->time[e];
    around_rec = store->record[e]; around_ch = store->channel[e]; around_view = true;
    for (int i = navpos + 1; i < nnav; i++) xfree(nav[i]);   // a new place: nothing to go Forward to
    nnav = navpos + 1;
    ReleaseSRWLockShared(&lock);
    range_lo = t - 5LL * 60 * 10000000; range_hi = t + 5LL * 60 * 10000000 + 1;
    timeline_set_range(range_lo, range_hi);
    if (S.when) { S.when = 0; SendMessageW(hwhen, CB_SETCURSEL, 0, 0); build_menu(); }
    S.filter = 0; SendMessageW(hfilter, CB_SETCURSEL, 0, 0);
    HTREEITEM root = TreeView_GetRoot(htree);
    if (root && TreeView_GetSelection(htree) != root) TreeView_SelectItem(htree, root);   // every log (it searches)
    set_search(L"");
}

static void log_properties(void)
{
    bool saved;
    const wchar_t *log = item_log(menu_item ? menu_item : TreeView_GetSelection(htree), &saved);
    if (!log) { tell(L"Choose a log in the tree first."); return; }
    wchar_t *text;
    if (saved)
    {
        AcquireSRWLockShared(&lock);
        int c = store_find_channel(store, log), n = 0;
        for (int i = 0; c >= 0 && i < store->n; i++) n += !store->dead[i] && store->channel[i] == c;
        ReleaseSRWLockShared(&lock);
        wchar_t t[400]; swprintf(t, 400, L"Saved log:   %ls\nEvents:      %d\n\nIt was read into the index when it was opened.", log + 7, n);
        text = wdup(t);
    }
    else text = evt_log_properties(log);
    Theme th = theme_now();
    wchar_t title[300]; swprintf(title, 300, L"Log Properties - %ls", log);
    dlg_text(hwnd, &th, title, text);
    xfree(text);
}

// A file to write before it replaces path (a log is saved under it, then put in place): the old file is deleted only
// once the new one is whole (a save that failed, Security without rights, had deleted it already).
static void temp_beside(const wchar_t *path, wchar_t *tmp)
{
    swprintf(tmp, MAX_PATH + 32, L"%ls.%lu.saving.evtx", path, GetCurrentProcessId());
}
static bool put_in_place(const wchar_t *tmp, const wchar_t *path, wchar_t *err, int cap)
{
    if (MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) return true;
    swprintf(err, cap, L"The log was saved as %ls but could not replace %ls (error %lu).", tmp, path, GetLastError());
    return false;
}

static void save_log(void)
{
    bool saved;
    const wchar_t *log = item_log(menu_item ? menu_item : TreeView_GetSelection(htree), &saved);
    if (!log || saved) { tell(L"Choose a log of this computer in the tree first."); return; }
    wchar_t path[MAX_PATH], name[260];
    swprintf(name, 260, L"%ls.evtx", log);
    if (!file_dialog(true, L"Event files (*.evtx)\0*.evtx\0", L"evtx", name, path)) return;
    // EvtExportLog does not overwrite: to a name of its own, then in place of the old file
    wchar_t err[600], tmp[MAX_PATH + 32];
    temp_beside(path, tmp); DeleteFileW(tmp);
    bool ok = evt_export_log(log, NULL, tmp, err, 600);
    if (!ok) DeleteFileW(tmp);
    else ok = put_in_place(tmp, path, err, 600);
    if (ok) status(L"%ls saved in %ls", log, path);
    else MessageBoxW(hwnd, err, L"Save All Events As", MB_ICONWARNING);
}

static void clear_log(void)
{
    bool saved;
    const wchar_t *log = item_log(menu_item ? menu_item : TreeView_GetSelection(htree), &saved);
    if (!log || saved) { tell(L"Choose a log of this computer in the tree first."); return; }
    wchar_t q[400]; swprintf(q, 400, L"Do you want to save the contents of %ls before clearing it?\n\nYes: save and clear.  No: clear.  Cancel: nothing.", log);
    int r = MessageBoxW(hwnd, q, L"Clear Log", MB_YESNOCANCEL | MB_ICONWARNING | MB_DEFBUTTON3);
    if (r == IDCANCEL) return;
    wchar_t path[MAX_PATH] = L"", name[260];
    if (r == IDYES)
    {
        swprintf(name, 260, L"%ls.evtx", log);
        if (!file_dialog(true, L"Event files (*.evtx)\0*.evtx\0", L"evtx", name, path)) return;
    }
    // the copy is saved under a name of its own first: a failed clear leaves an old file of that name as it was
    wchar_t err[600], tmp[MAX_PATH + 32] = L"";
    if (path[0]) { temp_beside(path, tmp); DeleteFileW(tmp); }
    if (evt_clear_log(log, tmp[0] ? tmp : NULL, err, 600))
    {
        if (tmp[0] && !put_in_place(tmp, path, err, 600)) MessageBoxW(hwnd, err, L"Clear Log", MB_ICONWARNING);
        status(L"%ls was cleared.", log); SetEvent(wake_indexer);
    }
    else { if (tmp[0]) DeleteFileW(tmp); MessageBoxW(hwnd, err, L"Clear Log", MB_ICONWARNING); }
}

static void remove_saved(void)
{
    bool saved;
    const wchar_t *log = item_log(menu_item ? menu_item : TreeView_GetSelection(htree), &saved);
    if (!log || !saved) { status(L"Choose a saved log in the tree first."); return; }
    AcquireSRWLockExclusive(&lock);
    int c = store_find_channel(store, log);
    if (c >= 0) { store_remove_channel(store, c, UINT64_MAX); store->ch[c].saved = 0; }
    ReleaseSRWLockExclusive(&lock);
    status(L"%ls was removed from the index.", log + 7);
    fill_tree();
    save_index();
}

typedef struct { wchar_t path[MAX_PATH], name[300]; } OpenJob;

static DWORD WINAPI open_saved_thread(void *p)
{
    OpenJob *j = p;
    Collect c = { 0 };
    c.store = store; c.lock = &lock;
    wchar_t err[400];
    int64_t n = collect_file(&c, j->path, j->name, err, 400);
    if (n >= 0) save_index();
    PostMessageW(hwnd, WM_APP_SAVED, (WPARAM)n, (LPARAM)j);
    return 0;
}

static void open_saved(void)
{
    OpenJob *j = xcalloc(1, sizeof(OpenJob));
    if (!file_dialog(false, L"Event files (*.evtx)\0*.evtx\0All files\0*.*\0", L"evtx", NULL, j->path)) { xfree(j); return; }
    const wchar_t *base = wcsrchr(j->path, '\\');
    swprintf(j->name, 300, L"Saved: %ls", base ? base + 1 : j->path);
    status(L"Reading %ls…", j->path);
    HANDLE t = CreateThread(NULL, 0, open_saved_thread, j, 0, NULL);
    if (t) CloseHandle(t); else xfree(j);
}

// ------------------------------------------------------------------ the CrashForensics tab (crash.c)

static volatile LONG crash_running;
static CrashReport *crash_report;
static bool crash_from_computer;      // the report is of this computer (its events can be shown around a crash)

typedef struct { wchar_t *path; int flags; } CrashJob;

static DWORD WINAPI crash_thread(void *p)
{
    CrashJob *j = p;
    CrashReport *r = crash_analyze(store, &lock, j->path, j->flags);
    xfree(j->path); xfree(j);
    if (!PostMessageW(hwnd, WM_APP_CRASH, 0, (LPARAM)r)) crash_free(r);
    return 0;
}

static void set_view(int k);

static bool pick_folder(wchar_t *out)
{
    BROWSEINFOW bi = { 0 };
    bi.hwndOwner = hwnd; bi.lpszTitle = L"The folder with the crash dumps (subfolders too)";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&bi);
    if (!id) return false;
    bool ok = SHGetPathFromIDListW(id, out) != 0;
    CoTaskMemFree(id);
    return ok;
}

// mode 0: this computer, 1: a dump, 2: a folder of dumps
static void analyze_crashes(int mode)
{
    set_view(1);
    if (crash_running) { status(L"The crash analysis is running…"); return; }
    CrashJob *j = xcalloc(1, sizeof(CrashJob));
    wchar_t path[MAX_PATH];
    if (mode == 1)
    {
        if (!file_dialog(false, L"Crash dumps (*.dmp;*.mdmp;*.hdmp)\0*.dmp;*.mdmp;*.hdmp\0All files\0*.*\0", L"dmp", NULL, path)) { xfree(j); return; }
        j->path = wdup(path);
    }
    else if (mode == 2)
    {
        if (!pick_folder(path)) { xfree(j); return; }
        j->path = wdup(path); j->flags |= CRASH_FOLDER;
    }
    if (S.crash_symbols) j->flags |= CRASH_SYMBOLS;
    crash_from_computer = mode == 0;
    InterlockedExchange(&crash_running, 1);
    SetWindowTextW(hcsum, mode == 0 ? L"Analyzing this computer: the events, Windows Error Reporting's reports and the crash dumps…" : L"Analyzing the dumps…");
    ListView_DeleteAllItems(hclist); SetWindowTextW(hcdetail, L"");
    status(L"Analyzing crashes…");
    HANDLE t = CreateThread(NULL, 0, crash_thread, j, 0, NULL);
    if (t) CloseHandle(t); else { xfree(j->path); xfree(j); InterlockedExchange(&crash_running, 0); }
}

static void crash_save(bool pdf)
{
    if (!crash_report) { analyze_crashes(0); return; }   // nothing to save yet: the analysis of this computer first (the tab shows it)
    wchar_t path[MAX_PATH], err[400];
    if (!file_dialog(true, pdf ? L"PDF report (*.pdf)\0*.pdf\0" : L"CSV report (*.csv)\0*.csv\0", pdf ? L"pdf" : L"csv", pdf ? L"crash-report.pdf" : L"crash-report.csv", path)) return;
    if (report_crash(crash_report, path, pdf, err, 400)) status(L"The crash report was saved in %ls", path);
    else MessageBoxW(hwnd, err, L"QuickEventSearch", MB_ICONWARNING);
}

static void crash_symbols_toggle(void)
{
    if (S.crash_symbols) { S.crash_symbols = false; save_settings(); InvalidateRect(hwnd, NULL, FALSE); return; }
    if (!crash_symbols_available())
    {
        MessageBoxW(hwnd, L"Function names on the stacks need Debugging Tools for Windows (a part of the Windows SDK, free from Microsoft). "
                          L"Without them the stacks show modules and offsets, which is enough to name the module at fault.", L"Function names", MB_ICONINFORMATION);
        return;
    }
    if (MessageBoxW(hwnd, L"Function names come from Microsoft's public symbol server: the names and ids of the modules in the dumps are sent "
                          L"to Microsoft (nothing else; the dumps stay here). The symbols are kept in the data folder.\n\nTurn function names on?",
                    L"Function names", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    S.crash_symbols = true; save_settings(); InvalidateRect(hwnd, NULL, FALSE);
}

// The events of this computer within 10 minutes of a time: errors and warnings, oldest first.
// No names in the crash view: the computer's name (and DOMAIN\account after it) and the values of User =, Account
// Name:, ClientMachine = and the like become "…", in place.
static void mask_run(wchar_t *s, int at, int len)
{
    s[at] = 0x2026;
    memmove(s + at + 1, s + at + len, (wcslen(s + at + len) + 1) * sizeof(wchar_t));
}

static void mask_names(wchar_t *s)
{
    wchar_t pc[MAX_COMPUTERNAME_LENGTH + 1]; DWORD pn = MAX_COMPUTERNAME_LENGTH + 1;
    if (!GetComputerNameW(pc, &pn)) pn = 0;
    for (int i = 0; pn >= 2 && s[i]; i++)
        if (!_wcsnicmp(s + i, pc, pn) && (i == 0 || !iswalnum(s[i - 1])) && !iswalnum(s[i + pn]))
        {
            int len = (int)pn;
            if (s[i + len] == '\\') { len++; while (s[i + len] && !iswspace(s[i + len]) && s[i + len] != ';' && s[i + len] != ',' && s[i + len] != '"') len++; }
            mask_run(s, i, len);
        }
    // a profile folder, with any slashes (C:\Users\name, C:\\Users\\name, C:/Users/name): "Users\…"
    for (int i = 0; s[i]; i++)
        if ((s[i] == '\\' || s[i] == '/') && !_wcsnicmp(s + i + 1, L"Users", 5) && (s[i + 6] == '\\' || s[i + 6] == '/'))
        {
            int at = i + 6; while (s[at] == '\\' || s[at] == '/') at++;
            int len = 0; while (s[at + len] && s[at + len] != '\\' && s[at + len] != '/' && !iswspace(s[at + len]) && s[at + len] != '"' && s[at + len] != ';' && s[at + len] != ',') len++;
            if (len && !(len == 1 && s[at] == 0x2026)) mask_run(s, at, len);
        }
    // a SID of an account (S-1-5-21-a-b-c-rid): "S-1-5-21-…"
    for (int i = 0; s[i]; i++)
        if (!_wcsnicmp(s + i, L"S-1-5-21-", 9) && (i == 0 || !iswalnum(s[i - 1])))
        {
            int len = 0; while (iswdigit(s[i + 9 + len]) || s[i + 9 + len] == '-') len++;
            if (len) mask_run(s, i + 9, len);
        }
    static const wchar_t *const Keys[] = { L"User = ", L"User: ", L"ClientMachine = ", L"Computer = ", L"Account Name: ", L"Account Name:\t", L"UserName = ", L"User Name: " };
    for (int k = 0; k < (int)(sizeof(Keys) / sizeof(*Keys)); k++)
    {
        int kl = (int)wcslen(Keys[k]);
        for (int i = 0; s[i]; i++)
        {
            if (_wcsnicmp(s + i, Keys[k], kl)) continue;
            int at = i + kl, len = 0;
            while (s[at + len] && !iswspace(s[at + len]) && s[at + len] != ';' && s[at + len] != ',' && s[at + len] != '"') len++;
            if (len && !(len == 1 && s[at] == 0x2026)) mask_run(s, at, len);
        }
    }
}

static void events_near(int64_t t, WBuf *b)
{
    const int64_t W = 10LL * 60 * 10000000;
    int *pick = xmalloc(400 * sizeof(int)); int n = 0;
    AcquireSRWLockShared(&lock);
    for (int e = 0; e < store->n && n < 400; e++)
    {
        if (store->dead && store->dead[e]) continue;
        int64_t d = store->time[e] - t;
        if (d < -W || d > W) continue;
        int l = store->level[e];
        if (l < 1 || l > 3) continue;
        pick[n++] = e;
    }
    for (int i = 1; i < n; i++) { int v = pick[i], k = i; while (k > 0 && store->time[pick[k - 1]] > store->time[v]) { pick[k] = pick[k - 1]; k--; } pick[k] = v; }
    for (int i = 0; i < n && i < 120; i++)
    {
        int e = pick[i];
        wchar_t when[32], line[400]; evt_format_time(store->time[e], when, 32);
        const wchar_t *m = store_str(store, store->message[e]);
        int ml = 0; while (m[ml] && m[ml] != '\r' && m[ml] != '\n' && ml < 140) ml++;
        // the first line of the message, with no account name (C:\Users\<name>\… becomes C:\Users\…\…)
        wchar_t msg[160]; int k = 0;
        for (int j = 0; j < ml && k < 150; j++)
        {
            msg[k++] = m[j];
            if (j >= 6 && !_wcsnicmp(m + j - 6, L"\\Users\\", 7))
            {
                int e2 = j + 1; while (e2 < ml && m[e2] != '\\' && m[e2] != ' ' && m[e2] != '"') e2++;
                if (e2 > j + 1) { msg[k++] = 0x2026; j = e2 - 1; }
            }
        }
        msg[k] = 0;
        mask_names(msg);
        swprintf(line, 400, L"%ls  %-8ls %-36.36ls %5u  %ls\r\n", when + 11, evt_level_name(store->level[e]), store_str(store, store->provider[e]), store->id[e], msg);
        wb_add(b, line);
    }
    ReleaseSRWLockShared(&lock);
    if (!n) wb_add(b, L"(none in the index)\r\n");
    else if (n > 120) wb_add(b, L"…\r\n");
    xfree(pick);
}

static void show_crash(int i)
{
    if (!crash_report || i < 0 || i >= crash_report->n) { SetWindowTextW(hcdetail, L""); return; }
    const CrashFinding *x = &crash_report->f[i];
    WBuf b; wb_init(&b);
    wchar_t t[1600], a[32], z[32];
    evt_format_time(x->first, a, 32); evt_format_time(x->last, z, 32);
    swprintf(t, 1600, L"%ls\r\n%d time(s), %ls%ls%ls\r\n", x->title, x->count, a, x->count > 1 ? L" to " : L"", x->count > 1 ? z : L""); wb_add(&b, t);
    if (x->module[0])
    {
        swprintf(t, 1600, L"Module: %ls%ls%ls%ls%ls\r\n", x->module, x->version[0] ? L" " : L"", x->version, x->desc[0] ? L", " : L"", x->desc);
        wb_add(&b, t);
    }
    swprintf(t, 1600, L"\r\nWhat it means: %ls\r\n\r\nProbable cause (%ls confidence): %ls\r\n\r\nSeen in: %ls\r\n", x->meaning, crash_confidence(x->confidence), x->cause, x->evidence);
    wb_add(&b, t);
    crash_finding_extra(x, &b);
    if (crash_from_computer && x->last)
    {
        wchar_t w[32]; evt_format_time(x->last, w, 32);
        swprintf(t, 1600, L"\r\nErrors and warnings within 10 minutes of %ls (this computer's index):\r\n", w); wb_add(&b, t);
        events_near(x->last, &b);
    }
    SetWindowTextW(hcdetail, b.s);
    wb_free(&b);
}

static void show_crashes(CrashReport *r)
{
    InterlockedExchange(&crash_running, 0);
    crash_free(crash_report);
    crash_report = r;
    WBuf b; wb_init(&b);
    wb_add(&b, r->summary);
    wchar_t t[800];
    if (r->nsus)
    {
        wb_add(&b, L"\r\n\r\nSuspects: ");
        for (int i = 0; i < r->nsus && i < 6; i++)
        {
            swprintf(t, 800, L"%ls%d. %ls%ls%ls%ls (%d crash%ls, %ls)", i ? L";  " : L"", i + 1, r->sus[i].module, r->sus[i].desc[0] ? L", " : L"", r->sus[i].desc, L"",
                     r->sus[i].crashes, r->sus[i].crashes == 1 ? L"" : L"es", crash_confidence(r->sus[i].confidence));
            wb_add(&b, t);
        }
    }
    swprintf(t, 800, L"\r\n\r\nWhat was read: %ls Crash dumps found: %d.%ls\r\n", r->scope, r->dumps_found, r->symbols ? L" Function names: from Microsoft's symbol server." : L"");
    wb_add(&b, t);
    if (r->notes && r->notes[0]) wb_add(&b, r->notes);
    if (r->config && crash_from_computer) { wb_add(&b, L"\r\nCrash dump settings: "); wb_add(&b, r->config); }
    wchar_t *fixed = xmalloc(((size_t)b.len * 2 + 2) * sizeof(wchar_t)); int k = 0;   // the edit wants \r\n
    for (int i = 0; i < b.len; i++) { if (b.s[i] == '\n' && (i == 0 || b.s[i - 1] != '\r')) fixed[k++] = '\r'; fixed[k++] = b.s[i]; }
    fixed[k] = 0;
    SetWindowTextW(hcsum, fixed);
    xfree(fixed); wb_free(&b);
    ListView_DeleteAllItems(hclist);
    for (int i = 0; i < r->n; i++)
    {
        const CrashFinding *x = &r->f[i];
        wchar_t n[16], last[32]; swprintf(n, 16, L"%d", x->count); evt_format_time(x->last, last, 32);
        LVITEMW it = { LVIF_TEXT, i, 0 }; it.pszText = (wchar_t *)crash_kind_name(x->kind);
        ListView_InsertItem(hclist, &it);
        ListView_SetItemText(hclist, i, 1, (wchar_t *)x->title);
        ListView_SetItemText(hclist, i, 2, n);
        ListView_SetItemText(hclist, i, 3, last);
        ListView_SetItemText(hclist, i, 4, (wchar_t *)x->module);
        ListView_SetItemText(hclist, i, 5, (wchar_t *)crash_confidence(x->confidence));
    }
    if (r->n) ListView_SetItemState(hclist, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    show_crash(r->n ? 0 : -1);
    status(L"CrashForensics: %d finding(s).", r->n);
    InvalidateRect(hwnd, &strip_rect, FALSE);
}

// ------------------------------------------------------------------ the Error codes tab (errcodes.c)

static int nghits_shown(void) { return nghits; }

static int code_selected(void) { int k = ListView_GetNextItem(hglist, -1, LVNI_SELECTED); return k >= 0 && k < nghits ? ghits[k] : -1; }

static void show_code(void)
{
    int i = code_selected();
    if (i < 0) { SetWindowTextW(hgdetail, nghits ? L"" : L"No error code matches. Type a number (5, 0x80070005, -2147024891, C0000005) or words (access denied, ERROR_FILE_NOT_FOUND)."); return; }
    WBuf b; wb_init(&b);
    err_text(i, &b);
    wchar_t url[300]; err_doc_url(i, url, 300);
    wb_add(&b, L"\r\nMicrosoft's documentation: "); wb_add(&b, url); wb_add(&b, L"\r\n");
    SetWindowTextW(hgdetail, b.s);
    wb_free(&b);
}

static void glossary_search(void)
{
    wchar_t q[256]; GetWindowTextW(hgsearch, q, 256);
    if (!ghits) ghits = xmalloc((size_t)err_count() * sizeof(int));
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));   // the first search by words asks Windows for every text
    nghits = err_find(q, ghits, err_count());
    SetCursor(old);
    ListView_SetItemCountEx(hglist, nghits, 0);
    ListView_SetItemState(hglist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (nghits) { ListView_SetItemState(hglist, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(hglist, 0, FALSE); }
    InvalidateRect(hglist, NULL, FALSE);
    show_code();
    status(L"Error codes: %d of %d.", nghits, err_count());
}

static void code_text(NMLVDISPINFOW *d)
{
    int k = d->item.iItem;
    if (k < 0 || k >= nghits || !(d->item.mask & LVIF_TEXT)) return;
    const ErrCode *e = err_get(ghits[k]);
    static const wchar_t *const Short[ERR_KINDS] = { L"Win32", L"HRESULT", L"NTSTATUS", L"Bug check" };
    switch (d->item.iSubItem)
    {
    case 0: swprintf(d->item.pszText, d->item.cchTextMax, L"0x%08X", e->code); break;
    case 1: swprintf(d->item.pszText, d->item.cchTextMax, e->code < 0x80000000u ? L"%u" : L"%d", e->code); break;
    case 2: swprintf(d->item.pszText, d->item.cchTextMax, L"%hs", e->name); break;
    case 3: swprintf(d->item.pszText, d->item.cchTextMax, L"%ls", Short[e->kind]); break;
    case 4:
    {
        const wchar_t *t = err_desc(ghits[k]);
        int n = 0; while (t[n] && t[n] != '\r' && t[n] != '\n' && n < d->item.cchTextMax - 1) { d->item.pszText[n] = t[n]; n++; }
        d->item.pszText[n] = 0;
        break;
    }
    }
}

static void set_view(int k);

static void code_docs(void)
{
    int i = code_selected();
    if (i < 0) return;
    wchar_t url[300]; err_doc_url(i, url, 300);
    ShellExecuteW(hwnd, L"open", url, NULL, NULL, SW_SHOWNORMAL);
}

static void code_copy(void)
{
    int i = code_selected();
    if (i < 0) return;
    WBuf b; wb_init(&b); err_text(i, &b);
    wchar_t url[300]; err_doc_url(i, url, 300);   // as the pane shows it
    wb_add(&b, L"\r\nMicrosoft's documentation: "); wb_add(&b, url); wb_add(&b, L"\r\n");
    copy_text(b.s);
    wb_free(&b);
    status(L"Copied.");
}

// The error codes of the event or the crash shown, in the Error codes tab.
static void code_lookup(void)
{
    wchar_t q[300] = L"";
    if (view_mode == 1 && crash_report)
    {
        int k = ListView_GetNextItem(hclist, -1, LVNI_SELECTED);
        if (k >= 0 && k < crash_report->n)
        {
            const CrashFinding *x = &crash_report->f[k];
            if (x->code) swprintf(q, 300, L"0x%X", x->code);
            else { WBuf b; wb_init(&b); wb_add(&b, x->title); wb_add(&b, L" "); wb_add(&b, x->meaning); err_codes_in(b.s, q, 300); wb_free(&b); }
        }
    }
    else if (view_mode == 0)
    {
        int n = GetWindowTextLengthW(hdetail);
        wchar_t *t = xmalloc(((size_t)n + 1) * sizeof(wchar_t));
        GetWindowTextW(hdetail, t, n + 1);
        err_codes_in(t, q, 300);
        xfree(t);
    }
    else
    {   // in Error codes it did nothing and said nothing
        tell(L"That looks up the codes of an event (in Events) or of a finding (in CrashForensics).");
        return;
    }
    if (!q[0])
    {
        wcscpy_s(notice, 200, view_mode ? L"This finding has no error code." : L"No error code was found in this event.");
        notice_until = GetTickCount64() + 6000;
        status(L"%ls", notice);
        return;
    }
    set_view(2);
    SetWindowTextW(hgsearch, q);   // EN_CHANGE searches
}

static void build_menu(void);
static void layout(void);

static void set_view(int k)
{
    if (view_mode == k) return;
    view_mode = k;
    layout();
    build_menu();
    InvalidateRect(hwnd, NULL, TRUE);
    if (k == 1 && !crash_report && !crash_running) analyze_crashes(0);
    if (k == 2) { if (!ghits) glossary_search(); SetFocus(hgsearch); }
    if (k == 1) SetFocus(hclist);
    if (k == 0) { SetFocus(nhits && selected_row() >= 0 ? hlist : hsearch); show_status(); }
    if (k == 2 && ghits) show_status();
}

static void layout(void);

static void command(int id);
static void strip_more_menu(void);

// Why the program ended, one line in exit.log in the data folder (the time, the process, the reason; no event data):
// an end nobody asked for can be traced. The file is started again past 32 KB.
static void note_exit(const wchar_t *why)
{
    wchar_t path[MAX_PATH]; swprintf(path, MAX_PATH, L"%ls\\exit.log", data_dir());
    WIN32_FILE_ATTRIBUTE_DATA fa;
    bool big = GetFileAttributesExW(path, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 32768;
    FILE *f = _wfopen(path, big ? L"w, ccs=UTF-8" : L"a, ccs=UTF-8");
    if (!f) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fwprintf(f, L"%04d-%02d-%02d %02d:%02d:%02d  pid %lu  %ls  %ls\n", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond,
             GetCurrentProcessId(), QES_VERSION_SHORT, why);
    fclose(f);
}


static void command(int id)
{
    if (dlg_busy() && id != CMD_EXIT && id != CMD_SHOW && id != CMD_REFRESH) return;   // one dialog at a time
    Theme t = theme_now();
    // the actions on an event or on the events found act on the Events list: in CrashForensics or Error codes its
    // selection is hidden and unrelated to what is shown, so they do nothing there (Filter by this source filtered
    // by a hidden event)
    if (view_mode && (id == CMD_PROPERTIES || id == CMD_COPY || id == CMD_COPY_XML || id == CMD_FILTER_SOURCE || id == CMD_FILTER_ID ||
                      id == CMD_AROUND || id == CMD_EXPORT_CSV || id == CMD_EXPORT_XML || id == CMD_REPORT))
    {
        tell(L"That acts on an event of the Events list: open Events (Ctrl+Shift+E) and choose one.");   // kept a few seconds
        return;
    }
    // in Events with no event chosen, the Actions pane's event actions (the menus grey them) did nothing and said nothing
    if (view_mode == 0 && selected_hit() < 0 && (id == CMD_PROPERTIES || id == CMD_COPY || id == CMD_COPY_XML ||
                                                 id == CMD_FILTER_SOURCE || id == CMD_FILTER_ID || id == CMD_AROUND))
    {
        tell(L"Choose an event in the list first.");
        return;
    }
    switch (id)
    {
    case CMD_EXIT:
        // where Exit came from, so that an unexplained exit can be told apart from a click
        if (InSendMessageEx(NULL) & ISMEX_SEND) note_exit(L"Exit: command 1000 sent by another program or thread");
        else if (GetTickCount64() - menu_closed_at < 3000) note_exit(L"Exit: chosen in the menu or the tray menu");
        else note_exit(L"Exit: command 1000 posted, not from a menu (another program?)");
        DestroyWindow(hwnd); break;
    case CMD_SHOW: show_window(); break;
    case CMD_REFRESH: SetEvent(wake_indexer); status(L"Updating the index…"); break;
    case CMD_REBUILD:
        if (MessageBoxW(hwnd, L"Read every log again from the start? The index is searchable meanwhile.", L"Rebuild the index", MB_OKCANCEL | MB_ICONQUESTION) == IDOK)
        { InterlockedExchange(&rebuild_requested, 1); SetEvent(wake_indexer); }
        break;
    case CMD_ADMIN: restart_as_admin(); break;
    case CMD_FIND: SetFocus(hsearch); SendMessageW(hsearch, EM_SETSEL, 0, -1); break;
    case CMD_COPY: copy_selected(false); break;
    case CMD_COPY_XML: copy_selected(true); break;
    case CMD_PROPERTIES: properties(); break;
    case CMD_ABOUT:
    {
        AcquireSRWLockShared(&lock);
        int64_t n = store_live(store); int logs = 0; for (int c = 0; c < store->nch; c++) logs += store->ch[c].last_record > 0;
        ReleaseSRWLockShared(&lock);
        dlg_about(hwnd, &t, index_path, n, logs);
        break;
    }
    case CMD_SYNTAX: dlg_syntax(hwnd, &t); break;
    case CMD_CASE: case CMD_WW: case CMD_DIA: case CMD_REGEX:
        if (id == CMD_CASE) S.options.match_case = !S.options.match_case;
        else if (id == CMD_WW) S.options.whole_word = !S.options.whole_word;
        else if (id == CMD_DIA) S.options.diacritics = !S.options.diacritics;
        else S.options.regex = !S.options.regex;
        save_settings(); build_menu(); search();
        break;
    case CMD_SETTINGS: case CMD_SETTINGS2:
    {
        int action = 0, before = S.retention_days;
        if (dlg_settings(hwnd, &t, &S, index_path, &action))
        {
            InterlockedExchange(&retention_days, S.retention_days);
            // more days: an update reads only the events after the newest it has, so the older ones were never read
            // (365 days kept the 90 it had); the index is read again once for the days asked
            if (S.retention_days > before && action == 0)
            {
                action = 1;
                wchar_t m[160]; swprintf(m, 160, L"Reading the events of the last %d days: the index is built again.", S.retention_days);
                tell(m);
            }
            apply_theme(); build_columns(); build_menu(); register_hotkey(); search();
            if (action == 1) { InterlockedExchange(&rebuild_requested, 1); SetEvent(wake_indexer); }
            if (action == 2) restart_as_admin();
        }
        break;
    }
    case CMD_ADVANCED:
    {
        wchar_t *q = dlg_advanced(hwnd, &t, scope_log);
        if (q) { set_search(q); commit_search(); xfree(q); }
        break;
    }
    case CMD_HISTORY:
    {
        wchar_t *q = dlg_history(hwnd, &t, &S, &hist, &nhist);
        if (q) { set_search(q); commit_search(); xfree(q); }
        break;
    }
    case CMD_BACK: go(-1); break;
    case CMD_FORWARD: go(1); break;
    case CMD_ADD_FILTER: case CMD_ORGANIZE_FILTERS:
    {
        wchar_t *cur = id == CMD_ADD_FILTER ? search_text() : NULL;
        if (dlg_filters(hwnd, &t, &S, cur)) { fill_filters(); build_menu(); search(); }
        xfree(cur);
        break;
    }
    case CMD_ADD_BOOKMARK:
    {
        wchar_t *cur = search_text();
        if (dlg_add_bookmark(hwnd, &t, &S, cur)) build_menu();
        xfree(cur);
        break;
    }
    case CMD_ORGANIZE_BOOKMARKS:
    {
        int open = -1;
        if (dlg_bookmarks(hwnd, &t, &S, &open)) { build_menu(); open_bookmark(open); }
        break;
    }
    case CMD_ASC: set_sort(S.sort, 0); build_menu(); break;
    case CMD_DESC: set_sort(S.sort, 1); build_menu(); break;
    case CMD_CLEAR_RANGE:
        range_lo = range_hi = 0; timeline_set_range(0, 0);
        apply_range(); ListView_SetItemCountEx(hlist, nhits, 0); InvalidateRect(hlist, NULL, TRUE); show_status(); show_detail();
        break;
    case CMD_ZOOM_RANGE: timeline_zoom_to_range(); break;
    case CMD_FILTER_SOURCE: filter_by(false); break;
    case CMD_FILTER_ID: filter_by(true); break;
    case CMD_AROUND: events_around(); break;
    case CMD_LOG_PROPS: log_properties(); menu_item = NULL; break;
    case CMD_SAVE_LOG: save_log(); menu_item = NULL; break;
    case CMD_CLEAR_LOG: clear_log(); menu_item = NULL; break;
    case CMD_OPEN_SAVED: open_saved(); break;
    case CMD_REPORT: timeline_report(); break;
    case CMD_CRASH: analyze_crashes(0); break;
    case CMD_CRASH_FOLDER: analyze_crashes(2); break;
    case CMD_CRASH_SYMBOLS: crash_symbols_toggle(); break;
    case CMD_CRASH_PDF: crash_save(true); break;
    case CMD_CRASH_CSV: crash_save(false); break;
    case CMD_VIEW_EVENTS: set_view(0); break;
    case CMD_VIEW_CRASH: set_view(1); break;
    case CMD_VIEW_CODES: set_view(2); break;
    case CMD_CODE_DOCS: code_docs(); break;
    case CMD_CODE_COPY: code_copy(); break;
    case CMD_CODE_LOOKUP: code_lookup(); break;
    case CMD_STRIP_MORE: strip_more_menu(); break;
    case CMD_TOGGLE_LEFT: case CMD_TOGGLE_RIGHT:
        if (id == CMD_TOGGLE_LEFT) S.hide_left = !S.hide_left; else S.hide_right = !S.hide_right;
        {
            HWND f = GetFocus();
            layout(); build_menu(); save_settings();
            if (f && (!IsWindowVisible(f) || f == hwnd)) SetFocus(view_mode == 2 ? hglist : view_mode == 1 ? hclist : nhits ? hlist : hsearch);   // the pane hidden had the focus
        }
        break;
    case CMD_CRASH_DUMP: analyze_crashes(1); break;
    case CMD_GUIDE:
    {
        // installed beside the program by setup
        wchar_t f[MAX_PATH]; GetModuleFileNameW(NULL, f, MAX_PATH);
        wchar_t *slash = wcsrchr(f, '\\'); if (slash) slash[1] = 0;
        wcscat_s(f, MAX_PATH, L"QuickEventSearch-User-Guide.pdf");
        if (GetFileAttributesW(f) == INVALID_FILE_ATTRIBUTES || (INT_PTR)ShellExecuteW(hwnd, NULL, f, NULL, NULL, SW_SHOWNORMAL) <= 32)
            MessageBoxW(hwnd, L"The user guide is installed with QuickEventSearch's setup (QuickEventSearch-User-Guide.pdf beside the program).", L"User guide", MB_ICONINFORMATION);
        break;
    }
    case CMD_REMOVE_SAVED: remove_saved(); menu_item = NULL; break;
    case CMD_EXPORT_CSV: export_results(false); break;
    case CMD_EXPORT_XML: export_results(true); break;
    case CMD_RESET_ZOOM: timeline_reset_zoom(); break;
    default:
        if (id >= CMD_THEME && id < CMD_THEME + theme_count()) { S.theme = id - CMD_THEME; save_settings(); apply_theme(); build_menu(); }
        else if (id >= CMD_CHART && id < CMD_CHART + 4) { S.chart = id - CMD_CHART; save_settings(); timeline_theme(); build_menu(); }
        else if (id >= CMD_WHEN && id < CMD_WHEN + 6) { S.when = id - CMD_WHEN; SendMessageW(hwhen, CB_SETCURSEL, (WPARAM)S.when, 0); save_settings(); build_menu(); search(); }
        else if (id >= CMD_COLUMN && id < CMD_COLUMN + COL_COUNT) { int c = id - CMD_COLUMN; if (c >= COL_FIXED) { S.columns[c] = !S.columns[c]; build_columns(); save_settings(); build_menu(); InvalidateRect(hlist, NULL, TRUE); } }
        else if (id >= CMD_SORT && id < CMD_SORT + COL_COUNT) { set_sort(id - CMD_SORT, -1); build_menu(); }
        else if (id >= CMD_FILTER && id < CMD_FILTER + 200 && id - CMD_FILTER < S.nfilters) { S.filter = id - CMD_FILTER; fill_filters(); save_settings(); build_menu(); search(); }
        else if (id >= CMD_BOOKMARK && id < CMD_BOOKMARK + 400) open_bookmark(id - CMD_BOOKMARK);
    }
}

static void list_menu(POINT pt)
{
    HMENU m = CreatePopupMenu();
    item(m, CMD_PROPERTIES, L"Event &Properties\tEnter", false);
    item(m, CMD_COPY, L"&Copy\tCtrl+C", false);
    item(m, CMD_COPY_XML, L"Copy as &XML\tCtrl+Shift+C", false);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    item(m, CMD_FILTER_SOURCE, L"Filter by this &source", false);
    item(m, CMD_FILTER_ID, L"Filter by this event &ID", false);
    item(m, CMD_AROUND, L"Events &around this one (±5 minutes, every log)", false);
    item(m, CMD_CODE_LOOKUP, L"Look up its &error codes\tCtrl+Shift+L", false);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    item(m, CMD_EXPORT_CSV, L"Save the events found as &CSV…", false);
    item(m, CMD_EXPORT_XML, L"Save the events found as X&ML…", false);
    update_menu(m);
    SetMenuDefaultItem(m, CMD_PROPERTIES, FALSE);
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (id) command(id);
}

static void timeline_menu(POINT pt)
{
    HMENU m = CreatePopupMenu();
    static const wchar_t *const Charts[] = { L"&Bars", L"&Lines", L"&Area", L"&Heat map (day × hour)" };
    for (int k = 0; k < 4; k++) item(m, CMD_CHART + k, Charts[k], S.chart == k);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    item(m, CMD_RESET_ZOOM, L"&Show everything\tdouble-click the scroll bar", false);
    item(m, CMD_ZOOM_RANGE, L"&Zoom to the time range", false);
    item(m, CMD_CLEAR_RANGE, L"&Clear the time range\tEsc", false);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    item(m, CMD_REPORT, L"Timeline &report (PDF, CSV)…", false);
    update_menu(m);
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (id) command(id);
}

static void tree_menu(void)
{
    POINT pt; GetCursorPos(&pt);
    TVHITTESTINFO hi = { 0 }; hi.pt = pt; ScreenToClient(htree, &hi.pt);
    HTREEITEM it = TreeView_HitTest(htree, &hi);
    if (it) TreeView_SelectItem(htree, it);
    menu_item = it;
    HMENU m = CreatePopupMenu();
    item(m, CMD_OPEN_SAVED, L"&Open Saved Log…", false);
    item(m, CMD_REMOVE_SAVED, L"&Remove Saved Log", false);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    item(m, CMD_SAVE_LOG, L"&Save All Events As…", false);
    item(m, CMD_CLEAR_LOG, L"&Clear Log…", false);
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    item(m, CMD_LOG_PROPS, L"&Properties", false);
    update_menu(m);
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (id) command(id); else menu_item = NULL;
}

// ------------------------------------------------------------------ layout, with the bars between the panes

static void make_font(void)
{
    NONCLIENTMETRICSW m = { sizeof(m) };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0, (UINT)dpi);
    if (font) DeleteObject(font);
    if (bold_font) DeleteObject(bold_font);
    font = CreateFontIndirectW(&m.lfMessageFont);
    m.lfMessageFont.lfWeight = FW_BOLD;
    bold_font = CreateFontIndirectW(&m.lfMessageFont);
    m.lfMessageFont.lfWeight = FW_NORMAL;
    wcscpy_s(m.lfMessageFont.lfFaceName, LF_FACESIZE, L"Consolas");
    if (mono_font) DeleteObject(mono_font);
    mono_font = CreateFontIndirectW(&m.lfMessageFont);
    if (hcdetail) SendMessageW(hcdetail, WM_SETFONT, (WPARAM)mono_font, TRUE);
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(m), &m, 0, (UINT)dpi);
    m.lfMessageFont.lfHeight = m.lfMessageFont.lfHeight * 13 / 10;   // the search boxes: a larger font
    if (search_font) DeleteObject(search_font);
    search_font = CreateFontIndirectW(&m.lfMessageFont);
    HWND ctl[] = { hfilter, hwhen, htree, hlist, hdetail, hactions, hcsum, hclist, hglist, hgdetail };
    for (size_t i = 0; i < sizeof(ctl) / sizeof(ctl[0]); i++) if (ctl[i]) SendMessageW(ctl[i], WM_SETFONT, (WPARAM)font, TRUE);
    if (hsearch) SendMessageW(hsearch, WM_SETFONT, (WPARAM)search_font, TRUE);
    if (hgsearch) SendMessageW(hgsearch, WM_SETFONT, (WPARAM)search_font, TRUE);
    if (hactions) SendMessageW(hactions, LB_SETITEMHEIGHT, 0, D(22));
    timeline_theme();
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static RECT arrow_left, arrow_right;   // the arrows that hide and show the tree and the Actions pane
// the view strip under the search row: the two views, then (CrashForensics) its buttons
typedef struct { RECT r; int cmd; bool tab; } StripItem;
static StripItem strip[12]; static int nstrip;
static int strip_more[8], nstrip_more;   // the buttons that did not fit: in the » button's menu

static bool strip_short;   // the strip is narrow: the buttons' short labels

static const wchar_t *strip_label(int cmd)
{
    if (strip_short) switch (cmd)
    {
    case CMD_CRASH: return L"\u21BB Analyze";
    case CMD_CRASH_DUMP: return L"Dump\u2026";
    case CMD_CRASH_FOLDER: return L"Folder\u2026";
    case CMD_CRASH_SYMBOLS: return S.crash_symbols ? L"Names: on" : L"Names: off";
    case CMD_CRASH_PDF: return L"PDF\u2026";
    case CMD_CRASH_CSV: return L"CSV\u2026";
    }
    switch (cmd)
    {
    case CMD_STRIP_MORE: return L"\u00BB";
    case CMD_VIEW_EVENTS: return L"Events";
    case CMD_VIEW_CRASH: return L"CrashForensics";
    case CMD_VIEW_CODES: return L"Error codes";
    case CMD_CODE_DOCS: return strip_short ? L"Docs\u2026" : L"Microsoft documentation\u2026";
    case CMD_CODE_COPY: return L"Copy";
    case CMD_CODE_LOOKUP: return strip_short ? L"From the event" : L"Look up the event's codes";
    case CMD_CRASH: return L"\u21BB Analyze this computer";
    case CMD_CRASH_DUMP: return L"Dump file\u2026";
    case CMD_CRASH_FOLDER: return L"Folder of dumps\u2026";
    case CMD_CRASH_SYMBOLS: return S.crash_symbols ? L"Function names: on" : L"Function names: off";
    case CMD_CRASH_PDF: return L"Save as PDF\u2026";
    case CMD_CRASH_CSV: return L"Save as CSV\u2026";
    }
    return L"";
}

static void layout_strip(int x, int y, int w, int h)
{
    strip_rect = (RECT){ x, y, x + w, y + h };
    static const int Tabs[] = { CMD_VIEW_EVENTS, CMD_VIEW_CRASH, CMD_VIEW_CODES };
    static const int CrashButtons[] = { CMD_CRASH, CMD_CRASH_DUMP, CMD_CRASH_FOLDER, CMD_CRASH_SYMBOLS, CMD_CRASH_PDF, CMD_CRASH_CSV }, CodeButtons[] = { CMD_CODE_DOCS, CMD_CODE_COPY };
    const int *Buttons = view_mode == 1 ? CrashButtons : CodeButtons;
    int nbuttons = view_mode == 1 ? 6 : view_mode == 2 ? 2 : 0;
    HDC dc = GetDC(hwnd); HGDIOBJ of = SelectObject(dc, font);
    nstrip = 0;
    int at = x;
    strip_short = false;
    for (int k = 0; k < 3; k++)
    {
        SIZE sz; GetTextExtentPoint32W(dc, strip_label(Tabs[k]), (int)wcslen(strip_label(Tabs[k])), &sz);
        strip[nstrip++] = (StripItem){ { at, y, at + sz.cx + D(28), y + h }, Tabs[k], true };
        at += sz.cx + D(30);
    }
    if (nbuttons)
    {
        at += D(12);
        int need = 0;
        for (int k = 0; k < nbuttons; k++) { SIZE sz; GetTextExtentPoint32W(dc, strip_label(Buttons[k]), (int)wcslen(strip_label(Buttons[k])), &sz); need += sz.cx + D(22); }
        if (at + need > x + w) strip_short = true;
        // the short labels too wide still: as many as fit, then » with the rest in a menu
        int widths[8], all = 0;
        for (int k = 0; k < nbuttons; k++) { SIZE sz; GetTextExtentPoint32W(dc, strip_label(Buttons[k]), (int)wcslen(strip_label(Buttons[k])), &sz); widths[k] = sz.cx; all += sz.cx + D(22); }
        int room = x + w - at, fit = nbuttons, morew = D(34);
        if (all - D(4) > room)
        {
            fit = 0;
            for (int used = 0; fit < nbuttons && used + widths[fit] + D(18) <= room - morew; fit++) used += widths[fit] + D(22);
        }
        nstrip_more = 0;
        for (int k = 0; k < nbuttons; k++)
        {
            if (k >= fit) { strip_more[nstrip_more++] = Buttons[k]; continue; }
            strip[nstrip++] = (StripItem){ { at, y + D(2), at + widths[k] + D(18), y + h - D(2) }, Buttons[k], false };
            at += widths[k] + D(22);
        }
        if (nstrip_more) strip[nstrip++] = (StripItem){ { at, y + D(2), at + morew - D(4), y + h - D(2) }, CMD_STRIP_MORE, false };
    }
    SelectObject(dc, of); ReleaseDC(hwnd, dc);
}

static void paint_strip(HDC dc)
{
    HBRUSH lb = CreateSolidBrush(line_color), ab = CreateSolidBrush(accent);
    HGDIOBJ of = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    FillRect(dc, &strip_rect, bg_brush);
    RECT base = { strip_rect.left, strip_rect.bottom - 1, strip_rect.right, strip_rect.bottom };
    FillRect(dc, &base, lb);
    for (int i = 0; i < nstrip; i++)
    {
        StripItem *it = &strip[i];
        bool on = it->tab && it->cmd == (view_mode == 0 ? CMD_VIEW_EVENTS : view_mode == 1 ? CMD_VIEW_CRASH : CMD_VIEW_CODES);
        if (it->tab)
        {
            if (on)
            {
                FillRect(dc, &it->r, edit_brush);
                RECT u = { it->r.left, it->r.bottom - D(2), it->r.right, it->r.bottom }; FillRect(dc, &u, ab);
            }
            SelectObject(dc, on ? bold_font : font);
            SetTextColor(dc, on ? fg : dim);
        }
        else
        {
            bool busy = it->cmd == CMD_CRASH && crash_running;
            FrameRect(dc, &it->r, lb);
            SelectObject(dc, font);
            SetTextColor(dc, busy ? dim : (it->cmd == CMD_CRASH_SYMBOLS && S.crash_symbols) ? accent : fg);
        }
        RECT t = it->r;
        DrawTextW(dc, strip_label(it->cmd), -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    SelectObject(dc, of);
    DeleteObject(lb); DeleteObject(ab);
}

static void strip_more_menu(void)
{
    HMENU m = CreatePopupMenu();
    bool was = strip_short; strip_short = false;   // the full labels in the menu
    for (int i = 0; i < nstrip_more; i++) AppendMenuW(m, MF_STRING, (UINT_PTR)strip_more[i], strip_label(strip_more[i]));
    strip_short = was;
    RECT r = { 0 };
    for (int i = 0; i < nstrip; i++) if (strip[i].cmd == CMD_STRIP_MORE) r = strip[i].r;
    POINT pt = { r.left, r.bottom }; ClientToScreen(hwnd, &pt);
    int c = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (c) command(c);
}

static int strip_at(POINT p)
{
    for (int i = 0; i < nstrip; i++) if (PtInRect(&strip[i].r, p)) return strip[i].cmd;
    return 0;
}

// A search box: the frame r (drawn by the window), the edit inside it, its text centred in height.
static void place_search(HWND e, RECT r, RECT *frame)
{
    *frame = r;
    HDC dc = GetDC(e); HGDIOBJ of = SelectObject(dc, search_font);
    TEXTMETRICW tm; GetTextMetricsW(dc, &tm);
    SelectObject(dc, of); ReleaseDC(e, dc);
    int h = tm.tmHeight + D(2), pad = D(10);
    if (h > r.bottom - r.top - 2) h = r.bottom - r.top - 2;
    MoveWindow(e, r.left + pad, r.top + (r.bottom - r.top - h) / 2, r.right - r.left - 2 * pad, h, TRUE);
}

// A drop-down list as tall as the search row.
static void combo_height(HWND c, int h)
{
    RECT w; GetWindowRect(c, &w);
    int item = (int)SendMessageW(c, CB_GETITEMHEIGHT, (WPARAM)-1, 0);
    int extra = (w.bottom - w.top) - item;          // the borders
    if (extra > 0 && extra < h) SendMessageW(c, CB_SETITEMHEIGHT, (WPARAM)-1, h - extra);
}

static void layout(void)
{
    RECT rc; GetClientRect(hwnd, &rc);
    int sbh = D(24), W = rc.right, H = rc.bottom - sbh, g = D(5);
    status_rect = (RECT){ 0, H, W, rc.bottom };
    int left = clampi(D(S.left_w), D(120), W / 2), right = clampi(D(S.right_w), D(120), W / 3);
    if (W - left - right - 2 * g < D(560)) { left = D(120); right = D(120); }   // a narrow window: the panes give way
    if (S.hide_left) left = -g;     // hidden: the centre starts at the window's edge
    if (S.hide_right) right = -g;
    int cx = left + g, cw = W - left - right - 2 * g;
    int sh = D(34), fw = D(170), ww = D(120), aw = D(22);
    arrow_left = (RECT){ cx, g, cx + aw, g + sh };
    arrow_right = (RECT){ cx + cw - aw, g, cx + cw, g + sh };
    int sx = cx + aw + g, sw = cw - 2 * aw - 2 * g;   // the search row between the arrows
    {
        // the search box keeps at least 220 px: the filter and When shrink first (to 110 and 80)
        int over = D(220) - (sw - fw - ww - 2 * g);
        if (over > 0)
        {
            int f2 = fw - over * fw / (fw + ww), w2 = ww - over * ww / (fw + ww);
            fw = f2 < D(110) ? D(110) : f2; ww = w2 < D(80) ? D(80) : w2;
        }
    }
    place_search(hsearch, (RECT){ sx, g, sx + sw - fw - ww - 2 * g, g + sh }, &search_frame);
    MoveWindow(hfilter, sx + sw - fw - ww - g, g, fw, D(400), TRUE);
    MoveWindow(hwhen, sx + sw - ww, g, ww, D(400), TRUE);
    combo_height(hfilter, sh); combo_height(hwhen, sh);
    gsearch_frame = (RECT){ 0 };
    ShowWindow(htree, S.hide_left ? SW_HIDE : SW_SHOW);
    ShowWindow(hactions, S.hide_right ? SW_HIDE : SW_SHOW);
    if (!S.hide_left) MoveWindow(htree, 0, 0, left, H, TRUE);
    if (!S.hide_right) { MoveWindow(hactions, W - right, 0, right, H, TRUE); InvalidateRect(hactions, NULL, TRUE); }   // owner-drawn rows fit the width: repaint all, not only the new strip
    int y = g + sh + g;
    int vh = D(28);
    layout_strip(cx, y, cw, vh);
    y += vh + g;
    bool ev = view_mode == 0;
    HWND evs[] = { htimeline, hlist, htabs, hdetail }, crs[] = { hcsum, hclist, hcdetail }, gls[] = { hgsearch, hglist, hgdetail };
    for (int k = 0; k < 4; k++) ShowWindow(evs[k], ev ? SW_SHOW : SW_HIDE);
    for (int k = 0; k < 3; k++) ShowWindow(crs[k], view_mode == 1 ? SW_SHOW : SW_HIDE);
    for (int k = 0; k < 3; k++) ShowWindow(gls[k], view_mode == 2 ? SW_SHOW : SW_HIDE);
    if (view_mode == 2)
    {
        // Error codes: the search, the codes, the code's text
        place_search(hgsearch, (RECT){ cx, y, cx + cw, y + sh }, &gsearch_frame); y += sh + g;
        int all = H - y, lh2 = clampi(all * 11 / 20, D(100), all - D(100));
        MoveWindow(hglist, cx, y, cw, lh2, TRUE); y += lh2 + g;
        {
            int fixed = 0; for (int c = 0; c < 4; c++) fixed += ListView_GetColumnWidth(hglist, c);
            RECT lr; GetClientRect(hglist, &lr);
            int fw2 = lr.right - fixed - GetSystemMetricsForDpi(SM_CXVSCROLL, (UINT)dpi);
            ListView_SetColumnWidth(hglist, 4, fw2 < D(200) ? D(200) : fw2);
        }
        MoveWindow(hgdetail, cx, y, cw, H - y, TRUE);
        splits[SPLIT_TIMELINE] = splits[SPLIT_DETAIL] = (RECT){ 0 };
        splits[SPLIT_LEFT] = S.hide_left ? (RECT){ 0 } : (RECT){ left, 0, left + g, H };
        splits[SPLIT_RIGHT] = S.hide_right ? (RECT){ 0 } : (RECT){ W - right - g, 0, W - right, H };
        InvalidateRect(hwnd, NULL, TRUE);
        return;
    }
    if (!ev)
    {
        // CrashForensics: the summary, the findings, the finding's detail
        int all = H - y - g;
        int sh2 = clampi(all / 4, D(90), D(210)), lh2 = clampi(all * 3 / 10, D(90), all - sh2 - D(120));
        MoveWindow(hcsum, cx, y, cw, sh2, TRUE); y += sh2 + g;
        MoveWindow(hclist, cx, y, cw, lh2, TRUE); y += lh2 + g;
        {
            // the Finding column takes what the others leave
            int fixed = 0; for (int c = 0; c < 6; c++) if (c != 1) fixed += ListView_GetColumnWidth(hclist, c);
            RECT lr; GetClientRect(hclist, &lr);
            int fw2 = lr.right - fixed - GetSystemMetricsForDpi(SM_CXVSCROLL, (UINT)dpi);
            ListView_SetColumnWidth(hclist, 1, fw2 < D(160) ? D(160) : fw2);
        }
        MoveWindow(hcdetail, cx, y, cw, H - y, TRUE);
        splits[SPLIT_TIMELINE] = splits[SPLIT_DETAIL] = (RECT){ 0 };
        splits[SPLIT_LEFT] = S.hide_left ? (RECT){ 0 } : (RECT){ left, 0, left + g, H };
        splits[SPLIT_RIGHT] = S.hide_right ? (RECT){ 0 } : (RECT){ W - right - g, 0, W - right, H };
        InvalidateRect(hwnd, NULL, TRUE);
        return;
    }
    int rest = H - y;
    int tl = clampi(D(S.timeline_h), D(40), rest / 2);
    MoveWindow(htimeline, cx, y, cw, tl, TRUE);
    splits[SPLIT_TIMELINE] = (RECT){ cx, y + tl, cx + cw, y + tl + g };
    y += tl + g;
    int th = D(26), below = H - y - g - th;
    int dh = clampi(below * S.detail_pct / 100, D(60), below - D(80));
    int lh = below - dh;
    MoveWindow(hlist, cx, y, cw, lh, TRUE);
    splits[SPLIT_DETAIL] = (RECT){ cx, y + lh, cx + cw, y + lh + g };
    y += lh + g;
    MoveWindow(htabs, cx, y, cw, th, TRUE);
    MoveWindow(hdetail, cx, y + th, cw, H - y - th, TRUE);
    splits[SPLIT_LEFT] = S.hide_left ? (RECT){ 0 } : (RECT){ left, 0, left + g, H };
    splits[SPLIT_RIGHT] = S.hide_right ? (RECT){ 0 } : (RECT){ W - right - g, 0, W - right, H };
    InvalidateRect(hwnd, NULL, TRUE);
}

static int split_at(POINT p)
{
    for (int k = 0; k < SPLIT_COUNT; k++) if (PtInRect(&splits[k], p)) return k;
    return SPLIT_NONE;
}

static void drag_to(POINT p)
{
    RECT rc; GetClientRect(hwnd, &rc);
    switch (dragging)
    {
    case SPLIT_LEFT: S.left_w = U(clampi(p.x, D(120), rc.right / 2)); break;
    case SPLIT_RIGHT: S.right_w = U(clampi(rc.right - p.x, D(120), rc.right / 3)); break;
    case SPLIT_TIMELINE: { RECT t; GetWindowRect(htimeline, &t); MapWindowPoints(NULL, hwnd, (POINT *)&t, 2); S.timeline_h = U(clampi(p.y - t.top, D(40), D(600))); break; }
    case SPLIT_DETAIL:
    {
        RECT l, d; GetWindowRect(hlist, &l); GetWindowRect(hdetail, &d);
        MapWindowPoints(NULL, hwnd, (POINT *)&l, 2); MapWindowPoints(NULL, hwnd, (POINT *)&d, 2);
        int total = d.bottom - l.top;
        if (total > 0) S.detail_pct = clampi((d.bottom - p.y) * 100 / total, 10, 80);
        break;
    }
    }
    layout();
}

static HIMAGELIST level_icons(void)
{
    int s = GetSystemMetricsForDpi(SM_CXSMICON, (UINT)dpi);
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

// The rows of a list: the theme's text colour; an extra theme's selection colours (not the system's).
static LRESULT list_draw(HWND lv, NMLVCUSTOMDRAW *cd)
{
    if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
    if (cd->nmcd.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
    cd->clrText = fg;
    if (extra_theme && ListView_GetItemState(lv, (int)cd->nmcd.dwItemSpec, LVIS_SELECTED))
    {
        cd->clrText = row_sel_text; cd->clrTextBk = row_sel;
        cd->nmcd.uItemState &= ~(UINT)(CDIS_SELECTED | CDIS_FOCUS);
        return CDRF_NEWFONT;
    }
    return CDRF_DODEFAULT;
}

// A search box's hint while it is empty, in the theme's dim colour (the system's hint is a fixed gray that some
// themes hide).
// A read-only multi-line pane lets Tab and Enter go on to the window (it would keep every key).
static LRESULT CALLBACK pane_keys(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id; (void)ref;
    if (msg == WM_GETDLGCODE) return DefSubclassProc(h, msg, wp, lp) & ~(LRESULT)DLGC_WANTALLKEYS;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, pane_keys, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

static LRESULT CALLBACK cue_edit(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id;
    if (msg == WM_PAINT && GetWindowTextLengthW(h) == 0)
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, edit_brush);
        HGDIOBJ of = SelectObject(dc, search_font);
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, dim);
        DWORD m = (DWORD)SendMessageW(h, EM_GETMARGINS, 0, 0);
        rc.left += LOWORD(m) + 1;
        DrawTextW(dc, (const wchar_t *)ref, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, of);
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_NCDESTROY) { RemoveWindowSubclass(h, cue_edit, 0); return DefSubclassProc(h, msg, wp, lp); }
    LRESULT r = DefSubclassProc(h, msg, wp, lp);
    // the edit draws typing itself, without WM_PAINT: when it becomes empty (or the focus moves), the hint again
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS ||
        ((msg == WM_CHAR || msg == WM_KEYDOWN || msg == WM_SETTEXT || msg == WM_CUT || msg == WM_CLEAR || msg == WM_UNDO || msg == EM_REPLACESEL) && GetWindowTextLengthW(h) == 0))
        InvalidateRect(h, NULL, FALSE);
    return r;
}

static void create_children(void)
{
    hsearch = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 0, IDC_SEARCH);   // in a frame the window draws
    SetWindowSubclass(hsearch, cue_edit, 0, (DWORD_PTR)L"Search the events: words, id:4625, level:error, source:, log:, date:today, crash: …  (F1: syntax)");
    // drawn here, so that their text is centred in the taller search row
    hfilter = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL, 0, IDC_FILTER);
    hwhen = child(L"COMBOBOX", L"", WS_TABSTOP | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL, 0, IDC_WHEN);
    for (int k = 0; k < 6; k++) SendMessageW(hwhen, CB_ADDSTRING, 0, (LPARAM)WhenNames[k]);
    SendMessageW(hwhen, CB_SETCURSEL, (WPARAM)S.when, 0);
    htree = child(WC_TREEVIEWW, L"", WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS, WS_EX_CLIENTEDGE, IDC_TREE);
    htimeline = child(TIMELINE_CLASS, L"", WS_TABSTOP, WS_EX_CLIENTEDGE, IDC_TIMELINE);
    hlist = child(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_SINGLESEL, WS_EX_CLIENTEDGE, IDC_LIST);
    ListView_SetExtendedListViewStyle(hlist, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP);
    SetWindowSubclass(hlist, header_text, 0, 0);
    ListView_SetImageList(hlist, level_icons(), LVSIL_SMALL);
    htabs = child(TABS_CLASS, L"", 0, 0, IDC_TABS);
    hdetail = child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, WS_EX_CLIENTEDGE, IDC_DETAIL);
    hactions = child(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED | LBS_NOINTEGRALHEIGHT | LBS_WANTKEYBOARDINPUT, WS_EX_CLIENTEDGE, IDC_ACTIONS);
    // the CrashForensics tab (hidden until chosen)
    hcsum = child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY, WS_EX_CLIENTEDGE, IDC_CSUM);
    hclist = child(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_SHOWSELALWAYS | LVS_SINGLESEL, WS_EX_CLIENTEDGE, IDC_CLIST);
    ListView_SetExtendedListViewStyle(hclist, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SetWindowSubclass(hclist, header_text, 0, 0);
    {
        static const wchar_t *const Cols[] = { L"Kind", L"Finding", L"Times", L"Last", L"Module", L"Confidence" };
        static const int Widths[] = { 110, 330, 46, 125, 170, 80 };
        for (int c = 0; c < 6; c++) { LVCOLUMNW col = { LVCF_TEXT | LVCF_WIDTH | LVCF_FMT, c == 2 ? LVCFMT_RIGHT : LVCFMT_LEFT, D(Widths[c]) }; col.pszText = (wchar_t *)Cols[c]; ListView_InsertColumn(hclist, c, &col); }
    }
    hcdetail = child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY, WS_EX_CLIENTEDGE, IDC_CDETAIL);   // wraps
    ShowWindow(hcsum, SW_HIDE); ShowWindow(hclist, SW_HIDE); ShowWindow(hcdetail, SW_HIDE);
    // the Error codes tab
    hgsearch = child(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, 0, IDC_GSEARCH);
    SetWindowSubclass(hgsearch, cue_edit, 0, (DWORD_PTR)L"An error code (5, 0x80070005, -2147024891, C0000005, 0x124) or words (access denied, ERROR_FILE_NOT_FOUND)");
    hglist = child(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_SINGLESEL, WS_EX_CLIENTEDGE, IDC_GLIST);
    ListView_SetExtendedListViewStyle(hglist, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SetWindowSubclass(hglist, header_text, 0, 0);
    {
        static const wchar_t *const Cols[] = { L"Code", L"Decimal", L"Name", L"Kind", L"Description" };
        static const int Widths[] = { 95, 100, 300, 80, 400 };
        for (int c = 0; c < 5; c++) { LVCOLUMNW col = { LVCF_TEXT | LVCF_WIDTH | LVCF_FMT, c == 1 ? LVCFMT_RIGHT : LVCFMT_LEFT, D(Widths[c]) }; col.pszText = (wchar_t *)Cols[c]; ListView_InsertColumn(hglist, c, &col); }
    }
    hgdetail = child(L"EDIT", L"", WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY, WS_EX_CLIENTEDGE, IDC_GDETAIL);
    ShowWindow(hgsearch, SW_HIDE); ShowWindow(hglist, SW_HIDE); ShowWindow(hgdetail, SW_HIDE);
    { HWND panes[] = { hdetail, hcsum, hcdetail, hgdetail }; for (int i = 0; i < 4; i++) SetWindowSubclass(panes[i], pane_keys, 0, 0); }
    for (int i = 0; i < NACTIONS; i++)
        if (Actions[i].cmd != CMD_ADMIN || !is_admin()) SendMessageW(hactions, LB_ADDSTRING, 0, (LPARAM)i);
    make_font();
    fill_filters();
    build_columns();
}

// ------------------------------------------------------------------ the list

static void list_text(NMLVDISPINFOW *d)
{
    int k = d->item.iItem;
    if (k < 0 || k >= nhits) return;
    AcquireSRWLockShared(&lock);
    int e = hits[k];
    if (e >= store->n) { ReleaseSRWLockShared(&lock); return; }
    uint8_t l = store->level[e];
    if (d->item.mask & LVIF_IMAGE) d->item.iImage = l == 1 || l == 2 ? 0 : l == 3 ? 1 : 2;
    if ((d->item.mask & LVIF_TEXT) && d->item.iSubItem < nshown)
    {
        wchar_t *o = d->item.pszText; int cap = d->item.cchTextMax;
        switch (shown[d->item.iSubItem])
        {
        case COL_LEVEL: wcsncpy_s(o, cap, evt_level_name(l), _TRUNCATE); break;
        case COL_TIME: evt_format_time(store->time[e], o, cap); break;
        case COL_SOURCE: wcsncpy_s(o, cap, store_str(store, store->provider[e]), _TRUNCATE); break;
        case COL_ID: swprintf(o, cap, L"%u", store->id[e]); break;
        case COL_TASK: wcsncpy_s(o, cap, store_str(store, store->task_name[e]), _TRUNCATE); break;
        case COL_LOG: wcsncpy_s(o, cap, log_name(e), _TRUNCATE); break;
        case COL_USER: wcsncpy_s(o, cap, store_str(store, store->user[e]), _TRUNCATE); break;
        case COL_COMPUTER: wcsncpy_s(o, cap, store_str(store, store->computer[e]), _TRUNCATE); break;
        case COL_PID: swprintf(o, cap, L"%u", store->pid[e]); break;
        case COL_RECORD: swprintf(o, cap, L"%llu", (unsigned long long)store->record[e]); break;
        case COL_MESSAGE:
        {
            // the first line
            const wchar_t *m = store_str(store, store->message[e]);
            int n = 0; while (m[n] && m[n] != '\r' && m[n] != '\n' && n < cap - 1) n++;
            wcsncpy_s(o, cap, m, n);
            break;
        }
        }
    }
    ReleaseSRWLockShared(&lock);
}

static void take_results(Result *r)
{
    InterlockedDecrement(&pending);
    if (r->id != search_id) { xfree(r->hits); xfree(r->times); xfree(r->levels); xfree(r); return; }   // an older search
    // keep the selected event when it is still found
    uint64_t rec = 0; uint16_t ch = 0; bool had = false;
    int sel = selected_hit(), top = ListView_GetTopIndex(hlist);
    AcquireSRWLockShared(&lock);
    if (sel >= 0 && sel < store->n) { rec = store->record[sel]; ch = store->channel[sel]; had = true; }
    ReleaseSRWLockShared(&lock);
    xfree(all); xfree(all_t);
    all = r->hits; all_t = xmalloc((size_t)(r->n ? r->n : 1) * sizeof(int64_t)); nall = r->n;
    memcpy(all_t, r->times, (size_t)r->n * sizeof(int64_t));
    timeline_set_data(r->times, r->levels, r->n, r->keep);
    result_gen = r->gen; search_ms = r->ms; search_error[0] = 0;
    search_partial = r->partial;   // in red until a search's results are complete
    bool keep = r->keep;
    xfree(r);
    apply_range();
    ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(hlist, nhits, keep ? LVSICF_NOSCROLL : 0);
    if (had)
    {
        int found = -1;
        AcquireSRWLockShared(&lock);
        for (int i = 0; i < nhits && found < 0; i++) if (hits[i] < store->n && store->record[hits[i]] == rec && store->channel[hits[i]] == ch) found = i;
        ReleaseSRWLockShared(&lock);
        if (found >= 0)
        {
            ListView_SetItemState(hlist, found, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            if (!keep || top > 0) ListView_EnsureVisible(hlist, found, FALSE);
        }
    }
    if (!keep && nhits) ListView_EnsureVisible(hlist, 0, FALSE);
    if (around_ch >= 0)
    {
        AcquireSRWLockShared(&lock);
        int found = -1;
        for (int i = 0; i < nhits && found < 0; i++) if (hits[i] < store->n && store->record[hits[i]] == around_rec && store->channel[hits[i]] == around_ch) found = i;
        ReleaseSRWLockShared(&lock);
        around_ch = -1;
        if (found >= 0) { ListView_SetItemState(hlist, found, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); ListView_EnsureVisible(hlist, found, FALSE); }
        timeline_zoom_to_range();
    }
    InvalidateRect(hlist, NULL, TRUE);
    show_status();
    show_detail();
}

// The index changed (new events, or renumbered by a save): search again.
static void refresh_results(void)
{
    AcquireSRWLockShared(&lock);
    bool changed = store->gen != result_gen;
    ReleaseSRWLockShared(&lock);
    if (changed && !pending) search_ex(true);
    else show_status();
}

// The first event (in the list's order) logged in [lo, hi).
static void select_time(int64_t lo, int64_t hi)
{
    for (int i = 0; i < nhits; i++)
    {
        int64_t t = 0;
        AcquireSRWLockShared(&lock);
        if (hits[i] < store->n) t = store->time[hits[i]];
        ReleaseSRWLockShared(&lock);
        if (t >= lo && t < hi) { select_row(i); SetFocus(hlist); return; }
    }
}

// ------------------------------------------------------------------ the window

static LRESULT CALLBACK search_proc(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data)
{
    (void)id; (void)data;
    if (msg == WM_KEYDOWN)
    {
        int n = ListView_GetItemCount(hlist), r = selected_row();
        if (view_mode && (w == VK_DOWN || w == VK_NEXT))
        {   // in CrashForensics or Error codes the list below is that view's
            HWND lv = view_mode == 1 ? hclist : hglist;
            if (ListView_GetItemCount(lv)) { if (ListView_GetNextItem(lv, -1, LVNI_SELECTED) < 0) ListView_SetItemState(lv, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); SetFocus(lv); }
            return 0;
        }
        if (view_mode && w == VK_RETURN) set_view(0);   // the search box searches the events: show them
        switch (w)
        {
        case VK_DOWN: case VK_NEXT: if (n) { select_row(r < 0 ? 0 : r + 1 < n ? r + 1 : r); SetFocus(hlist); } return 0;
        case VK_RETURN: commit_search(); if (n) { select_row(r < 0 ? 0 : r); SetFocus(hlist); } return 0;
        }
    }
    if (msg == WM_CHAR && (w == '\r' || w == 27)) return 0;   // no beep
    return DefSubclassProc(h, msg, w, l);
}

static bool actions_key;   // the Actions pane's selection was last moved by a key (not a click): it must not run

// The Actions pane's selected item runs (a click, or Enter / Space on the item the arrow keys reached).
static void run_action(void)
{
    int i = (int)SendMessageW(hactions, LB_GETCURSEL, 0, 0);
    int a = i >= 0 ? (int)SendMessageW(hactions, LB_GETITEMDATA, (WPARAM)i, 0) : -1;
    SendMessageW(hactions, LB_SETCURSEL, (WPARAM)-1, 0);
    // run after the list has finished with the click or the key (a command that moves the focus keeps it)
    if (a >= 0 && a < NACTIONS && Actions[a].cmd) PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(Actions[a].cmd, 0), 0);
}

// The window's place, whether it is maximized, the column widths and every choice: saved on exit and when Windows ends
// the session.
static void save_window_state(HWND h)
{
    read_widths();
    WINDOWPLACEMENT wpl = { sizeof(wpl) };
    GetWindowPlacement(h, &wpl);
    RECT r = wpl.rcNormalPosition;
    S.win_x = r.left; S.win_y = r.top; S.win_w = r.right - r.left; S.win_h = r.bottom - r.top;
    S.maximized = wpl.showCmd == SW_SHOWMAXIMIZED || maximize_when_shown;   // never shown: keep what was saved
    save_settings();
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == taskbar_created && taskbar_created) { tray_add(); return 0; }
    switch (msg)
    {
    case WM_ACTIVATE:
        {   // the control that had the focus gets it back when the window is active again (Alt+Tab, a dialog closed)
            static HWND keep;
            if (LOWORD(wp) == WA_INACTIVE) { HWND f = GetFocus(); if (f && IsChild(h, f)) keep = f; }
            else if (!HIWORD(wp))
            {
                HWND f = keep && IsWindow(keep) && IsWindowVisible(keep) && IsWindowEnabled(keep) ? keep : view_mode == 2 ? hgsearch : view_mode == 1 ? hclist : nhits ? hlist : hsearch;
                PostMessageW(h, WM_APP_FOCUS, 0, (LPARAM)f);   // after the activation is done (a focus set during it may not stay)
            }
        }
        return DefWindowProcW(h, msg, wp, lp);
    case WM_APP_FOCUS:
        if (GetActiveWindow() == h && IsWindow((HWND)lp) && IsChild(h, (HWND)lp) && (!GetFocus() || GetFocus() == h)) SetFocus((HWND)lp);
        return 0;
    case WM_VKEYTOITEM:
        // the Actions pane: the arrow keys only move; Enter or Space runs the item reached (on purpose, never by passing over it)
        if ((HWND)lp == hactions && (LOWORD(wp) == VK_RETURN || LOWORD(wp) == VK_SPACE))
        { if (SendMessageW(hactions, LB_GETCURSEL, 0, 0) >= 0) run_action(); return -2; }
        if ((HWND)lp == hactions)
        {
            // an arrow, Home, End, Page: the selection moves over the actions (never onto a heading), nothing runs
            int k = LOWORD(wp), cur = (int)SendMessageW(hactions, LB_GETCURSEL, 0, 0), to = -1;
            int dir = k == VK_UP || k == VK_PRIOR || k == VK_END ? -1 : 1;
            if (k == VK_HOME) { cur = -1; dir = 1; }
            else if (k == VK_END) cur = NACTIONS;
            else if (k != VK_UP && k != VK_DOWN && k != VK_PRIOR && k != VK_NEXT) return -1;
            int steps = k == VK_PRIOR || k == VK_NEXT ? 5 : 1;
            for (int i = cur + dir; i >= 0 && i < NACTIONS; i += dir)
                if (Actions[i].cmd) { to = i; if (--steps == 0) break; }
            if (to >= 0) { actions_key = true; SendMessageW(hactions, LB_SETCURSEL, (WPARAM)to, 0); actions_key = false; }
            if (k == VK_HOME) SendMessageW(hactions, LB_SETTOPINDEX, 0, 0);   // the first heading in view too
            return -2;
        }
        return -1;
    case WM_CREATE:
        hwnd = h;
        dpi = (int)GetDpiForWindow(h);
        create_children();
        SetWindowSubclass(hsearch, search_proc, 0, 0);
        build_menu();
        apply_theme();
        { HANDLE t = CreateThread(NULL, 0, channels_thread, NULL, 0, NULL); if (t) CloseHandle(t); }
        SetTimer(h, TIMER_POLL, 700, NULL);
        if (settings_were_bad) tell(L"settings.json could not be read: the defaults are used, and the old file is kept as settings.bad.json.");
        return 0;
    case WM_UAHDRAWMENU: case WM_UAHDRAWMENUITEM:
        if (draw_menu_bar(msg, lp)) return 0;
        break;
    case WM_NCPAINT: case WM_NCACTIVATE: { LRESULT r = DefWindowProcW(h, msg, wp, lp); paint_menu_line(); return r; }
    case WM_INITMENUPOPUP: update_menu((HMENU)wp); return 0;
    case WM_SIZE: layout(); return 0;
    case WM_GETMINMAXINFO: ((MINMAXINFO *)lp)->ptMinTrackSize.x = D(800); ((MINMAXINFO *)lp)->ptMinTrackSize.y = D(500); return 0;
    case WM_DPICHANGED:
    {
        read_widths();
        dpi = HIWORD(wp);
        RECT *r = (RECT *)lp;
        make_font();
        ImageList_Destroy(ListView_SetImageList(hlist, level_icons(), LVSIL_SMALL));
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        build_columns();
        layout();
        return 0;
    }
    case WM_ERASEBKGND: { RECT rc; GetClientRect(h, &rc); FillRect((HDC)wp, &rc, bg_brush); return 1; }
    case WM_PAINT:
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        FillRect(dc, &status_rect, bg_brush);
        paint_strip(dc);
        {
            // the search boxes' frames: the box's colour, a line; the accent when it has the focus
            const RECT *fr[2] = { &search_frame, &gsearch_frame };
            HWND ed[2] = { hsearch, hgsearch };
            for (int k = 0; k < 2; k++)
            {
                if (fr[k]->right <= fr[k]->left) continue;
                FillRect(dc, fr[k], edit_brush);
                HBRUSH b = CreateSolidBrush(GetFocus() == ed[k] ? accent : line_color);
                FrameRect(dc, fr[k], b);
                DeleteObject(b);
            }
        }
        {
            // the arrows: ◀ hides the tree (▶ shows it again); ▶ hides the Actions pane (◀ shows it)
            HBRUSH lb2 = CreateSolidBrush(line_color);
            HGDIOBJ of2 = SelectObject(dc, font);
            SetBkMode(dc, TRANSPARENT); SetTextColor(dc, dim);
            const RECT *r[2] = { &arrow_left, &arrow_right };
            const wchar_t *glyph[2] = { S.hide_left ? L"\u25B6" : L"\u25C0", S.hide_right ? L"\u25C0" : L"\u25B6" };
            for (int k = 0; k < 2; k++)
            {
                FillRect(dc, r[k], bg_brush);
                FrameRect(dc, r[k], lb2);
                RECT t = *r[k];
                DrawTextW(dc, glyph[k], -1, &t, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
            SelectObject(dc, of2);
            DeleteObject(lb2);
        }
        RECT l = { status_rect.left, status_rect.top, status_rect.right, status_rect.top + 1 };
        HBRUSH lb = CreateSolidBrush(line_color); FillRect(dc, &l, lb); DeleteObject(lb);
        HGDIOBJ of = SelectObject(dc, font);
        // a search's error in red (lighter on dark themes, to stay readable)
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, status_bad ? (dark ? RGB(255, 110, 100) : RGB(200, 30, 30)) : dim);
        RECT t = status_rect; t.left += D(8); t.right -= D(8);
        DrawTextW(dc, status_text, -1, &t, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, of);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX: SetTextColor((HDC)wp, fg); SetBkColor((HDC)wp, edit_bg); return (LRESULT)edit_brush;
    case WM_CTLCOLORSTATIC:   // the event pane (read-only)
        SetTextColor((HDC)wp, fg); SetBkColor((HDC)wp, edit_bg); return (LRESULT)edit_brush;
    case WM_MEASUREITEM:
        if (wp == IDC_ACTIONS || wp == IDC_FILTER || wp == IDC_WHEN) { ((MEASUREITEMSTRUCT *)lp)->itemHeight = D(22); return TRUE; }
        break;
    case WM_DRAWITEM:
        if (wp == IDC_FILTER || wp == IDC_WHEN)
        {
            // the drop-downs: the text centred in height; in the open list the chosen row in the selection colours
            DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
            bool field = (d->itemState & ODS_COMBOBOXEDIT) != 0, sel = (d->itemState & ODS_SELECTED) && !field;
            COLORREF bk = sel ? (extra_theme ? row_sel : GetSysColor(COLOR_HIGHLIGHT)) : edit_bg;
            COLORREF tx = sel ? (extra_theme ? row_sel_text : GetSysColor(COLOR_HIGHLIGHTTEXT)) : fg;
            HBRUSH b = CreateSolidBrush(bk); FillRect(d->hDC, &d->rcItem, b); DeleteObject(b);
            if (d->itemID != (UINT)-1)
            {
                wchar_t t[200] = L"";
                if (SendMessageW(d->hwndItem, CB_GETLBTEXTLEN, d->itemID, 0) < 200) SendMessageW(d->hwndItem, CB_GETLBTEXT, d->itemID, (LPARAM)t);
                RECT r = d->rcItem; r.left += D(field ? 4 : 6); r.right -= D(2);
                HGDIOBJ of = SelectObject(d->hDC, font);
                SetBkMode(d->hDC, TRANSPARENT); SetTextColor(d->hDC, tx);
                DrawTextW(d->hDC, t, -1, &r, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                SelectObject(d->hDC, of);
            }
            if ((d->itemState & ODS_FOCUS) && !field) DrawFocusRect(d->hDC, &d->rcItem);
            return TRUE;
        }
        if (wp == IDC_ACTIONS)
        {
            DRAWITEMSTRUCT *d = (DRAWITEMSTRUCT *)lp;
            if (d->itemID != (UINT)-1) { DRAWITEMSTRUCT c = *d; c.itemID = (UINT)SendMessageW(hactions, LB_GETITEMDATA, d->itemID, 0); draw_action(&c); }
            return TRUE;
        }
        break;
    case WM_SETTINGCHANGE:
        if (lp && !wcscmp((const wchar_t *)lp, L"ImmersiveColorSet") && S.theme == 0) apply_theme();
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && (HWND)wp == h)
        {
            POINT p; GetCursorPos(&p); ScreenToClient(h, &p);
            if (PtInRect(&arrow_left, p) || PtInRect(&arrow_right, p) || strip_at(p)) { SetCursor(LoadCursorW(NULL, IDC_HAND)); return TRUE; }
            int s = dragging != SPLIT_NONE ? dragging : split_at(p);
            if (s != SPLIT_NONE) { SetCursor(LoadCursorW(NULL, s == SPLIT_LEFT || s == SPLIT_RIGHT ? IDC_SIZEWE : IDC_SIZENS)); return TRUE; }
        }
        break;
    case WM_LBUTTONDOWN:
    {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (PtInRect(&arrow_left, p)) { command(CMD_TOGGLE_LEFT); return 0; }
        if (PtInRect(&arrow_right, p)) { command(CMD_TOGGLE_RIGHT); return 0; }
        { int c = strip_at(p); if (c) { command(c); return 0; } }
        dragging = split_at(p);
        if (dragging != SPLIT_NONE) SetCapture(h);
        return 0;
    }
    case WM_MOUSEMOVE:
        if (dragging != SPLIT_NONE) { POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) }; drag_to(p); }
        return 0;
    case WM_LBUTTONUP:
        if (dragging != SPLIT_NONE) { dragging = SPLIT_NONE; ReleaseCapture(); save_settings(); }
        return 0;
    case WM_CAPTURECHANGED: dragging = SPLIT_NONE; return 0;
    case WM_TIMER:
        if (wp == TIMER_POLL) refresh_results();
        if (wp == TIMER_COMMIT) commit_search();
        return 0;
    case WM_HOTKEY: if (wp == HOTKEY_ID) show_window(); return 0;
    case WM_APP_TRAY:
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) show_window();
        else if (lp == WM_RBUTTONUP)
        {
            HMENU m = CreatePopupMenu();
            item(m, CMD_SHOW, L"&Show QuickEventSearch", false);
            item(m, CMD_REFRESH, L"&Update the index", false);
            AppendMenuW(m, MF_SEPARATOR, 0, NULL);
            item(m, CMD_EXIT, L"E&xit", false);
            SetMenuDefaultItem(m, CMD_SHOW, FALSE);
            POINT p; GetCursorPos(&p);
            SetForegroundWindow(h);
            int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, NULL);
            DestroyMenu(m);
            if (id) command(id);
        }
        return 0;
    case WM_APP_CHANNELS:
        channels = (Channel *)lp; nchannels = (int)wp;
        if (channels) fill_tree();
        return 0;
    case WM_APP_INDEX: refresh_results(); return 0;
    case WM_APP_RESULTS: take_results((Result *)lp); return 0;
    case WM_APP_CRASH: show_crashes((CrashReport *)lp); return 0;
    case WM_APP_SAVED:
    {
        OpenJob *j = (OpenJob *)lp;
        if ((int64_t)wp < 0) { wchar_t m[600]; swprintf(m, 600, L"Could not read %ls.", j->path); MessageBoxW(h, m, L"Open Saved Log", MB_ICONWARNING); }
        else
        {
            fill_tree();
            // choose it in the tree
            for (int k = 0; k < nsaved; k++)
                if (!wcscmp(saved_names[k], j->name))
                {
                    HTREEITEM root = TreeView_GetRoot(htree);
                    for (HTREEITEM c = TreeView_GetChild(htree, root); c; c = TreeView_GetNextSibling(htree, c))
                        for (HTREEITEM g = TreeView_GetChild(htree, c); g; g = TreeView_GetNextSibling(htree, g))
                        { TVITEMW it = { TVIF_PARAM, g }; TreeView_GetItem(htree, &it); if (it.lParam == -(k + 1)) TreeView_SelectItem(htree, g); }
                }
            status(L"%lld events read from %ls", (long long)(int64_t)wp, j->path);
        }
        xfree(j);
        return 0;
    }
    case WM_APP_SHOW: show_window(); return 0;
    case WM_APP_QUIT: note_exit(L"asked to close by setup (the exit event)"); DestroyWindow(h); return 0;
    case WM_ENDSESSION:   // log-off or shutdown: the process ends without WM_DESTROY, so the window's place and widths are saved here
        if (wp) { note_exit(L"Windows is ending the session"); save_window_state(h); }
        break;
    case WM_EXITMENULOOP: menu_closed_at = GetTickCount64(); break;
    case WM_COMMAND:
    {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == IDC_SEARCH && code == EN_CHANGE)
        {
            if (view_mode == 1 && GetFocus() == hsearch) set_view(0);   // typing a search: back to the events
            search();
            if (!navigating) SetTimer(h, TIMER_COMMIT, 1500, NULL);
            return 0;
        }
        if (id == IDC_GSEARCH && code == EN_CHANGE) { glossary_search(); return 0; }
        if ((id == IDC_SEARCH || id == IDC_GSEARCH) && (code == EN_SETFOCUS || code == EN_KILLFOCUS))
        {
            RECT r = id == IDC_SEARCH ? search_frame : gsearch_frame;   // the frame's colour follows the focus
            InvalidateRect(h, &r, FALSE);
            return 0;
        }
        if (id == IDC_FILTER && code == CBN_SELCHANGE)
        {
            int k = (int)SendMessageW(hfilter, CB_GETCURSEL, 0, 0);
            if (k >= 0 && k < S.nfilters) { S.filter = k; save_settings(); build_menu(); set_view(0); search(); }
            return 0;
        }
        if (id == IDC_WHEN && code == CBN_SELCHANGE)
        {
            int k = (int)SendMessageW(hwhen, CB_GETCURSEL, 0, 0);
            if (k >= 0 && k < 6) command(CMD_WHEN + k);
            return 0;
        }
        if (id == IDC_ACTIONS && code == LBN_SETFOCUS && SendMessageW(hactions, LB_GETCURSEL, 0, 0) < 0 && !(GetKeyState(VK_LBUTTON) & 0x8000))
        { for (int i = 0; i < NACTIONS; i++) if (Actions[i].cmd) { SendMessageW(hactions, LB_SETCURSEL, (WPARAM)i, 0); break; } return 0; }   // reached by Tab: the first action shows where the keys are
        if (id == IDC_ACTIONS && code == LBN_KILLFOCUS) { SendMessageW(hactions, LB_SETCURSEL, (WPARAM)-1, 0); return 0; }   // a click later always changes it
        if (id == IDC_ACTIONS && code == LBN_SELCHANGE && actions_key)
        {
            actions_key = false;
            // the keyboard moved the selection: nothing runs (Clear Log or Restart as administrator must not run
            // by being passed over with the arrow keys)
            return 0;
        }
        if (id == IDC_ACTIONS && code == LBN_SELCHANGE)
        {
            run_action();
            return 0;
        }
        if (id == IDCANCEL)   // Esc
        {
            if (GetTickCount64() - menu_closed_at < 400) return 0;   // the Esc that closed a menu: not also the search's
            if (GetWindowTextLengthW(hsearch)) { set_search(L""); SetFocus(hsearch); }
            else if (S.close_to_tray) hide_window();
            return 0;
        }
        if (id >= CMD_EXIT && id <= CMD_LAST && (lp == 0)) command(id);
        return 0;
    }
    case WM_NOTIFY:
    {
        NMHDR *n = (NMHDR *)lp;
        if (n->idFrom == IDC_TREE && n->code == TVN_SELCHANGEDW) { set_scope(((NMTREEVIEWW *)lp)->itemNew.hItem); search(); return 0; }
        if (n->idFrom == IDC_TREE && n->code == NM_RCLICK) { tree_menu(); return 1; }
        if (n->idFrom == IDC_TREE && n->code == NM_CUSTOMDRAW && (dark || extra_theme))
        {
            NMTVCUSTOMDRAW *cd = (NMTVCUSTOMDRAW *)lp;
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT && !(cd->nmcd.uItemState & CDIS_SELECTED)) { cd->clrText = fg; cd->clrTextBk = edit_bg; }
            return CDRF_DODEFAULT;
        }
        if (n->idFrom == IDC_LIST)
        {
            switch (n->code)
            {
            case LVN_GETDISPINFOW: list_text((NMLVDISPINFOW *)lp); return 0;
            case LVN_ITEMCHANGED: { NMLISTVIEW *v = (NMLISTVIEW *)lp; if ((v->uNewState ^ v->uOldState) & LVIS_SELECTED) show_detail(); return 0; }
            case LVN_COLUMNCLICK: { int k = ((NMLISTVIEW *)lp)->iSubItem; if (k >= 0 && k < nshown) { set_sort(shown[k], -1); build_menu(); } return 0; }
            case LVN_KEYDOWN:
                if (((NMLVKEYDOWN *)lp)->wVKey == 'C' && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_SHIFT) >= 0) copy_selected(false);
                return 0;
            case NM_RETURN: case NM_DBLCLK: properties(); return 0;
            case NM_RCLICK: { POINT p; GetCursorPos(&p); list_menu(p); return 0; }
            case NM_CUSTOMDRAW: return list_draw(hlist, (NMLVCUSTOMDRAW *)lp);
            }
        }
        if (n->idFrom == IDC_GLIST)
        {
            if (n->code == LVN_GETDISPINFOW) { code_text((NMLVDISPINFOW *)lp); return 0; }
            if (n->code == NM_CUSTOMDRAW) return list_draw(hglist, (NMLVCUSTOMDRAW *)lp);
            if (n->code == LVN_ITEMCHANGED) { NMLISTVIEW *v = (NMLISTVIEW *)lp; if ((v->uNewState & LVIS_SELECTED) && !(v->uOldState & LVIS_SELECTED)) show_code(); }
            if (n->code == NM_DBLCLK || n->code == NM_RETURN) code_docs();   // Enter as a double-click: Microsoft's page
            return 0;
        }
        if (n->idFrom == IDC_CLIST)
        {
            if (n->code == NM_CUSTOMDRAW) return list_draw(hclist, (NMLVCUSTOMDRAW *)lp);
            if (n->code == LVN_ITEMCHANGED) { NMLISTVIEW *v = (NMLISTVIEW *)lp; if ((v->uNewState & LVIS_SELECTED) && !(v->uOldState & LVIS_SELECTED)) show_crash(v->iItem); }
            return 0;
        }
        if (n->idFrom == IDC_TIMELINE)
        {
            TimelineNotify *t = (TimelineNotify *)lp;
            switch (n->code)
            {
            case TLN_CLICK: select_time(t->lo, t->hi); return 0;
            case TLN_RANGE:
                range_lo = t->lo; range_hi = t->hi;
                apply_range();
                ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_SetItemCountEx(hlist, nhits, 0);
                if (nhits) ListView_EnsureVisible(hlist, 0, FALSE);
                InvalidateRect(hlist, NULL, TRUE); show_status(); show_detail();
                return 0;
            case TLN_MENU: timeline_menu(t->pt); return 0;
            }
        }
        break;
    }
    case WM_CLOSE: if (S.close_to_tray) hide_window(); else { note_exit(L"the window was closed (WM_CLOSE, close to tray off)"); DestroyWindow(h); } return 0;   // Exit is also in the tray menu
    case WM_DESTROY:
        RemovePropW(h, INSTANCE_PROP);
    {
        save_window_state(h);
        Shell_NotifyIconW(NIM_DELETE, &tray);
        UnregisterHotKey(h, HOTKEY_ID);
        PostQuitMessage(0);
        return 0;
    }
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

// --self-test (setup runs it after installing): indexes the last week of the System log, searches it, saves the
// index and loads it back. Exit code 0 when it works; the problem is written to the standard output otherwise.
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
        int *h = qq ? query_run(qq, s, NULL, 0, INT64_MAX, &n) : NULL;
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
    // one instance per data folder: a second start shows the running one (QUICKEVENTSEARCH_HOME: another folder, another instance)
    // the folder as one name: full, long and without a final \ (home\ and home, a relative or 8.3 name: one folder)
    wchar_t dn[MAX_PATH * 2], ln[MAX_PATH * 2];
    if (!GetFullPathNameW(data_dir(), MAX_PATH * 2, dn, NULL)) wcscpy_s(dn, MAX_PATH * 2, data_dir());
    // \\?\C:\x and \\?\UNC\server\x are C:\x and \\server\x (a second copy on \\?\ ran beside the first)
    if (!wcsncmp(dn, L"\\\\?\\UNC\\", 8)) { wmemmove(dn + 2, dn + 8, wcslen(dn + 8) + 1); }
    else if (!wcsncmp(dn, L"\\\\?\\", 4) || !wcsncmp(dn, L"\\\\.\\", 4)) wmemmove(dn, dn + 4, wcslen(dn + 4) + 1);
    if (GetLongPathNameW(dn, ln, MAX_PATH * 2) && wcslen(ln) < MAX_PATH * 2) wcscpy_s(dn, MAX_PATH * 2, ln);
    for (size_t k = wcslen(dn); k > 3 && (dn[k - 1] == '\\' || dn[k - 1] == '/'); ) dn[--k] = 0;
    uint32_t hsh = 2166136261u;
    for (const wchar_t *c = dn; *c; c++) hsh = (hsh ^ (uint32_t)towlower(*c == '/' ? '\\' : *c)) * 16777619u;
    instance_tag = (uintptr_t)hsh | 1;   // never 0 (a window without the mark reads 0)
    wcscpy_s(instance_name, 80, L"Local\\QuickEventSearch.Instance");
    if (GetEnvironmentVariableW(L"QUICKEVENTSEARCH_HOME", NULL, 0)) swprintf(instance_name, 80, L"Local\\QuickEventSearch.Instance.%08x", hsh);
    instance_mutex = CreateMutexW(NULL, TRUE, instance_name);
    if (GetLastError() == ERROR_ALREADY_EXISTS)
    {
        // the window of the copy that uses this data folder (another folder's copy is left alone)
        HWND other = NULL;
        while ((other = FindWindowExW(NULL, other, CLASS_NAME, NULL)) != NULL)
            if ((uintptr_t)GetPropW(other, INSTANCE_PROP) == instance_tag) break;
        if (other) { AllowSetForegroundWindow(ASFW_ANY); PostMessageW(other, WM_APP_SHOW, 0, 0); }
        return 0;
    }
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_TREEVIEW_CLASSES | ICC_TAB_CLASSES | ICC_BAR_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    settings_load(&S);
    hist = history_load(&nhist);
    retention_days = S.retention_days;
    bool hidden = (cmd && wcsstr(cmd, L"-hidden")) || S.start_hidden;

    // the saved index: searchable at once
    swprintf(index_path, MAX_PATH, L"%ls\\index.qes", data_dir());
    wchar_t err[400];
    store = GetFileAttributesW(index_path) != INVALID_FILE_ATTRIBUTES ? store_load(index_path, err, 400) : NULL;
    if (!store) store = store_new();

    InitializeCriticalSection(&req_cs);
    search_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    { HANDLE t = CreateThread(NULL, 0, searcher, NULL, 0, NULL); if (t) CloseHandle(t); }

    timeline_register(hi);
    WNDCLASSEXW tc = { sizeof(tc) };
    tc.lpfnWndProc = tabs_proc; tc.hInstance = hi; tc.lpszClassName = TABS_CLASS; tc.hCursor = LoadCursorW(NULL, IDC_HAND);
    RegisterClassExW(&tc);
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = wnd_proc; wc.hInstance = hi; wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    RegisterClassExW(&wc);
    taskbar_created = RegisterWindowMessageW(L"TaskbarCreated");
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int sdpi = (int)GetDpiForSystem(), ww = S.win_w > 200 ? S.win_w : MulDiv(1280, sdpi, 96), wh = S.win_h > 200 ? S.win_h : MulDiv(800, sdpi, 96);
    if (ww > wa.right - wa.left) ww = wa.right - wa.left;
    if (wh > wa.bottom - wa.top) wh = wa.bottom - wa.top;
    int x = wa.left + (wa.right - wa.left - ww) / 2, y = wa.top + (wa.bottom - wa.top - wh) / 2;
    if (S.win_x != -1 || S.win_y != -1)
    {
        RECT want = { S.win_x, S.win_y, S.win_x + ww, S.win_y + wh };
        if (MonitorFromRect(&want, MONITOR_DEFAULTTONULL)) { x = S.win_x; y = S.win_y; }   // still on a screen
    }
    CreateWindowExW(0, CLASS_NAME, L"QuickEventSearch", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN, x, y, ww, wh, NULL, NULL, hi, NULL);
    if (hwnd) SetPropW(hwnd, INSTANCE_PROP, (HANDLE)instance_tag);
    if (!hwnd) return 1;
    tray_add();
    register_hotkey();
    search(); show_status();
    wake_indexer = CreateEventW(NULL, FALSE, FALSE, NULL);
    live_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    HANDLE idx = CreateThread(NULL, 0, indexer, NULL, 0, NULL);
    HACCEL accel = make_accelerators();
    HANDLE exit_event = CreateEventW(NULL, FALSE, FALSE, EXIT_EVENT);
    if (exit_event) { HANDLE t = CreateThread(NULL, 0, exit_watch, exit_event, 0, NULL); if (t) CloseHandle(t); }
    if (hidden) maximize_when_shown = S.maximized;
    if (!hidden)
    {
        ShowWindow(hwnd, S.maximized ? SW_SHOWMAXIMIZED : show == SW_SHOWMINNOACTIVE ? SW_SHOWNORMAL : show);
        SetFocus(hsearch);
    }
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0)
    {
        // Enter / Space in the Actions pane go to it (it runs the item reached), not to the dialog keys' default button
        bool to_actions = (m.hwnd == hactions && m.message == WM_KEYDOWN && (m.wParam == VK_RETURN || m.wParam == VK_SPACE))
                       || ((m.hwnd == hlist || m.hwnd == hsearch || m.hwnd == hgsearch || m.hwnd == hglist || m.hwnd == hclist) && m.message == WM_KEYDOWN && m.wParam == VK_RETURN)
                       || (m.hwnd == hgsearch && m.message == WM_KEYDOWN && m.wParam == VK_DOWN);
        if (m.hwnd == hgsearch && m.message == WM_KEYDOWN && (m.wParam == VK_RETURN || m.wParam == VK_DOWN))
        {
            // the Error codes search box: Enter or Down goes to the codes found (as the Events search box does)
            if (nghits) { SetFocus(hglist); if (code_selected() < 0) ListView_SetItemState(hglist, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED); }
            continue;
        }   // Enter: Event Properties in the list, the results in the search box
        if (m.hwnd == hactions && (m.message == WM_LBUTTONDOWN || m.message == WM_LBUTTONDBLCLK)) actions_key = false;   // a click runs
        if (!to_actions && accel && TranslateAcceleratorW(hwnd, accel, &m)) continue;
        if (to_actions || !IsDialogMessageW(hwnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    // stop the indexer (it stops between events) and keep what it read
    InterlockedExchange(&stop_indexing, 1);
    SetEvent(wake_indexer);
    if (idx) { WaitForSingleObject(idx, 30000); CloseHandle(idx); }
    save_index();
    if (instance_mutex) CloseHandle(instance_mutex);
    return 0;
}
