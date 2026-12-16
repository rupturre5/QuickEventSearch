// QuickEventSearch.exe, M0: the window laid out like Event Viewer, with QuickSearch's search box on top.
//   left    the logs: Windows Logs, then Applications and Services Logs grouped as Event Viewer groups them
//   centre  the timeline of the events shown, the events (Level, Date and Time, Source, Event ID, Task Category) and
//           below them the selected event (General: its message; Details: its XML)
//   right   Actions
// M0 reads the newest events of the chosen log straight from Windows and the search box filters them by source, ID,
// level and task. M1 brings the index and the search language; M2 QuickSearch's themes, shortcuts and dialogs.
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
#define MAX_EVENTS 2000            // M0 shows the newest events of a log, at most this many
#define BINS 72                    // timeline bars

enum { IDC_SEARCH = 100, IDC_TREE, IDC_TIMELINE, IDC_LIST, IDC_TABS, IDC_DETAIL, IDC_ACTIONS, IDC_STATUS };
enum { CMD_EXIT = 1000, CMD_REFRESH, CMD_COPY, CMD_COPY_XML, CMD_FIND, CMD_ABOUT };
enum { WM_APP_CHANNELS = WM_APP + 1, WM_APP_EVENTS, WM_APP_SHOW, WM_APP_QUIT };

static HINSTANCE inst;
static HWND hwnd, hsearch, htree, htimeline, hlist, htabs, hdetail, hactions, hstatus;
static HFONT font;
static int dpi = 96;
static HANDLE instance_mutex;

static Channel *channels; static int nchannels;
static int cur_channel = -1;                 // the log shown
static EventRow *rows; static int nrows;     // its newest events
static int *view; static int nview;          // the rows the search box keeps, in order
static volatile LONG load_gen;               // a newer load makes an older one's result stale
static wchar_t load_error[400];

static int D(int v) { return MulDiv(v, dpi, 96); }

static void status(const wchar_t *fmt, ...)
{
    wchar_t t[600];
    va_list a; va_start(a, fmt); vswprintf(t, 600, fmt, a); va_end(a);
    SendMessageW(hstatus, SB_SETTEXTW, 0, (LPARAM)t);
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
    HTREEITEM first = NULL;
    for (int k = 0; k < 5; k++)
        for (int i = 0; i < nchannels; i++)
            if (!_wcsicmp(channels[i].name, order[k]))
            {
                HTREEITEM h = tree_add(win, k == 4 ? L"Forwarded Events" : channels[i].name, i + 1);
                if (!first) first = h;
            }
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
    if (first) TreeView_SelectItem(htree, first);
}

static DWORD WINAPI channels_thread(void *p)
{
    (void)p;
    int n = 0;
    Channel *c = evt_channels(&n, false);
    PostMessageW(hwnd, WM_APP_CHANNELS, (WPARAM)n, (LPARAM)c);
    return 0;
}

// ------------------------------------------------------------------ loading a log's events (a thread each)

typedef struct { LONG gen; int channel; wchar_t *name; EventRow *rows; int n; wchar_t err[400]; } Load;

static DWORD WINAPI load_thread(void *p)
{
    Load *l = p;
    l->rows = evt_read_latest(l->name, MAX_EVENTS, &l->n, l->err, 400);
    PostMessageW(hwnd, WM_APP_EVENTS, 0, (LPARAM)l);
    return 0;
}

static void load_channel(int i)
{
    if (i < 0 || i >= nchannels) return;
    cur_channel = i;
    Load *l = xcalloc(1, sizeof(Load));
    l->gen = InterlockedIncrement(&load_gen); l->channel = i; l->name = wdup(channels[i].name);
    status(L"Reading %ls…", channels[i].name);
    HANDLE t = CreateThread(NULL, 0, load_thread, l, 0, NULL);
    if (t) CloseHandle(t); else { xfree(l->name); xfree(l); status(L"Could not start reading the log."); }
}

// ------------------------------------------------------------------ the search box (M0: a plain filter)

static bool contains(const wchar_t *hay, const wchar_t *lower_needle)
{
    int len = (int)wcslen(hay);
    wchar_t *h = w_lower_dup(hay, len);
    bool r = wcsstr(h, lower_needle) != NULL;
    xfree(h);
    return r;
}

// Every word of the box must be found in the row's source, event ID, level or task.
static bool row_matches(const EventRow *r, wchar_t **words, int nwords)
{
    wchar_t id[16]; swprintf(id, 16, L"%u", r->id);
    for (int w = 0; w < nwords; w++)
        if (!contains(r->provider, words[w]) && wcscmp(id, words[w]) && !contains(evt_level_name(r->level), words[w]) && !contains(r->task_name, words[w]))
            return false;
    return true;
}

static void apply_filter(void)
{
    int len = GetWindowTextLengthW(hsearch);
    wchar_t *text = xmalloc(((size_t)len + 1) * sizeof(wchar_t));
    GetWindowTextW(hsearch, text, len + 1);
    w_lower(text, len);
    wchar_t *words[32]; int nwords = 0; wchar_t *ctx = NULL;
    for (wchar_t *t = wcstok(text, L" \t", &ctx); t && nwords < 32; t = wcstok(NULL, L" \t", &ctx)) words[nwords++] = t;
    xfree(view);
    view = xmalloc((nrows ? nrows : 1) * sizeof(int)); nview = 0;
    for (int i = 0; i < nrows; i++) if (row_matches(&rows[i], words, nwords)) view[nview++] = i;
    xfree(text);
    ListView_SetItemCountEx(hlist, nview, 0);
    InvalidateRect(hlist, NULL, TRUE);
    InvalidateRect(htimeline, NULL, TRUE);
    if (cur_channel >= 0)
    {
        if (load_error[0]) status(L"%ls", load_error);
        else
        {
            const wchar_t *cap = nrows == MAX_EVENTS ? L" (M0 shows at most this many)" : L"";
            if (nwords) status(L"%ls: %d of the newest %d events match%ls", channels[cur_channel].name, nview, nrows, cap);
            else status(L"%ls: the newest %d events%ls", channels[cur_channel].name, nrows, cap);
        }
    }
}

// ------------------------------------------------------------------ the selected event

static int selected_row(void)
{
    int i = ListView_GetNextItem(hlist, -1, LVNI_SELECTED);
    return i >= 0 && i < nview ? view[i] : -1;
}

// General: a summary like Event Viewer's, then the message.
static wchar_t *event_text(int r)
{
    const EventRow *e = &rows[r];
    wchar_t when[32], head[1200];
    evt_format_time(e->time, when, 32);
    wchar_t *msg = evt_message(channels[cur_channel].name, e->record);
    swprintf(head, 1200, L"Log Name:\t%ls\r\nSource:\t\t%ls\r\nLogged:\t\t%ls\r\nEvent ID:\t\t%u\r\nTask Category:\t%ls\r\nLevel:\t\t%ls\r\nRecord:\t\t%llu\r\n\r\n",
             channels[cur_channel].name, e->provider, when, e->id, e->task_name, evt_level_name(e->level), (unsigned long long)e->record);
    WBuf b; wb_init(&b); wb_add(&b, head);
    for (const wchar_t *c = msg; *c; c++) { if (*c == '\n' && (c == msg || c[-1] != '\r')) wb_addc(&b, '\r'); wb_addc(&b, *c); }   // edit controls want CR LF
    xfree(msg);
    return b.s;
}

static void show_detail(void)
{
    int r = selected_row();
    if (r < 0 || cur_channel < 0) { SetWindowTextW(hdetail, L""); return; }
    wchar_t *t;
    if (TabCtrl_GetCurSel(htabs) == 1)
    {
        wchar_t *xml = evt_xml(channels[cur_channel].name, rows[r].record);
        WBuf b; wb_init(&b);   // one element a line
        for (const wchar_t *c = xml; *c; c++) { if (*c == '<' && c != xml && c[-1] == '>') wb_add(&b, L"\r\n"); wb_addc(&b, *c); }
        xfree(xml);
        t = b.s ? b.s : wdup(L"");
    }
    else t = event_text(r);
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
    int r = selected_row();
    if (r < 0) return;
    wchar_t *t = xml ? evt_xml(channels[cur_channel].name, rows[r].record) : event_text(r);
    copy_text(t);
    xfree(t);
    status(xml ? L"The event's XML was copied." : L"The event was copied.");
}

// ------------------------------------------------------------------ the timeline: the events shown, by time and level

static void timeline_range(int64_t *lo, int64_t *hi)
{
    *lo = INT64_MAX; *hi = INT64_MIN;
    for (int i = 0; i < nview; i++) { int64_t t = rows[view[i]].time; if (t < *lo) *lo = t; if (t > *hi) *hi = t; }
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
        int64_t lo, hi; timeline_range(&lo, &hi);
        int counts[BINS][3] = { 0 }, top = 1;   // per bar: errors (critical too), warnings, the rest
        for (int i = 0; i < nview; i++)
        {
            const EventRow *e = &rows[view[i]];
            int k = e->level == 1 || e->level == 2 ? 0 : e->level == 3 ? 1 : 2;
            counts[bin_of(e->time, lo, hi)][k]++;
        }
        for (int b = 0; b < BINS; b++) { int s = counts[b][0] + counts[b][1] + counts[b][2]; if (s > top) top = s; }
        SelectObject(mem, font); SetBkMode(mem, TRANSPARENT); SetTextColor(mem, RGB(110, 110, 110));
        int label = D(16), x0 = D(6), w = rc.right - 2 * x0, base = rc.bottom - label, room = base - D(4);
        static const COLORREF colors[3] = { RGB(0xe0, 0x3b, 0x3b), RGB(0xf2, 0xa9, 0x1d), RGB(0x2f, 0x86, 0xe6) };
        for (int b = 0; b < BINS && nview; b++)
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
        if (nview)
        {
            wchar_t a[32], z[32];
            evt_format_time(lo, a, 32); evt_format_time(hi, z, 32);
            RECT tr = { x0, base + 1, x0 + w, rc.bottom };
            DrawTextW(mem, a, -1, &tr, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
            DrawTextW(mem, z, -1, &tr, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        }
        else { RECT tr = rc; DrawTextW(mem, L"Timeline: the events shown, by time and level", -1, &tr, DT_CENTER | DT_SINGLELINE | DT_VCENTER); }
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old); DeleteObject(bmp); DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LBUTTONDOWN:
    {
        // a click on a bar selects the newest event of its time
        if (!nview) return 0;
        RECT rc; GetClientRect(h, &rc);
        int x0 = D(6), w = rc.right - 2 * x0, b = (int)(((short)LOWORD(lp) - x0) * (int64_t)BINS / (w > 0 ? w : 1));
        int64_t lo, hi; timeline_range(&lo, &hi);
        for (int i = 0; i < nview; i++)
            if (bin_of(rows[view[i]].time, lo, hi) == b)
            {
                ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_SetItemState(hlist, i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                ListView_EnsureVisible(hlist, i, FALSE);
                SetFocus(hlist);
                break;
            }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ------------------------------------------------------------------ actions (Event Viewer's Actions pane)

static const struct { const wchar_t *text; int cmd; } Actions[] = {
    { L"Log", 0 }, { L"    Refresh\tF5", CMD_REFRESH }, { L"    Find…\tCtrl+F", CMD_FIND },
    { L"", 0 }, { L"Event", 0 }, { L"    Copy\tCtrl+C", CMD_COPY }, { L"    Copy as XML", CMD_COPY_XML },
    { L"", 0 }, { L"    Help: about QuickEventSearch", CMD_ABOUT },
};

static void about(void)
{
    wchar_t t[400];
    swprintf(t, 400, L"QuickEventSearch %ls\n\nInstant search in the Windows event logs.\n%d logs on this computer.", QES_VERSION_SHORT, nchannels);
    MessageBoxW(hwnd, t, L"About QuickEventSearch", MB_OK | MB_ICONINFORMATION);
}

static void command(int id)
{
    switch (id)
    {
    case CMD_EXIT: DestroyWindow(hwnd); break;
    case CMD_REFRESH: load_channel(cur_channel); break;
    case CMD_FIND: SetFocus(hsearch); SendMessageW(hsearch, EM_SETSEL, 0, -1); break;
    case CMD_COPY: copy_selected(false); break;
    case CMD_COPY_XML: copy_selected(true); break;
    case CMD_ABOUT: about(); break;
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
    SendMessageW(hsearch, EM_SETCUEBANNER, TRUE, (LPARAM)L"Search the events shown (source, event ID, level, task) — the full search comes with the index");
    htree = child(WC_TREEVIEWW, L"", WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS, WS_EX_CLIENTEDGE, IDC_TREE);
    SetWindowTheme(htree, L"Explorer", NULL);
    htimeline = child(TIMELINE_CLASS, L"", 0, WS_EX_CLIENTEDGE, IDC_TIMELINE);
    hlist = child(WC_LISTVIEWW, L"", WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS | LVS_SINGLESEL, WS_EX_CLIENTEDGE, IDC_LIST);
    ListView_SetExtendedListViewStyle(hlist, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_HEADERDRAGDROP);
    SetWindowTheme(hlist, L"Explorer", NULL);
    static const struct { const wchar_t *name; int w; } cols[] = {
        { L"Level", 110 }, { L"Date and Time", 150 }, { L"Source", 220 }, { L"Event ID", 70 }, { L"Task Category", 160 } };
    for (int i = 0; i < 5; i++)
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
    HMENU bar = CreateMenu(), file = CreatePopupMenu(), action = CreatePopupMenu(), help = CreatePopupMenu();
    AppendMenuW(file, MF_STRING, CMD_EXIT, L"E&xit");
    AppendMenuW(action, MF_STRING, CMD_REFRESH, L"&Refresh\tF5");
    AppendMenuW(action, MF_STRING, CMD_FIND, L"&Find…\tCtrl+F");
    AppendMenuW(action, MF_SEPARATOR, 0, NULL);
    AppendMenuW(action, MF_STRING, CMD_COPY, L"&Copy\tCtrl+C");
    AppendMenuW(action, MF_STRING, CMD_COPY_XML, L"Copy as &XML");
    AppendMenuW(help, MF_STRING, CMD_ABOUT, L"&About QuickEventSearch");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)file, L"&File");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)action, L"&Action");
    AppendMenuW(bar, MF_POPUP, (UINT_PTR)help, L"&Help");
    SetMenu(hwnd, bar);
}

static HACCEL make_accelerators(void)
{
    ACCEL a[] = { { FVIRTKEY, VK_F5, CMD_REFRESH }, { FCONTROL | FVIRTKEY, 'F', CMD_FIND } };
    return CreateAcceleratorTableW(a, 2);
}

// ------------------------------------------------------------------ the window

static void list_text(NMLVDISPINFOW *d)
{
    int i = d->item.iItem;
    if (i < 0 || i >= nview) return;
    const EventRow *e = &rows[view[i]];
    if (d->item.mask & LVIF_IMAGE) d->item.iImage = e->level == 1 || e->level == 2 ? 0 : e->level == 3 ? 1 : 2;
    if (!(d->item.mask & LVIF_TEXT)) return;
    wchar_t *o = d->item.pszText; int cap = d->item.cchTextMax;
    switch (d->item.iSubItem)
    {
    case 0: wcsncpy_s(o, cap, evt_level_name(e->level), _TRUNCATE); break;
    case 1: evt_format_time(e->time, o, cap); break;
    case 2: wcsncpy_s(o, cap, e->provider, _TRUNCATE); break;
    case 3: swprintf(o, cap, L"%u", e->id); break;
    case 4: wcsncpy_s(o, cap, e->task_name, _TRUNCATE); break;
    }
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
        status(L"Listing the logs…");
        { HANDLE t = CreateThread(NULL, 0, channels_thread, NULL, 0, NULL); if (t) CloseHandle(t); }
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
    case WM_APP_CHANNELS:
        channels = (Channel *)lp; nchannels = (int)wp;
        if (!channels) { status(L"The event logs could not be listed (is the Windows Event Log service running?)."); return 0; }
        fill_tree();
        return 0;
    case WM_APP_EVENTS:
    {
        Load *l = (Load *)lp;
        if (l->gen == load_gen)
        {
            evt_rows_free(rows, nrows);
            rows = l->rows; nrows = l->n;
            wcscpy(load_error, l->err);
            ListView_SetItemState(hlist, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
            apply_filter();
            if (nview) ListView_SetItemState(hlist, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            show_detail();
        }
        else evt_rows_free(l->rows, l->n);
        xfree(l->name); xfree(l);
        return 0;
    }
    case WM_APP_SHOW:
        ShowWindow(h, IsIconic(h) ? SW_RESTORE : SW_SHOW);
        SetForegroundWindow(h);
        return 0;
    case WM_APP_QUIT: DestroyWindow(h); return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_SEARCH && HIWORD(wp) == EN_CHANGE) { apply_filter(); show_detail(); return 0; }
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
            LPARAM data = ((NMTREEVIEWW *)lp)->itemNew.lParam;
            if (data > 0) load_channel((int)data - 1);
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

// --self-test (setup runs it after installing): lists the logs and reads the newest events of System.
// Exit code 0 when it works; the problem is written to the standard output otherwise.
static int self_test(void)
{
    int n = 0, nr = 0;
    wchar_t err[400];
    const char *problem = NULL;
    Channel *c = evt_channels(&n, false);
    if (!c || n == 0) problem = "the event logs could not be listed";
    EventRow *r = problem ? NULL : evt_read_latest(L"System", 5, &nr, err, 400);
    if (!problem && err[0]) problem = "the System log could not be read";
    if (r) evt_rows_free(r, nr);
    if (c) evt_channels_free(c, n);
    char line[200];
    if (!problem) sprintf(line, "it lists %d event logs and reads the System log.", n);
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
    if (instance_mutex) CloseHandle(instance_mutex);
    return 0;
}
