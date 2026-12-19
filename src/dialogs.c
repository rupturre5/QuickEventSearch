// The dialogs: Organize filters (and Add to filters), Add to bookmarks, Organize bookmarks, Search history, Search
// syntax, Filter Current Log (advanced search), Settings, Event Properties, About and a text viewer. The framework is
// QuickSearchN's (dialogs.c): a window class of our own, drawn in the theme's colours, run as a modal loop.
#include "app.h"
#include "version.h"
#include <commctrl.h>
#include <uxtheme.h>
#include <dwmapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#define DLG_CLASS L"QuickEventSearch.Dialog"
#define SYNTAX_CLASS L"QuickEventSearch.Syntax"

enum {
    ID_LIST = 100, ID_NAME, ID_SEARCH, ID_MACRO, ID_O_CASE, ID_O_WW, ID_O_DIA, ID_O_RE,
    ID_NEW, ID_DELETE, ID_UP, ID_DOWN, ID_DEFAULTS, ID_OPEN, ID_ERR, ID_DIM,
    ID_C_SEARCH, ID_C_FILTER, ID_C_SORT, ID_FILTER, ID_SORT, ID_DESC,
    ID_KEEP, ID_CLEAR, ID_HFILTER, ID_LV,
    ID_LOGGED, ID_FROM, ID_TO, ID_L_CRIT, ID_L_ERR, ID_L_WARN, ID_L_INFO, ID_L_VERB, ID_IDS, ID_SOURCE, ID_TASK, ID_USER, ID_COMPUTER,
    ID_ALL, ID_PHRASE, ID_ANY, ID_NONE, ID_PREVIEW, ID_LOGONLY,
    ID_THEME, ID_KEEPDAYS, ID_TRAY, ID_HIDDEN, ID_HOTKEY_ON, ID_HOTKEY, ID_COL0, ID_REBUILD = ID_COL0 + 16, ID_ADMIN, ID_TEXT, ID_TABS,
    ID_PREV, ID_NEXT, ID_COPY,
};

static const Theme *th;
static HWND dlg;
static bool done, loading;
static void (*on_command)(int id, int code);
static bool step_keys;   // Ctrl+Up / Ctrl+Down press the dialog's Previous / Next buttons (Event Properties)
static LRESULT (*on_notify)(NMHDR *n);
static HFONT bold_font, mono_font;

static int D(int px) { return MulDiv(px, th->dpi, 96); }

static HFONT font_like(int points, bool bold, const wchar_t *face)
{
    LOGFONTW lf; GetObjectW(th->font, sizeof(lf), &lf);
    if (points) lf.lfHeight = -MulDiv(points, th->dpi, 72);
    if (bold) lf.lfWeight = FW_BOLD;
    if (face) wcscpy(lf.lfFaceName, face);
    return CreateFontIndirectW(&lf);
}

// A multi-line edit in a dialog lets Tab move on and Enter press the default button (it would keep every key).
static LRESULT CALLBACK no_trap(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id; (void)ref;
    if (msg == WM_GETDLGCODE) return DefSubclassProc(h, msg, wp, lp) & ~(LRESULT)DLGC_WANTALLKEYS;
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, no_trap, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

// An edit above a list: Down moves into the list (its first row selected when none is). ref: the list's id.
static LRESULT CALLBACK down_to_list(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id;
    if (msg == WM_KEYDOWN && wp == VK_DOWN)
    {
        HWND lv = GetDlgItem(GetParent(h), (int)ref);
        if (lv && ListView_GetItemCount(lv) > 0)
        {
            if (ListView_GetNextItem(lv, -1, LVNI_SELECTED) < 0) ListView_SetItemState(lv, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            SetFocus(lv);
            return 0;
        }
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, down_to_list, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

// The open dialog's own title, for its message boxes ("Add to filters" or "Organize filters").
static const wchar_t *dlg_title(void) { static wchar_t t[80]; if (!GetWindowTextW(dlg, t, 80)) wcscpy_s(t, 80, L"QuickEventSearch"); return t; }

static HWND add_to(HWND parent, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id)
{
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, D(x), D(y), D(w), D(h), parent, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    if (!wcscmp(cls, L"EDIT") && (style & ES_MULTILINE)) SetWindowSubclass(c, no_trap, 0, 0);
    SendMessageW(c, WM_SETFONT, (WPARAM)th->font, FALSE);
    if (th->dark)
    {
        if (!wcscmp(cls, L"BUTTON") && (style & 0xF) != BS_PUSHBUTTON && (style & 0xF) != BS_DEFPUSHBUTTON)
            SetWindowTheme(c, L"", L"");   // classic check boxes: the dark theme would draw their text black
        else if (!wcscmp(cls, L"BUTTON") || !wcscmp(cls, WC_LISTVIEWW) || !wcscmp(cls, L"LISTBOX")) SetWindowTheme(c, L"DarkMode_Explorer", NULL);
        else if (!wcscmp(cls, L"EDIT") || !wcscmp(cls, L"COMBOBOX")) SetWindowTheme(c, L"DarkMode_CFD", NULL);
    }
    return c;
}
static HWND add(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) { return add_to(dlg, cls, text, style, x, y, w, h, id); }
static HWND label(const wchar_t *t, int x, int y, int w) { return add(L"STATIC", t, SS_LEFT | SS_NOPREFIX, x, y, w, 20, 0); }
static HWND dim_label(const wchar_t *t, int x, int y, int w, int h) { return add(L"STATIC", t, SS_LEFT | SS_NOPREFIX, x, y, w, h, ID_DIM); }
static HWND bold_label(const wchar_t *t, int x, int y, int w) { HWND c = label(t, x, y, w); SendMessageW(c, WM_SETFONT, (WPARAM)bold_font, FALSE); return c; }
static HWND edit(const wchar_t *t, int x, int y, int w, int id) { return add(L"EDIT", t, WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, x, y, w, 24, id); }
static HWND button(const wchar_t *t, int x, int y, int w, int id) { return add(L"BUTTON", t, (id == IDOK ? BS_DEFPUSHBUTTON : BS_PUSHBUTTON) | WS_TABSTOP, x, y, w, 28, id); }
static HWND check(const wchar_t *t, bool on, int x, int y, int w, int id)
{
    HWND c = add(L"BUTTON", t, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 22, id);
    SendMessageW(c, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    return c;
}
static HWND combo(int x, int y, int w, int id, const wchar_t *const *items, int n)
{
    HWND c = add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 300, id);
    for (int k = 0; k < n; k++) SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)items[k]);
    SendMessageW(c, CB_SETCURSEL, 0, 0);
    return c;
}
static HWND item(int id) { return GetDlgItem(dlg, id); }
static bool is_checked(int id) { return SendDlgItemMessageW(dlg, id, BM_GETCHECK, 0, 0) == BST_CHECKED; }
static void set_check(int id, bool on) { SendDlgItemMessageW(dlg, id, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0); }
static int combo_sel(int id) { return (int)SendDlgItemMessageW(dlg, id, CB_GETCURSEL, 0, 0); }
static int list_sel(void) { return (int)SendDlgItemMessageW(dlg, ID_LIST, LB_GETCURSEL, 0, 0); }

static wchar_t *text_of(int id)
{
    HWND c = item(id);
    int n = GetWindowTextLengthW(c);
    wchar_t *s = xmalloc(((size_t)n + 1) * sizeof(wchar_t));
    GetWindowTextW(c, s, n + 1);
    return s;
}

static wchar_t *trim_dup(const wchar_t *s)
{
    while (*s && iswspace(*s)) s++;
    int n = (int)wcslen(s);
    while (n > 0 && iswspace(s[n - 1])) n--;
    return wdupn(s, n);
}
static bool blank(const wchar_t *s) { while (*s) if (!iswspace(*s++)) return false; return true; }

static bool is_readonly_edit(HWND c)
{
    wchar_t cls[16]; GetClassNameW(c, cls, 16);
    return !_wcsicmp(cls, L"EDIT") && (GetWindowLongW(c, GWL_STYLE) & ES_READONLY);
}

static LRESULT CALLBACK dlg_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_ERASEBKGND: { RECT rc; GetClientRect(h, &rc); FillRect((HDC)wp, &rc, th->bg_brush); return 1; }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN:
    {
        int id = GetDlgCtrlID((HWND)lp);
        if (is_readonly_edit((HWND)lp)) { SetTextColor((HDC)wp, th->fg); SetBkColor((HDC)wp, th->edit_bg); return (LRESULT)th->edit_brush; }
        SetTextColor((HDC)wp, id == ID_ERR ? RGB(220, 60, 60) : id == ID_DIM ? th->dim : th->fg);
        SetBkColor((HDC)wp, th->bg);
        return (LRESULT)th->bg_brush;
    }
    case WM_CTLCOLOREDIT: case WM_CTLCOLORLISTBOX:
        SetTextColor((HDC)wp, th->fg); SetBkColor((HDC)wp, th->edit_bg);
        return (LRESULT)th->edit_brush;
    case WM_COMMAND: if (on_command) on_command(LOWORD(wp), HIWORD(wp)); return 0;
    case WM_NOTIFY: return on_notify ? on_notify((NMHDR *)lp) : 0;
    case WM_CLOSE: done = true; return 0;
    case WM_ACTIVATE:
        // the control that had the focus gets it back when the dialog is active again
        if (LOWORD(wp) == WA_INACTIVE) { HWND f = GetFocus(); if (f && IsChild(h, f)) SetPropW(h, L"QES.Focus", f); }
        else if (!HIWORD(wp))
        {
            LRESULT r = DefWindowProcW(h, msg, wp, lp);
            HWND f = (HWND)GetPropW(h, L"QES.Focus");
            if (f && IsWindow(f) && IsChild(h, f) && IsWindowVisible(f) && IsWindowEnabled(f)) SetFocus(f);
            return r;
        }
        break;
    case WM_NCDESTROY: RemovePropW(h, L"QES.Focus"); break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void open_window(HWND owner, const wchar_t *title, int cw, int ch)
{
    static bool registered;
    if (!registered)
    {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = dlg_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = DLG_CLASS;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    DWORD style = WS_POPUP | WS_CAPTION | WS_SYSMENU;
    RECT r = { 0, 0, D(cw), D(ch) };
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_DLGMODALFRAME);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    RECT orc; GetWindowRect(owner, &orc);
    int x = orc.left + (orc.right - orc.left - w) / 2, y = orc.top + (orc.bottom - orc.top - hgt) / 2;
    if (y < orc.top) y = orc.top;
    done = loading = false;
    dlg = CreateWindowExW(WS_EX_DLGMODALFRAME, DLG_CLASS, title, style, x, y, w, hgt, owner, NULL, GetModuleHandleW(NULL), NULL);
    BOOL on = th->dark;
    DwmSetWindowAttribute(dlg, 20, &on, sizeof(on));
    SendMessageW(dlg, WM_SETICON, ICON_SMALL, SendMessageW(owner, WM_GETICON, ICON_SMALL, 0));
    bold_font = font_like(0, true, NULL);
    mono_font = font_like(0, false, L"Consolas");
}

static bool modal_running;

bool dlg_busy(void) { return modal_running; }

static void run_modal(HWND owner, HWND focus)
{
    if (modal_running) return;   // a tray command during a modal would re-enter the pump and corrupt the dialog state
    modal_running = true;
    HWND back = GetFocus();   // the control that had the focus gets it back when the dialog closes
    EnableWindow(owner, FALSE);
    ShowWindow(dlg, SW_SHOW);
    SetFocus(focus ? focus : dlg);
    MSG m;
    while (!done && GetMessageW(&m, NULL, 0, 0) > 0)
    {
        if (step_keys && m.message == WM_KEYDOWN && (m.wParam == VK_UP || m.wParam == VK_DOWN) && GetKeyState(VK_CONTROL) < 0
            && (m.hwnd == dlg || IsChild(dlg, m.hwnd)))
        { if (on_command) on_command(m.wParam == VK_UP ? ID_PREV : ID_NEXT, BN_CLICKED); continue; }
        if (!IsDialogMessageW(dlg, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    }
    step_keys = false;
    if (!done) PostQuitMessage(0);   // WM_QUIT arrived: the app is ending
    EnableWindow(owner, TRUE);
    DestroyWindow(dlg);
    dlg = NULL; on_command = NULL; on_notify = NULL;
    DeleteObject(bold_font); DeleteObject(mono_font);
    SetForegroundWindow(owner);
    if (back && IsWindow(back) && IsWindowVisible(back)) SetFocus(back);
    modal_running = false;
}

// The list's header text in the theme's color (the dark header theme alone draws it dim).
static LRESULT CALLBACK header_text(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR id, DWORD_PTR data)
{
    (void)id;
    if (msg == WM_NOTIFY && ((NMHDR *)l)->hwndFrom == ListView_GetHeader(h) && ((NMHDR *)l)->code == NM_CUSTOMDRAW)
    {
        NMCUSTOMDRAW *cd = (NMCUSTOMDRAW *)l;
        if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        if (cd->dwDrawStage == CDDS_ITEMPREPAINT) { SetTextColor(cd->hdc, (COLORREF)data); return CDRF_DODEFAULT; }
    }
    return DefSubclassProc(h, msg, w, l);
}

static void list_dark(HWND lv)
{
    if (!th->dark) return;
    ListView_SetBkColor(lv, th->edit_bg); ListView_SetTextBkColor(lv, th->edit_bg); ListView_SetTextColor(lv, th->fg);
    SetWindowTheme(ListView_GetHeader(lv), L"DarkMode_ItemsView", NULL);
    SetWindowSubclass(lv, header_text, 0, th->fg);
}

static void lv_column(HWND lv, int k, const wchar_t *t, int w, bool right)
{
    LVCOLUMNW c = { LVCF_TEXT | LVCF_WIDTH | LVCF_FMT };
    c.pszText = (wchar_t *)t; c.cx = D(w); c.fmt = right ? LVCFMT_RIGHT : LVCFMT_LEFT;
    ListView_InsertColumn(lv, k, &c);
}

static void list_fill(const wchar_t *const *names, int n)
{
    loading = true;
    int sel = list_sel();
    SendDlgItemMessageW(dlg, ID_LIST, LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < n; i++) SendDlgItemMessageW(dlg, ID_LIST, LB_ADDSTRING, 0, (LPARAM)names[i]);
    if (n > 0) SendDlgItemMessageW(dlg, ID_LIST, LB_SETCURSEL, (WPARAM)(sel < 0 ? 0 : sel >= n ? n - 1 : sel), 0);
    loading = false;
}

static void list_rename(int i, const wchar_t *name)
{
    int l = (int)SendDlgItemMessageW(dlg, ID_LIST, LB_GETTEXTLEN, (WPARAM)i, 0);
    wchar_t *cur = xmalloc(((size_t)(l < 0 ? 0 : l) + 1) * sizeof(wchar_t)); cur[0] = 0;
    SendDlgItemMessageW(dlg, ID_LIST, LB_GETTEXT, (WPARAM)i, (LPARAM)cur);
    if (wcscmp(cur, name))
    {
        loading = true;
        SendDlgItemMessageW(dlg, ID_LIST, LB_DELETESTRING, (WPARAM)i, 0);
        SendDlgItemMessageW(dlg, ID_LIST, LB_INSERTSTRING, (WPARAM)i, (LPARAM)name);
        SendDlgItemMessageW(dlg, ID_LIST, LB_SETCURSEL, (WPARAM)i, 0);
        loading = false;
    }
    xfree(cur);
}

static void list_select(int i) { SendDlgItemMessageW(dlg, ID_LIST, LB_SETCURSEL, (WPARAM)i, 0); }

static void swap_items(void *arr, size_t size, int a, int b)
{
    uint8_t tmp[256], *p = arr;
    memcpy(tmp, p + a * size, size); memcpy(p + a * size, p + b * size, size); memcpy(p + b * size, tmp, size);
}

static const wchar_t *const OptionLabels[] = { L"Match case", L"Match whole word", L"Match diacritics", L"Enable regex" };

static void set_opts(int first, SearchOptions o)
{
    set_check(first, o.match_case); set_check(first + 1, o.whole_word); set_check(first + 2, o.diacritics); set_check(first + 3, o.regex);
}
static SearchOptions get_opts(int first)
{
    SearchOptions o = { 0 };
    o.match_case = is_checked(first); o.whole_word = is_checked(first + 1); o.diacritics = is_checked(first + 2); o.regex = is_checked(first + 3);
    return o;
}

static bool save_settings(const AppSettings *s)
{
    wchar_t err[300];
    if (settings_save(s, err, 300)) return true;
    MessageBoxW(dlg, err, L"QuickEventSearch", MB_ICONWARNING);
    return false;
}

// ------------------------------------------------------------------ filters

static Filter *wf; static int nwf;
static int wf_active = -1;   // the filter chosen in the main window, followed through moves (renaming it kept it no more)
static AppSettings *fs;
static bool f_saved;

static void f_push(const wchar_t *name, const wchar_t *search, const wchar_t *macro, SearchOptions o)
{
    wf = xrealloc(wf, ((size_t)nwf + 1) * sizeof(*wf));
    wf[nwf].name = wdup(name); wf[nwf].search = wdup(search); wf[nwf].macro = wdup(macro); wf[nwf].opts = o;
    nwf++;
}
static void f_drop(int i)
{
    xfree(wf[i].name); xfree(wf[i].search); xfree(wf[i].macro);
    memmove(wf + i, wf + i + 1, (size_t)(nwf - i - 1) * sizeof(*wf));
    nwf--;
    if (wf_active == i) wf_active = -1; else if (wf_active > i) wf_active--;
}
static void f_clear(void) { while (nwf) f_drop(nwf - 1); xfree(wf); wf = NULL; }
static void f_defaults(void)
{
    f_clear();
    AppSettings d = { 0 };
    settings_default_filters(&d);
    wf = d.filters; nwf = d.nfilters;
}

static void f_fill(void)
{
    const wchar_t **names = xmalloc(((size_t)nwf + 1) * sizeof(wchar_t *));
    for (int i = 0; i < nwf; i++) names[i] = wf[i].name;
    list_fill(names, nwf);
    xfree(names);
}

static int f_cur = -1;   // the filter the fields show (not the list's selection, which renaming a row redraws)

static void f_store(void);
static void f_load(void)
{
    int i = list_sel();
    f_cur = i;
    if (i < 0 || i >= nwf) { SetDlgItemTextW(dlg, ID_ERR, L""); return; }
    loading = true;
    SetDlgItemTextW(dlg, ID_NAME, wf[i].name); SetDlgItemTextW(dlg, ID_SEARCH, wf[i].search); SetDlgItemTextW(dlg, ID_MACRO, wf[i].macro);
    set_opts(ID_O_CASE, wf[i].opts);
    loading = false;
    f_store();   // the red line checks the filter now shown (not the one before)
}

static void f_store(void)
{
    int i = f_cur;
    if (loading || i < 0 || i >= nwf) return;
    Filter *x = &wf[i];
    xfree(x->name); xfree(x->search); xfree(x->macro);
    wchar_t *nm = text_of(ID_NAME); x->name = trim_dup(nm); xfree(nm);   // "Network " is "Network": one name, refused twice
    x->search = text_of(ID_SEARCH);
    wchar_t *m = text_of(ID_MACRO); x->macro = trim_dup(m); xfree(m);
    x->opts = get_opts(ID_O_CASE);
    list_rename(i, x->name);
    wchar_t err[300];
    Query *q = query_parse(x->search, x->opts, err, 300);
    if (q && x->macro[0])
    {
        // a macro name the search language takes for something else, or one an earlier filter already has
        bool plain = true;
        for (const wchar_t *c = x->macro; *c && plain; c++) plain = iswalnum(*c) || *c == '_' || *c == '-';
        if (!plain) swprintf(err, 300, L"A macro is one word of letters, digits, - or _ (no spaces or :)"), q = (query_free(q), NULL);
        else if (query_is_field(x->macro)) swprintf(err, 300, L"%ls: is a search field, so this macro would never be used; pick another name", x->macro), q = (query_free(q), NULL);
        else for (int j = 0; j < i; j++)
            if (wf[j].macro && !_wcsicmp(wf[j].macro, x->macro))
            { swprintf(err, 300, L"%ls: is already the macro of \"%ls\" (higher in the list), which wins", x->macro, wf[j].name); q = (query_free(q), NULL); break; }
    }
    SetDlgItemTextW(dlg, ID_ERR, q ? L"" : err);
    query_free(q);
}

static void f_ok(void)
{
    f_store();   // the fields as they are now
    // a filter with a search but no name is not thrown away unseen: ask for the name
    for (int i = 0; i < nwf; i++)
        if (blank(wf[i].name) && !blank(wf[i].search))
        {
            list_select(i); f_load(); SetFocus(item(ID_NAME));
            MessageBoxW(dlg, L"This filter has a search but no name. Give it a name, or clear its search to drop it.", dlg_title(), MB_OK | MB_ICONWARNING);
            return;
        }
    // two filters of one name: the chosen filter is saved by its name, so the next start could pick the other one
    for (int i = 0; i < nwf; i++)
        for (int j = i + 1; j < nwf && !blank(wf[i].name); j++)
            if (!_wcsicmp(wf[i].name, wf[j].name))
            {
                list_select(j); f_load(); SetFocus(item(ID_NAME));
                wchar_t m[300]; swprintf(m, 300, L"Two filters are named \"%.200ls\". Give this one another name.", wf[j].name);
                MessageBoxW(dlg, m, dlg_title(), MB_OK | MB_ICONWARNING);
                return;
            }
    // a filter whose search or macro is in error (red) is not saved as it is
    int was = f_cur;
    for (int i = 0; i < nwf; i++)
    {
        if (blank(wf[i].name)) continue;
        list_select(i); f_load(); f_store();
        if (GetWindowTextLengthW(item(ID_ERR)) > 0)
        {   // the message says which filter and what (the red line shows it too)
            wchar_t e[300], m[500]; GetDlgItemTextW(dlg, ID_ERR, e, 300);
            swprintf(m, 500, L"The filter \"%ls\" has a problem:\n\n%ls\n\nCorrect it, or delete the filter.", wf[i].name, e);
            MessageBoxW(dlg, m, dlg_title(), MB_OK | MB_ICONWARNING);
            return;
        }
    }
    if (was >= 0 && was < nwf) { list_select(was); f_load(); f_store(); }
    for (int i = nwf - 1; i >= 0; i--) if (blank(wf[i].name)) f_drop(i);
    if (nwf == 0) f_defaults();
    const wchar_t *active = fs->filter >= 0 && fs->filter < fs->nfilters ? fs->filters[fs->filter].name : L"";
    int idx = wf_active >= 0 && wf_active < nwf ? wf_active : 0;   // the same filter, renamed or moved
    if (wf_active < 0) for (int i = 0; i < nwf; i++) if (!wcscmp(wf[i].name, active)) { idx = i; break; }   // after Restore defaults
    AppSettings w = *fs;
    w.filters = wf; w.nfilters = nwf; w.filter = idx;
    if (!save_settings(&w)) return;
    // the settings take the list over
    for (int i = 0; i < fs->nfilters; i++) { xfree(fs->filters[i].name); xfree(fs->filters[i].search); xfree(fs->filters[i].macro); }
    xfree(fs->filters);
    fs->filters = wf; fs->nfilters = nwf; fs->filter = idx;
    wf = NULL; nwf = 0;
    f_saved = done = true;
}

static void f_command(int id, int code)
{
    int i = list_sel();
    switch (id)
    {
    case ID_LIST: if (code == LBN_SELCHANGE && !loading) f_load(); break;
    case ID_NAME: case ID_SEARCH: case ID_MACRO: if (code == EN_CHANGE) f_store(); break;
    case ID_O_CASE: case ID_O_WW: case ID_O_DIA: case ID_O_RE: if (code == BN_CLICKED) f_store(); break;
    case ID_NEW: { SearchOptions none = { 0 }; f_push(L"New filter", L"", L"", none); f_fill(); list_select(nwf - 1); f_load(); break; }
    case ID_DELETE:
        if (i >= 0 && nwf > 1)
        {
            // a built-in filter (its macro is one of the defaults): say what goes with it, and how to get it back
            AppSettings d = { 0 }; settings_default_filters(&d);
            bool builtin = false;
            for (int k = 0; k < d.nfilters && !builtin; k++) builtin = wf[i].macro && wf[i].macro[0] && d.filters[k].macro && !_wcsicmp(d.filters[k].macro, wf[i].macro)
                                                          && d.filters[k].name && wf[i].name && !_wcsicmp(d.filters[k].name, wf[i].name);   // a built-in one: its name and macro
            for (int k = 0; k < d.nfilters; k++) { xfree(d.filters[k].name); xfree(d.filters[k].search); xfree(d.filters[k].macro); }
            xfree(d.filters);
            if (builtin)
            {
                wchar_t q[300]; swprintf(q, 300, L"\"%ls\" is a built-in filter: its macro %ls: will not work any more.\n\nRestore defaults brings it back. Delete it?", wf[i].name, wf[i].macro);
                if (MessageBoxW(dlg, q, dlg_title(), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) break;
            }
            f_drop(i); f_fill(); f_load();
        }
        break;
    case ID_UP: if (i > 0) { swap_items(wf, sizeof(*wf), i, i - 1); wf_active = wf_active == i ? i - 1 : wf_active == i - 1 ? i : wf_active; f_fill(); list_select(i - 1); f_load(); } break;
    case ID_DOWN: if (i >= 0 && i + 1 < nwf) { swap_items(wf, sizeof(*wf), i, i + 1); wf_active = wf_active == i ? i + 1 : wf_active == i + 1 ? i : wf_active; f_fill(); list_select(i + 1); f_load(); } break;
    case ID_DEFAULTS:
        if (MessageBoxW(dlg, L"Put the built-in filters back in place of this list? Your own filters are removed too (Cancel in this window keeps them).",
                        dlg_title(), MB_OKCANCEL | MB_ICONQUESTION) == IDOK) { f_defaults(); f_fill(); f_load(); }
        break;
    case IDOK: f_ok(); break;
    case IDCANCEL: done = true; break;
    }
}

bool dlg_filters(HWND owner, const Theme *t, AppSettings *s, const wchar_t *add_search)
{
    th = t; fs = s; f_saved = false; f_cur = -1;
    for (int i = 0; i < s->nfilters; i++) f_push(s->filters[i].name, s->filters[i].search, s->filters[i].macro, s->filters[i].opts);
    wf_active = s->filter >= 0 && s->filter < s->nfilters ? s->filter : -1;
    if (add_search)
    {
        wchar_t *name = trim_dup(add_search);
        f_push(name[0] ? name : L"New filter", add_search, L"", s->options);
        xfree(name);
    }
    open_window(owner, add_search ? L"Add to filters" : L"Organize filters", 700, 480);
    add(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_TABSTOP, 10, 10, 180, 324, ID_LIST);
    button(L"New", 10, 340, 87, ID_NEW); button(L"Delete", 103, 340, 87, ID_DELETE);
    button(L"Up", 10, 372, 87, ID_UP); button(L"Down", 103, 372, 87, ID_DOWN);
    button(L"Restore defaults", 10, 404, 180, ID_DEFAULTS);
    int x = 206;
    label(L"Name", x, 10, 380); HWND name = edit(L"", x, 30, 480, ID_NAME);
    label(L"Search", x, 62, 380);
    add(L"EDIT", L"", WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL | WS_TABSTOP, x, 82, 480, 70, ID_SEARCH);
    label(L"Macro (type macro: in a search, e.g. crash:)", x, 160, 380); edit(L"", x, 180, 160, ID_MACRO);
    bold_label(L"Options", x, 214, 380);
    for (int k = 0; k < 4; k++) check(OptionLabels[k], false, x, 236 + 24 * k, 300, ID_O_CASE + k);
    add(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, x, 340, 480, 60, ID_ERR);
    button(L"OK", 10, 444, 84, IDOK); button(L"Cancel", 102, 444, 84, IDCANCEL);
    on_command = f_command;
    f_fill();
    int sel = nwf - 1;
    if (!add_search)
    {
        sel = 0;
        const wchar_t *active = s->filter >= 0 && s->filter < s->nfilters ? s->filters[s->filter].name : L"";
        for (int i = 0; i < nwf; i++) if (!wcscmp(wf[i].name, active)) { sel = i; break; }
    }
    list_select(sel);
    f_load();
    run_modal(owner, name);
    f_clear();
    return f_saved;
}

// ------------------------------------------------------------------ bookmarks

static AppSettings *bs;
static const wchar_t *b_search;
static bool b_saved;

static void b_free(Bookmark *b) { xfree(b->name); xfree(b->search); xfree(b->filter); }

// The settings take list over when it is saved.
static bool save_bookmarks(Bookmark *list, int n)
{
    AppSettings w = *bs;
    w.bookmarks = list; w.nbookmarks = n;
    if (!save_settings(&w)) return false;
    for (int i = 0; i < bs->nbookmarks; i++) b_free(&bs->bookmarks[i]);
    xfree(bs->bookmarks);
    bs->bookmarks = list; bs->nbookmarks = n;
    return true;
}

static Bookmark b_copy(const Bookmark *b)
{
    Bookmark c = *b;
    c.name = wdup(b->name); c.search = b->search ? wdup(b->search) : NULL; c.filter = b->filter ? wdup(b->filter) : NULL;
    return c;
}

static void ab_command(int id, int code)
{
    (void)code;
    if (id == IDCANCEL) { done = true; return; }
    if (id != IDOK) return;
    wchar_t *t = text_of(ID_NAME), *name = trim_dup(t);
    xfree(t);
    if (!name[0])
    {
        xfree(name); SetFocus(item(ID_NAME));
        MessageBoxW(dlg, L"Give the bookmark a name.", L"Add to bookmarks", MB_OK | MB_ICONWARNING);
        return;
    }
    for (int i = 0; i < bs->nbookmarks; i++)
        if (!wcscmp(bs->bookmarks[i].name, name))
        {
            WBuf q; wb_init(&q);
            wb_add(&q, L"A bookmark named \""); wb_add(&q, name); wb_add(&q, L"\" already exists. Replace it?");
            int r = MessageBoxW(dlg, q.s, L"Add to bookmarks", MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2);
            wb_free(&q);
            if (r != IDOK) { xfree(name); SetFocus(item(ID_NAME)); return; }
            break;
        }
    const wchar_t *filter = bs->filter >= 0 && bs->filter < bs->nfilters ? bs->filters[bs->filter].name : NULL;
    Bookmark b = { 0 };
    b.name = name;
    b.search = is_checked(ID_C_SEARCH) ? wdup(b_search) : NULL;
    b.filter = is_checked(ID_C_FILTER) && filter ? wdup(filter) : NULL;
    b.sort = is_checked(ID_C_SORT) ? bs->sort : -1; b.desc = bs->sort_desc;
    int n = bs->nbookmarks, at = n;
    Bookmark *list = xmalloc(((size_t)n + 1) * sizeof(*list));
    for (int i = 0; i < n; i++) { list[i] = b_copy(&bs->bookmarks[i]); if (!wcscmp(list[i].name, b.name)) at = i; }
    if (at < n) b_free(&list[at]);
    list[at] = b;
    if (at == n) n++;
    if (save_bookmarks(list, n)) b_saved = done = true;
    else { for (int i = 0; i < n; i++) b_free(&list[i]); xfree(list); }
}

bool dlg_add_bookmark(HWND owner, const Theme *t, AppSettings *s, const wchar_t *search)
{
    th = t; bs = s; b_search = search; b_saved = false;
    open_window(owner, L"Add to bookmarks", 460, 210);
    wchar_t *trimmed = trim_dup(search);
    label(L"Name", 12, 12, 400); HWND name = edit(trimmed[0] ? trimmed : L"New bookmark", 12, 32, 430, ID_NAME);
    xfree(trimmed);
    bold_label(L"Remember", 12, 66, 400);
    WBuf l; wb_init(&l);
    wb_add(&l, L"Search: "); wb_add(&l, search);
    check(l.s, true, 12, 88, 436, ID_C_SEARCH);
    wb_clear(&l); wb_add(&l, L"Filter: "); wb_add(&l, s->filter >= 0 && s->filter < s->nfilters ? s->filters[s->filter].name : L"");
    check(l.s, true, 12, 112, 436, ID_C_FILTER);
    wb_clear(&l); wb_add(&l, L"Sort: "); wb_add(&l, column_label(s->sort)); wb_add(&l, s->sort_desc ? L" descending" : L" ascending");
    check(l.s, true, 12, 136, 436, ID_C_SORT);
    wb_free(&l);
    button(L"OK", 12, 172, 84, IDOK); button(L"Cancel", 104, 172, 84, IDCANCEL);
    on_command = ab_command;
    SendMessageW(name, EM_SETSEL, 0, -1);
    run_modal(owner, name);
    return b_saved;
}

static Bookmark *wb_; static int nwb;
static int b_go;

static void ob_fill(void)
{
    const wchar_t **names = xmalloc(((size_t)nwb + 1) * sizeof(wchar_t *));
    for (int i = 0; i < nwb; i++) names[i] = wb_[i].name;
    list_fill(names, nwb);
    xfree(names);
}

// A bookmark's filter that is no longer in the list (renamed or deleted): shown as such and kept, not changed to the
// first filter unasked
static wchar_t *ob_gone;

static void ob_load(void)
{
    int i = list_sel();
    if (i < 0 || i >= nwb) return;
    loading = true;
    Bookmark *b = &wb_[i];
    SetDlgItemTextW(dlg, ID_NAME, b->name);
    set_check(ID_C_SEARCH, b->search != NULL); SetDlgItemTextW(dlg, ID_SEARCH, b->search ? b->search : L"");
    int f = -1;
    for (int k = 0; b->filter && k < bs->nfilters; k++) if (!wcscmp(bs->filters[k].name, b->filter)) { f = k; break; }
    HWND fc = item(ID_FILTER);
    while ((int)SendMessageW(fc, CB_GETCOUNT, 0, 0) > bs->nfilters) SendMessageW(fc, CB_DELETESTRING, (WPARAM)bs->nfilters, 0);
    xfree(ob_gone); ob_gone = NULL;
    if (f < 0 && b->filter && b->filter[0])
    {
        wchar_t t[300]; swprintf(t, 300, L"%.200ls (no longer a filter)", b->filter);
        SendMessageW(fc, CB_ADDSTRING, 0, (LPARAM)t);
        ob_gone = wdup(b->filter); f = bs->nfilters;
    }
    if (f < 0) f = 0;
    set_check(ID_C_FILTER, b->filter && b->filter[0]); SendDlgItemMessageW(dlg, ID_FILTER, CB_SETCURSEL, (WPARAM)f, 0);
    set_check(ID_C_SORT, b->sort >= 0); SendDlgItemMessageW(dlg, ID_SORT, CB_SETCURSEL, (WPARAM)(b->sort >= 0 ? b->sort : COL_TIME), 0);
    set_check(ID_DESC, b->desc);
    loading = false;
}

static void ob_store(void)
{
    int i = list_sel();
    if (loading || i < 0 || i >= nwb) return;
    Bookmark *b = &wb_[i];
    b_free(b);
    b->name = text_of(ID_NAME);
    b->search = is_checked(ID_C_SEARCH) ? text_of(ID_SEARCH) : NULL;
    int f = combo_sel(ID_FILTER), k = combo_sel(ID_SORT);
    b->filter = !is_checked(ID_C_FILTER) || f < 0 ? NULL : f < bs->nfilters ? wdup(bs->filters[f].name) : ob_gone ? wdup(ob_gone) : NULL;
    b->sort = is_checked(ID_C_SORT) && k >= 0 ? k : -1;
    b->desc = is_checked(ID_DESC);
    list_rename(i, b->name);
}

static void ob_save(int open)
{
    // a bookmark whose name was cleared is not deleted unseen (Delete is the way to remove one)
    for (int i = 0; i < nwb; i++)
        if (blank(wb_[i].name))
        {
            list_select(i); ob_load(); SetFocus(item(ID_NAME));
            MessageBoxW(dlg, L"This bookmark has no name. Give it one, or use Delete to remove it.", L"Organize bookmarks", MB_OK | MB_ICONWARNING);
            return;
        }
    int go = -1, n = 0;
    Bookmark *keep = xmalloc(((size_t)nwb + 1) * sizeof(*keep));
    for (int i = 0; i < nwb; i++)
        if (!blank(wb_[i].name)) { if (i == open) go = n; keep[n++] = b_copy(&wb_[i]); }
    if (save_bookmarks(keep, n)) { b_saved = done = true; b_go = go; }
    else { for (int i = 0; i < n; i++) b_free(&keep[i]); xfree(keep); }
}

static void ob_command(int id, int code)
{
    int i = list_sel();
    switch (id)
    {
    case ID_LIST:
        if (code == LBN_SELCHANGE && !loading) ob_load();
        if (code == LBN_DBLCLK && i >= 0) ob_save(i);
        break;
    case ID_NAME: case ID_SEARCH: if (code == EN_CHANGE) ob_store(); break;
    case ID_FILTER: case ID_SORT: if (code == CBN_SELCHANGE) ob_store(); break;
    case ID_C_SEARCH: case ID_C_FILTER: case ID_C_SORT: case ID_DESC: if (code == BN_CLICKED) ob_store(); break;
    case ID_OPEN: if (i >= 0) ob_save(i); break;
    case ID_DELETE: if (i >= 0 && i < nwb) { b_free(&wb_[i]); memmove(wb_ + i, wb_ + i + 1, (size_t)(nwb - i - 1) * sizeof(*wb_)); nwb--; ob_fill(); ob_load(); } break;
    case ID_UP: if (i > 0) { swap_items(wb_, sizeof(*wb_), i, i - 1); ob_fill(); list_select(i - 1); ob_load(); } break;
    case ID_DOWN: if (i >= 0 && i + 1 < nwb) { swap_items(wb_, sizeof(*wb_), i, i + 1); ob_fill(); list_select(i + 1); ob_load(); } break;
    case IDOK: ob_save(-1); break;
    case IDCANCEL: done = true; break;
    }
}

bool dlg_bookmarks(HWND owner, const Theme *t, AppSettings *s, int *open)
{
    th = t; bs = s; b_saved = false; b_go = -1;
    nwb = s->nbookmarks;
    wb_ = xcalloc((size_t)nwb + 1, sizeof(*wb_));
    for (int i = 0; i < nwb; i++) wb_[i] = b_copy(&s->bookmarks[i]);
    open_window(owner, L"Organize bookmarks", 680, 340);
    add(L"LISTBOX", L"", WS_BORDER | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_TABSTOP, 10, 10, 190, 220, ID_LIST);
    button(L"Open", 10, 236, 92, ID_OPEN); button(L"Delete", 108, 236, 92, ID_DELETE);
    button(L"Up", 10, 268, 92, ID_UP); button(L"Down", 108, 268, 92, ID_DOWN);
    int x = 216;
    label(L"Name", x, 10, 380); HWND name = edit(L"", x, 30, 440, ID_NAME);
    check(L"Search", false, x, 62, 200, ID_C_SEARCH); edit(L"", x, 86, 440, ID_SEARCH);
    check(L"Filter", false, x, 118, 200, ID_C_FILTER);
    const wchar_t **fn = xmalloc(((size_t)s->nfilters + 1) * sizeof(wchar_t *));
    for (int k = 0; k < s->nfilters; k++) fn[k] = s->filters[k].name;
    combo(x, 142, 240, ID_FILTER, fn, s->nfilters);
    xfree(fn);
    check(L"Sort", false, x, 174, 200, ID_C_SORT);
    const wchar_t *sl[COL_COUNT];
    for (int k = 0; k < COL_COUNT; k++) sl[k] = column_label(k);
    combo(x, 198, 240, ID_SORT, sl, COL_COUNT);
    check(L"Descending", false, x + 250, 200, 120, ID_DESC);
    if (nwb == 0) dim_label(L"No bookmarks yet. Use Bookmarks > Add to bookmarks (Ctrl+D).", x, 240, 440, 20);
    button(L"OK", 10, 304, 84, IDOK); button(L"Cancel", 102, 304, 84, IDCANCEL);
    on_command = ob_command;
    ob_fill(); ob_load();
    run_modal(owner, name);
    for (int i = 0; i < nwb; i++) b_free(&wb_[i]);
    xfree(wb_); wb_ = NULL; nwb = 0;
    *open = b_go;
    return b_saved;
}

// ------------------------------------------------------------------ history

static HistItem **hh; static int *hn;
static AppSettings *hs;
static wchar_t *h_pick;

static void h_fill(void)
{
    HWND lv = item(ID_LV);
    wchar_t *needle = text_of(ID_HFILTER);
    _wcslwr(needle);
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(lv);
    int row = 0;
    for (int i = 0; i < *hn; i++)
    {
        const HistItem *h = &(*hh)[i];
        if (needle[0])
        {
            wchar_t *low = wdup(h->search);
            _wcslwr(low);
            bool hit = wcsstr(low, needle) != NULL;
            xfree(low);
            if (!hit) continue;
        }
        LVITEMW it = { LVIF_TEXT | LVIF_PARAM };
        it.iItem = row; it.pszText = h->search; it.lParam = i;
        ListView_InsertItem(lv, &it);
        wchar_t cnt[16], last[40];
        swprintf(cnt, 16, L"%d", h->count);
        evt_format_time(h->last * 10000000LL + FILETIME_UNIX_EPOCH, last, 40);
        ListView_SetItemText(lv, row, 1, cnt);
        ListView_SetItemText(lv, row, 2, last);
        row++;
    }
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv, NULL, TRUE);
    xfree(needle);
}

static void h_choose(void)
{
    HWND lv = item(ID_LV);
    int r = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    if (r < 0) return;
    LVITEMW it = { LVIF_PARAM }; it.iItem = r;
    ListView_GetItem(lv, &it);
    h_pick = wdup((*hh)[it.lParam].search);
    done = true;
}

static void h_command(int id, int code)
{
    switch (id)
    {
    case ID_HFILTER: if (code == EN_CHANGE) h_fill(); break;
    case ID_KEEP: if (code == BN_CLICKED) { hs->history_enabled = is_checked(ID_KEEP); save_settings(hs); } break;
    case ID_CLEAR: history_clear(hh, hn); history_save(NULL, 0); h_fill(); break;
    case IDOK:
        // Enter on a row, or in the filter box: the row chosen (the first one shown when none is)
        if (GetFocus() == item(ID_HFILTER) && ListView_GetNextItem(item(ID_LV), -1, LVNI_SELECTED) < 0)
            ListView_SetItemState(item(ID_LV), 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        if (GetFocus() == item(ID_LV) || GetFocus() == item(ID_HFILTER)) h_choose();
        break;
    case IDCANCEL: done = true; break;
    }
}

static LRESULT h_notify(NMHDR *n)
{
    if (n->idFrom == ID_LV && n->code == NM_DBLCLK) h_choose();
    return 0;
}

wchar_t *dlg_history(HWND owner, const Theme *t, AppSettings *s, HistItem **h, int *n)
{
    th = t; hs = s; hh = h; hn = n; h_pick = NULL;
    open_window(owner, L"Search history", 560, 420);
    check(L"Keep search history", s->history_enabled, 10, 10, 200, ID_KEEP);
    button(L"Clear", 216, 6, 84, ID_CLEAR);
    HWND f = edit(L"", 10, 42, 540, ID_HFILTER);
    SetWindowSubclass(f, down_to_list, 0, ID_LV);   // Down goes to the searches
    SendMessageW(f, EM_SETCUEBANNER, TRUE, (LPARAM)L"Filter history");
    HWND lv = add(WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_BORDER | WS_TABSTOP, 10, 72, 540, 338, ID_LV);
    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    list_dark(lv);
    lv_column(lv, 0, L"Search", 320, false); lv_column(lv, 1, L"Count", 60, true); lv_column(lv, 2, L"Last used", 140, false);
    on_command = h_command; on_notify = h_notify;
    h_fill();
    run_modal(owner, f);
    return h_pick;
}

// ------------------------------------------------------------------ search syntax (stays open beside the main window)

static const wchar_t *const Syntax[][2] = {
    { L"#Operators" }, { L"space", L"AND: every term must match" }, { L"|", L"OR (binds tighter than AND: a b|c = a and (b or c)); also OR" },
    { L"!", L"NOT; also NOT" }, { L"< >  ( )", L"Grouping" }, { L"\" \"", L"An exact phrase" },
    { L"#Wildcards" }, { L"*", L"Zero or more characters" }, { L"?", L"One character" },
    { L"#Plain words" }, { L"word", L"Found in the message, source, log, task, event data, computer or user" },
    { L"4625", L"A number up to 65535 also finds that event ID" },
    { L"critical 41", L"A level's name also finds that level: the critical events with ID 41 (and texts with both words)" },
    { L"level:critical id:41", L"Only the critical events with ID 41" },
    { L"#Fields" }, { L"id: eventid:", L"Event ID: id:4624  id:4624;4625  id:4624-4634  id:>4000" },
    { L"level:", L"critical, error, warning, information, verbose (or 1-5): level:critical;error" },
    { L"source: provider:", L"The event's source: source:kernel-power" }, { L"log: channel:", L"The log: log:system  log:powershell" },
    { L"msg: message:", L"Only in the message" }, { L"data:", L"Only in the event data" }, { L"task:", L"Task category" },
    { L"user: computer:", L"The account (DOMAIN\\user), the computer" }, { L"pid: record:", L"Process ID, record number" },
    { L"date: time: dm:", L"When it was logged (see below)" },
    { L"#Lists and modifiers" }, { L"a;b;c", L"Any of them: id:41;6008  source:disk;ntfs" },
    { L"case: nocase:", L"Match case" }, { L"ww: noww:", L"Match whole words (words and phrases; not wildcards or regex)" }, { L"diacritics:", L"Match diacritical marks" },
    { L"regex:", L"A regular expression: regex:\"fail(ed|ure)\"" },
    { L"regex escapes", L"\\d \\w \\s (and \\D \\W \\S, not inside [ ]), \\b \\B, \\n \\t \\r \\f \\v \\0, \\ before a symbol; others (\\p{L}, \\x41, [[:alpha:]]) are errors" }, { L"case:<a b>", L"A modifier applies to a whole group" },
    { L"count:<n>", L"At most n results (n a whole number from 1)" },
    { L"error OR   (disk !)", L"An operator with nothing after it yet is left out while you type; at most 4096 words" },
    { L"#Fast searches" }, { L"id: level: source: log: date:", L"Fields of their own: instant, whatever the size of the index" },
    { L"words, phrases, wildcards", L"Searched in the text on every core of the processor" },
    { L"regex:\"fail(ed|ure)\"", L"Quicker with a fixed word in it: only texts with \"fail\" are tried" },
    { L"regex:\"error|warning\"", L"Each alternative with a fixed word: only texts with one of them are tried" },
    { L"regex:\"\\d+\"  regex:\"x|error\"", L"No fixed word of 2 letters or more: every text is tried (slower)" },
    { L"regex:\"(.*)*x\"", L"A repeat inside a repeat: stopped after a few seconds, the results incomplete (red status)" },
    { L"#Macros (filters)" }, { L"errors: warnings: crash: bsod: boot:", L"Built-in filters; add your own in Organize filters" },
    { L"logon: logonfail: services: updates:", L"" }, { L"installs: ps: disk: net:", L"" },
    { L"crash:notepad", L"A macro with a value: both must match" },
    { L"#Date syntax" }, { L"today yesterday", L"" }, { L"last|this + year|month|week", L"date:lastweek  date:thismonth" },
    { L"past|last + <n> + unit", L"date:past3days  date:last2hours  date:past30minutes" },
    { L"YYYY[-MM[-DD[Thh[:mm[:ss]]]]]", L"date:2026-12  date:2026-12-16T14" }, { L"start..end", L"date:2026-12-01..2026-12-16" },
    { L"<  <=  >  >=", L"date:>2026-12-16T14:00" }, { L"january … december, monday … sunday", L"That month of this year, that day of this week" },
    { L"#Search options (Search menu)" }, { L"Ctrl+I", L"Match case" }, { L"Ctrl+B", L"Match whole word" },
    { L"Ctrl+M", L"Match diacritics (off: cafe finds café)" }, { L"Ctrl+R", L"Enable regex: each word is a regular expression; quote one with spaces or | in it: \"fail(ed|ure)\"" },
    { L"#Keys" }, { L"↑ ↓ PgUp PgDn", L"Select" }, { L"Enter", L"Event Properties" }, { L"Ctrl+C / Ctrl+Shift+C", L"Copy the event / copy it as XML" },
    { L"Ctrl+1 … Ctrl+9", L"Sort by Level, Date and Time, Source, Event ID, Task Category, Log, User, Computer, Process ID" },
    { L"Ctrl+D / Ctrl+Shift+B", L"Add bookmark / organize bookmarks" }, { L"Ctrl+H, Alt+Left, Alt+Right", L"History, back, forward" },
    { L"Ctrl+Shift+F", L"Filter Current Log (advanced search)" }, { L"Ctrl+P  Ctrl+,", L"Settings" }, { L"F5", L"Update the index" },
    { L"Esc", L"Clear the search, then hide to the tray" },
};

static HWND syntax_wnd, syntax_lv;
static HFONT syntax_bold, syntax_mono;
static Theme syntax_th;

static LRESULT CALLBACK syntax_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_SIZE: MoveWindow(syntax_lv, 0, 0, LOWORD(lp), HIWORD(lp), TRUE); return 0;
    case WM_SETFOCUS: SetFocus(syntax_lv); return 0;
    case WM_NOTIFY:
    {
        NMHDR *n = (NMHDR *)lp;
        if (n->hwndFrom != syntax_lv) break;
        if (n->code == LVN_KEYDOWN && ((NMLVKEYDOWN *)lp)->wVKey == VK_ESCAPE) { DestroyWindow(h); return 0; }
        if (n->code != NM_CUSTOMDRAW) break;
        NMLVCUSTOMDRAW *cd = (NMLVCUSTOMDRAW *)lp;
        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        bool heading = cd->nmcd.lItemlParam == 1;
        cd->clrText = syntax_th.fg;
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT)
        {
            if (heading) { SelectObject(cd->nmcd.hdc, syntax_bold); return CDRF_NEWFONT; }
            return CDRF_NOTIFYSUBITEMDRAW;
        }
        if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM))
        {
            SelectObject(cd->nmcd.hdc, cd->iSubItem == 0 ? syntax_mono : syntax_th.font);
            return CDRF_NEWFONT;
        }
        return CDRF_DODEFAULT;
    }
    case WM_DESTROY:
        {   // closed while in use: the main window comes back active (its control gets the focus back)
            HWND o = GetWindow(h, GW_OWNER);
            if (o && (GetActiveWindow() == h || GetForegroundWindow() == h)) SetActiveWindow(o);
        }
        DeleteObject(syntax_bold); DeleteObject(syntax_mono);
        syntax_wnd = syntax_lv = NULL;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void dlg_syntax(HWND owner, const Theme *t)
{
    if (syntax_wnd) { ShowWindow(syntax_wnd, SW_SHOWNORMAL); SetForegroundWindow(syntax_wnd); return; }
    syntax_th = *t; th = &syntax_th;
    static bool registered;
    if (!registered)
    {
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc = syntax_proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = SYNTAX_CLASS;
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    DWORD style = WS_OVERLAPPEDWINDOW & ~WS_MAXIMIZEBOX & ~WS_MINIMIZEBOX;
    RECT r = { 0, 0, D(760), D(580) };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    int w = r.right - r.left, hgt = r.bottom - r.top;
    RECT orc; GetWindowRect(owner, &orc);
    syntax_wnd = CreateWindowExW(0, SYNTAX_CLASS, L"Search syntax", style,
                                 orc.left + (orc.right - orc.left - w) / 2, orc.top + (orc.bottom - orc.top - hgt) / 2, w, hgt,
                                 owner, NULL, GetModuleHandleW(NULL), NULL);
    BOOL on = t->dark;
    DwmSetWindowAttribute(syntax_wnd, 20, &on, sizeof(on));
    SendMessageW(syntax_wnd, WM_SETICON, ICON_SMALL, SendMessageW(owner, WM_GETICON, ICON_SMALL, 0));
    syntax_bold = font_like(0, true, NULL);
    syntax_mono = font_like(0, false, L"Consolas");
    RECT cr; GetClientRect(syntax_wnd, &cr);
    syntax_lv = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_NOCOLUMNHEADER | LVS_SINGLESEL,
                                0, 0, cr.right, cr.bottom, syntax_wnd, (HMENU)(INT_PTR)ID_LV, GetModuleHandleW(NULL), NULL);
    SendMessageW(syntax_lv, WM_SETFONT, (WPARAM)t->font, FALSE);
    ListView_SetExtendedListViewStyle(syntax_lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetBkColor(syntax_lv, t->bg); ListView_SetTextBkColor(syntax_lv, t->bg); ListView_SetTextColor(syntax_lv, t->fg);
    if (t->dark) SetWindowTheme(syntax_lv, L"DarkMode_Explorer", NULL);
    lv_column(syntax_lv, 0, L"", 300, false); lv_column(syntax_lv, 1, L"", 430, false);
    for (int k = 0; k < (int)(sizeof(Syntax) / sizeof(Syntax[0])); k++)
    {
        bool heading = Syntax[k][0][0] == '#' && !Syntax[k][1];
        LVITEMW it = { LVIF_TEXT | LVIF_PARAM };
        it.iItem = k; it.pszText = (wchar_t *)(heading ? Syntax[k][0] + 1 : Syntax[k][0]); it.lParam = heading;
        ListView_InsertItem(syntax_lv, &it);
        if (!heading) ListView_SetItemText(syntax_lv, k, 1, (wchar_t *)Syntax[k][1]);
    }
    // the descriptions as wide as the longest (a scroll bar when the window is narrower): none is cut off
    ListView_SetColumnWidth(syntax_lv, 1, LVSCW_AUTOSIZE);
    { int w430 = MulDiv(430, t->dpi, 96); if (ListView_GetColumnWidth(syntax_lv, 1) < w430) ListView_SetColumnWidth(syntax_lv, 1, w430); }
    ShowWindow(syntax_wnd, SW_SHOW);
}

// ------------------------------------------------------------------ Filter Current Log (Event Viewer's, as a search)

static const wchar_t *a_log;
static wchar_t *a_result;

static bool special(wchar_t c) { return c == ' ' || c == '\t' || c == '|' || c == '<' || c == '>' || c == '!' || c == '"' || c == ';'; }

// A value for field:value, quoted when it has a space or an operator.
static void value(WBuf *b, const wchar_t *v)
{
    bool q = false;
    for (const wchar_t *c = v; *c; c++) if (special(*c)) q = true;
    if (q) { wb_addc(b, '"'); for (const wchar_t *c = v; *c; c++) if (*c != '"') wb_addc(b, *c); wb_addc(b, '"'); }
    else wb_add(b, v);
}

static void part(WBuf *b, const wchar_t *s) { if (b->len) wb_addc(b, ' '); wb_add(b, s); }

// "a, b; c" as field:a;b;c (or each !field:x when negated).
static void list_field(WBuf *out, const wchar_t *field, int id)
{
    wchar_t *t = text_of(id);
    WBuf b; wb_init(&b);
    int n = 0;
    wchar_t *ctx = NULL;
    for (wchar_t *w = wcstok(t, L",;", &ctx); w; w = wcstok(NULL, L",;", &ctx))
    {
        wchar_t *v = trim_dup(w);
        if (v[0]) { if (n++) wb_addc(&b, ';'); value(&b, v); }
        xfree(v);
    }
    if (n) { WBuf f; wb_init(&f); wb_add(&f, field); wb_addc(&f, ':'); wb_add(&f, b.s); part(out, f.s); wb_free(&f); }
    wb_free(&b); xfree(t);
}

// Event IDs as Event Viewer takes them: 1,3,5-99,-76 (a minus first excludes).
static void ids_field(WBuf *out)
{
    wchar_t *t = text_of(ID_IDS);
    WBuf in, ex; wb_init(&in); wb_init(&ex);
    wchar_t *ctx = NULL;
    for (wchar_t *w = wcstok(t, L",; ", &ctx); w; w = wcstok(NULL, L",; ", &ctx))
    {
        if (w[0] == '-' && w[1]) { if (ex.len) wb_addc(&ex, ';'); wb_add(&ex, w + 1); }
        else if (w[0]) { if (in.len) wb_addc(&in, ';'); wb_add(&in, w); }
    }
    WBuf f; wb_init(&f);
    if (in.len) { wb_add(&f, L"id:"); wb_add(&f, in.s); part(out, f.s); wb_clear(&f); }
    if (ex.len) { wb_add(&f, L"!id:"); wb_add(&f, ex.s); part(out, f.s); }
    wb_free(&f); wb_free(&in); wb_free(&ex); xfree(t);
}

static void words(WBuf *out, int id, const wchar_t *prefix, const wchar_t *sep)
{
    wchar_t *t = text_of(id);
    WBuf b; wb_init(&b);
    int n = 0;
    wchar_t *ctx = NULL;
    for (wchar_t *w = wcstok(t, L" \t", &ctx); w; w = wcstok(NULL, L" \t", &ctx))
    {
        if (n++) wb_add(&b, sep);
        wb_add(&b, prefix); value(&b, w);
    }
    if (n > 1 && !wcscmp(sep, L"|")) { WBuf g; wb_init(&g); wb_addc(&g, '<'); wb_add(&g, b.s); wb_addc(&g, '>'); part(out, g.s); wb_free(&g); }
    else if (n) part(out, b.s);
    wb_free(&b); xfree(t);
}

static const wchar_t *const Logged[] = { L"Any time", L"Last hour", L"Last 12 hours", L"Last 24 hours", L"Last 7 days", L"Last 30 days", L"Custom range…" };

static wchar_t *a_build(void)
{
    WBuf b; wb_init(&b);
    int lg = combo_sel(ID_LOGGED);
    static const wchar_t *const LoggedQ[] = { NULL, L"date:past1hour", L"date:past12hours", L"date:past24hours", L"date:past7days", L"date:past30days" };
    if (lg > 0 && lg < 6) part(&b, LoggedQ[lg]);
    if (lg == 6)
    {
        wchar_t *f = text_of(ID_FROM), *t = text_of(ID_TO), *ft = trim_dup(f), *tt = trim_dup(t);
        WBuf d; wb_init(&d);
        if (ft[0] && tt[0]) { wb_add(&d, L"date:"); wb_add(&d, ft); wb_add(&d, L".."); wb_add(&d, tt); }
        else if (ft[0]) { wb_add(&d, L"date:>="); wb_add(&d, ft); }
        else if (tt[0]) { wb_add(&d, L"date:<="); wb_add(&d, tt); }
        if (d.len) part(&b, d.s);
        wb_free(&d); xfree(f); xfree(t); xfree(ft); xfree(tt);
    }
    static const wchar_t *const Lv[] = { L"critical", L"error", L"warning", L"information", L"verbose" };
    WBuf l; wb_init(&l);
    int nl = 0;
    for (int k = 0; k < 5; k++) if (is_checked(ID_L_CRIT + k)) { if (nl++) wb_addc(&l, ';'); wb_add(&l, Lv[k]); }
    if (nl && nl < 5) { WBuf f; wb_init(&f); wb_add(&f, L"level:"); wb_add(&f, l.s); part(&b, f.s); wb_free(&f); }
    wb_free(&l);
    if (a_log && is_checked(ID_LOGONLY)) { WBuf f; wb_init(&f); wb_add(&f, L"log:"); value(&f, a_log); part(&b, f.s); wb_free(&f); }
    list_field(&b, L"source", ID_SOURCE);
    ids_field(&b);
    list_field(&b, L"task", ID_TASK);
    list_field(&b, L"user", ID_USER);
    list_field(&b, L"computer", ID_COMPUTER);
    words(&b, ID_ALL, L"", L" ");
    wchar_t *ph = text_of(ID_PHRASE), *pt = trim_dup(ph);
    if (pt[0]) { WBuf f; wb_init(&f); wb_addc(&f, '"'); for (wchar_t *c = pt; *c; c++) if (*c != '"') wb_addc(&f, *c); wb_addc(&f, '"'); part(&b, f.s); wb_free(&f); }
    xfree(ph); xfree(pt);
    words(&b, ID_ANY, L"", L"|");
    words(&b, ID_NONE, L"!", L" ");
    return b.s;
}

static void a_update(void)
{
    if (loading) return;
    bool custom = combo_sel(ID_LOGGED) == 6;
    EnableWindow(item(ID_FROM), custom); EnableWindow(item(ID_TO), custom);
    wchar_t *q = a_build();
    SetDlgItemTextW(dlg, ID_PREVIEW, q);
    wchar_t err[300]; SearchOptions none = { 0 };
    Query *qq = query_parse(q, none, err, 300);
    SetDlgItemTextW(dlg, ID_ERR, qq ? L"" : err);
    query_free(qq);
    xfree(q);
}

static void a_command(int id, int code)
{
    switch (id)
    {
    case IDOK:
        a_update();
        if (GetWindowTextLengthW(item(ID_ERR)) > 0)   // in red: not applied (as Add to filters)
        { MessageBeep(MB_ICONWARNING); SetFocus(item(IDOK)); break; }
        a_result = a_build(); done = true; break;
    case IDCANCEL: done = true; break;
    case ID_CLEAR:
        loading = true;
        for (int k = ID_FROM; k <= ID_COMPUTER; k++) if (k != ID_L_CRIT && k != ID_L_ERR && k != ID_L_WARN && k != ID_L_INFO && k != ID_L_VERB) SetDlgItemTextW(dlg, k, L"");
        for (int k = ID_ALL; k <= ID_NONE; k++) SetDlgItemTextW(dlg, k, L"");
        for (int k = 0; k < 5; k++) set_check(ID_L_CRIT + k, false);
        SendDlgItemMessageW(dlg, ID_LOGGED, CB_SETCURSEL, 0, 0);
        loading = false;
        a_update();
        break;
    case ID_LOGGED: if (code == CBN_SELCHANGE) a_update(); break;
    case ID_PREVIEW: break;   // a_update writes it
    default:
        if (code == EN_CHANGE || code == BN_CLICKED) a_update();
    }
}

wchar_t *dlg_advanced(HWND owner, const Theme *t, const wchar_t *log)
{
    th = t; a_log = log; a_result = NULL;
    open_window(owner, L"Filter Current Log", 600, 560);
    int x = 12, lw = 130, ex = 150, ew = 436;
    label(L"Logged:", x, 16, lw); combo(ex, 12, 200, ID_LOGGED, Logged, 7);
    label(L"From / to:", x, 48, lw); edit(L"", ex, 44, 140, ID_FROM); edit(L"", ex + 150, 44, 140, ID_TO);
    SendMessageW(item(ID_FROM), EM_SETCUEBANNER, TRUE, (LPARAM)L"from: 2026-12-16");
    SendMessageW(item(ID_TO), EM_SETCUEBANNER, TRUE, (LPARAM)L"to: 2026-12-16T14:30");
    label(L"Event level:", x, 82, lw);
    static const wchar_t *const Lv[] = { L"Critical", L"Error", L"Warning", L"Information", L"Verbose" };
    for (int k = 0; k < 5; k++) check(Lv[k], false, ex + (k % 3) * 140, 80 + (k / 3) * 24, 130, ID_L_CRIT + k);
    if (log)
    {
        WBuf l; wb_init(&l); wb_add(&l, L"Only the log "); wb_add(&l, log);
        check(l.s, true, ex, 132, ew, ID_LOGONLY);
        wb_free(&l);
    }
    label(L"Event sources:", x, 166, lw); edit(L"", ex, 162, ew, ID_SOURCE);
    label(L"Event IDs:", x, 200, lw); edit(L"", ex, 196, ew, ID_IDS);
    dim_label(L"IDs and ranges, separated by commas; a minus first excludes: 1,3,5-99,-76", ex, 222, ew, 20);
    label(L"Task category:", x, 250, lw); edit(L"", ex, 246, ew, ID_TASK);
    label(L"User:", x, 284, lw); edit(L"", ex, 280, ew, ID_USER);
    label(L"Computer(s):", x, 318, lw); edit(L"", ex, 314, ew, ID_COMPUTER);
    bold_label(L"Words (message, source, data…)", x, 352, 400);
    label(L"All these words:", x, 378, lw); edit(L"", ex, 374, ew, ID_ALL);
    label(L"This exact phrase:", x, 410, lw); edit(L"", ex, 406, ew, ID_PHRASE);
    label(L"Any of these:", x, 442, lw); edit(L"", ex, 438, ew, ID_ANY);
    label(L"None of these:", x, 474, lw); edit(L"", ex, 470, ew, ID_NONE);
    add(L"EDIT", L"", ES_READONLY | ES_AUTOHSCROLL, x, 504, 576, 20, ID_PREVIEW);
    add(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 300, 530, 290, 20, ID_ERR);
    button(L"OK", x, 526, 84, IDOK); button(L"Cancel", x + 92, 526, 84, IDCANCEL); button(L"Clear", x + 184, 526, 84, ID_CLEAR);
    on_command = a_command;
    a_update();
    run_modal(owner, item(ID_LOGGED));
    return a_result;
}

// ------------------------------------------------------------------ Settings

static AppSettings *ss;
static int s_action;
static bool s_saved;


static void s_command(int id, int code)
{
    (void)code;
    if (id == IDCANCEL) { done = true; return; }
    if (id == ID_REBUILD && MessageBoxW(dlg, L"Save these settings and read every log again from the start? The index is searchable meanwhile.",
                                        L"Rebuild the index", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return;   // as File > Rebuild asks
    if (id == ID_REBUILD || id == ID_ADMIN) { s_action = id == ID_REBUILD ? 1 : 2; }
    if (id != IDOK && id != ID_REBUILD && id != ID_ADMIN) return;
    AppSettings w = *ss;
    w.theme = combo_sel(ID_THEME);
    wchar_t *days = text_of(ID_KEEPDAYS);
    // a whole number only: 1.5 or 12abc is refused (it was read as 1 or 12, and the index lost its older events)
    wchar_t *end = NULL; long d = wcstol(days, &end, 10);
    bool whole = end != days && (!*end || iswspace(*end));
    for (const wchar_t *c = end; whole && *c; c++) whole = iswspace(*c) != 0;
    xfree(days);
    if (!whole || d < 1 || d > 3650) { SetDlgItemTextW(dlg, ID_ERR, L"Keep events: from 1 to 3650 days."); s_action = 0; return; }
    w.retention_days = d;
    w.close_to_tray = is_checked(ID_TRAY); w.start_hidden = is_checked(ID_HIDDEN); w.history_enabled = is_checked(ID_KEEP);
    w.hotkey_enabled = is_checked(ID_HOTKEY_ON);
    wchar_t *hk = text_of(ID_HOTKEY);
    UINT mods, vk;
    if (w.hotkey_enabled && !parse_hotkey(hk, &mods, &vk)) { SetDlgItemTextW(dlg, ID_ERR, L"The hotkey is not valid: e.g. control+alt+E."); xfree(hk); s_action = 0; return; }
    wcsncpy_s(w.hotkey, 64, hk, _TRUNCATE); xfree(hk);
    parse_hotkey(w.hotkey, &w.hotkey_mods, &w.hotkey_vk);
    for (int c = COL_FIXED; c < COL_COUNT; c++) w.columns[c] = is_checked(ID_COL0 + c);
    if (!save_settings(&w)) { s_action = 0; return; }
    *ss = w;
    s_saved = done = true;
}

bool dlg_settings(HWND owner, const Theme *t, AppSettings *s, const wchar_t *index_path, int *action)
{
    th = t; ss = s; s_action = 0; s_saved = false;
    open_window(owner, L"Settings", 560, 470);
    int x = 12, ex = 190;
    bold_label(L"General", x, 10, 300);
    const wchar_t *names[64]; int nt = theme_count() < 64 ? theme_count() : 64;
    for (int k = 0; k < nt; k++) names[k] = theme_name(k);
    label(L"Theme:", x, 38, 170); combo(ex, 34, 200, ID_THEME, names, nt);
    SendDlgItemMessageW(dlg, ID_THEME, CB_SETCURSEL, (WPARAM)s->theme, 0);
    check(L"Close to the notification area (tray)", s->close_to_tray, x, 68, 400, ID_TRAY);
    check(L"Start hidden (in the tray)", s->start_hidden, x, 92, 400, ID_HIDDEN);
    check(L"Keep search history", s->history_enabled, x, 116, 400, ID_KEEP);
    check(L"Hotkey that shows the window:", s->hotkey_enabled, x, 140, 240, ID_HOTKEY_ON); edit(s->hotkey, 260, 139, 170, ID_HOTKEY);
    bold_label(L"Columns shown", x, 176, 300);
    for (int c = COL_FIXED; c < COL_COUNT; c++) check(column_label(c), s->columns[c], x + ((c - COL_FIXED) % 3) * 170, 198 + ((c - COL_FIXED) / 3) * 24, 160, ID_COL0 + c);
    bold_label(L"Index", x, 260, 300);
    wchar_t days[16]; swprintf(days, 16, L"%d", s->retention_days);
    label(L"Keep events of the last", x, 288, 170); add(L"EDIT", days, WS_BORDER | ES_NUMBER | WS_TABSTOP, ex, 284, 60, 24, ID_KEEPDAYS); label(L"days", ex + 68, 288, 60);
    WBuf b; wb_init(&b); wb_add(&b, L"The index: "); wb_add(&b, index_path);
    wb_add(&b, L"\nIt is readable by this user and administrators only: it may hold the Security log's events.");
    dim_label(b.s, x, 316, 536, 52);
    wb_free(&b);
    button(L"Rebuild the index", x, 372, 170, ID_REBUILD);
    HWND admin = button(L"Restart as administrator", x + 180, 372, 200, ID_ADMIN);
    SendMessageW(admin, BCM_SETSHIELD, 0, TRUE);
    dim_label(L"Administrator rights let the index include the Security log.", x + 390, 368, 160, 40);
    add(L"STATIC", L"", SS_LEFT | SS_NOPREFIX, 200, 436, 350, 24, ID_ERR);
    button(L"OK", x, 432, 84, IDOK); button(L"Cancel", x + 92, 432, 84, IDCANCEL);
    on_command = s_command;
    run_modal(owner, item(ID_THEME));
    *action = s_saved ? s_action : 0;
    return s_saved;
}

// ------------------------------------------------------------------ Event Properties

static int e_k;
static EventGetter e_get;
static wchar_t *e_text, *e_xml;

static void e_show(void)
{
    SetDlgItemTextW(dlg, ID_TEXT, TabCtrl_GetCurSel(item(ID_TABS)) == 1 ? e_xml : e_text);
}

static bool e_load(int k)
{
    wchar_t *title = NULL, *text = NULL, *xml = NULL;
    if (!e_get(k, &title, &text, &xml)) return false;
    xfree(e_text); xfree(e_xml);
    e_text = text; e_xml = xml; e_k = k;
    SetWindowTextW(dlg, title);
    xfree(title);
    e_show();
    return true;
}

static void e_copy(void)
{
    const wchar_t *s = TabCtrl_GetCurSel(item(ID_TABS)) == 1 ? e_xml : e_text;
    if (!s || !OpenClipboard(dlg)) return;
    EmptyClipboard();
    size_t bytes = (wcslen(s) + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    void *p = g ? GlobalLock(g) : NULL;
    if (p) { memcpy(p, s, bytes); GlobalUnlock(g); if (!SetClipboardData(CF_UNICODETEXT, g)) GlobalFree(g); }
    else if (g) GlobalFree(g);
    CloseClipboard();
}

static void e_command(int id, int code)
{
    (void)code;
    switch (id)
    {
    case ID_PREV: e_load(e_k - 1); break;
    case ID_NEXT: e_load(e_k + 1); break;
    case ID_COPY: e_copy(); break;
    case IDOK: case IDCANCEL: done = true; break;
    }
}

static LRESULT e_notify(NMHDR *n)
{
    if (n->idFrom == ID_TABS && n->code == TCN_SELCHANGE) e_show();
    return 0;
}

// The tab control of Event Properties on a dark theme: the tabs drawn here (the system draws them light).
static LRESULT CALLBACK dark_tabs(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)id; (void)ref;
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT)
    {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        FillRect(dc, &rc, th->bg_brush);
        HBRUSH line = CreateSolidBrush(th->dim), acc = CreateSolidBrush(th->accent);
        HGDIOBJ of = SelectObject(dc, th->font);
        SetBkMode(dc, TRANSPARENT);
        int sel = TabCtrl_GetCurSel(h), n = TabCtrl_GetItemCount(h);
        RECT body = rc; TabCtrl_AdjustRect(h, FALSE, &body);
        InflateRect(&body, 2, 2);
        FrameRect(dc, &body, line);
        for (int k = 0; k < n; k++)
        {
            RECT r; TabCtrl_GetItemRect(h, k, &r);
            wchar_t t[64] = L""; TCITEMW ti = { TCIF_TEXT }; ti.pszText = t; ti.cchTextMax = 64; TabCtrl_GetItem(h, k, &ti);
            if (k == sel)
            {
                FillRect(dc, &r, th->edit_brush);
                RECT u = { r.left, r.bottom - 2, r.right, r.bottom }; FillRect(dc, &u, acc);
            }
            SetTextColor(dc, k == sel ? th->fg : th->dim);
            DrawTextW(dc, t, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        SelectObject(dc, of);
        DeleteObject(line); DeleteObject(acc);
        EndPaint(h, &ps);
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, dark_tabs, 0);
    return DefSubclassProc(h, msg, wp, lp);
}

static bool e_open;

void dlg_event_nav(bool prev, bool next)
{
    if (!e_open || !dlg) return;
    HWND f = GetFocus();
    EnableWindow(item(ID_PREV), prev); EnableWindow(item(ID_NEXT), next);
    if (f && !IsWindowEnabled(f)) SetFocus(item(ID_TEXT));   // the button pressed to the end: the focus is not lost
}

bool dlg_event_retitle(const wchar_t *title)
{
    if (!e_open || !dlg) return false;
    SetWindowTextW(dlg, title);
    return true;
}

void dlg_event(HWND owner, const Theme *t, int k, EventGetter get)
{
    th = t; e_get = get; e_text = e_xml = NULL;
    open_window(owner, L"Event Properties", 720, 540);
    HWND tabs = add(WC_TABCONTROLW, L"", WS_CLIPSIBLINGS | WS_TABSTOP, 10, 8, 700, 478, ID_TABS);
    TCITEMW ti = { TCIF_TEXT };
    ti.pszText = L"General"; TabCtrl_InsertItem(tabs, 0, &ti);
    ti.pszText = L"Details"; TabCtrl_InsertItem(tabs, 1, &ti);
    if (t->dark) { SetWindowTheme(tabs, L"", L""); SetWindowSubclass(tabs, dark_tabs, 0, 0); }
    HWND text = add(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | WS_TABSTOP, 18, 40, 684, 438, ID_TEXT);   // wraps long lines
    SetWindowPos(text, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    button(L"Previous (Ctrl+↑)", 10, 500, 130, ID_PREV); button(L"Next (Ctrl+↓)", 148, 500, 130, ID_NEXT);
    button(L"Copy", 286, 500, 90, ID_COPY);
    button(L"Close", 620, 500, 90, IDCANCEL);
    on_command = e_command; on_notify = e_notify;
    e_open = true;   // so that the first event greys Previous or Next too
    if (!e_load(k)) { e_open = false; DestroyWindow(dlg); dlg = NULL; DeleteObject(bold_font); DeleteObject(mono_font); return; }
    step_keys = true;
    run_modal(owner, text);
    e_open = false;
    xfree(e_text); xfree(e_xml); e_text = e_xml = NULL;
}

// ------------------------------------------------------------------ a text, read-only

static void (*t_button)(int k);
#define ID_TBUTTON 900

static void t_command(int id, int code)
{
    (void)code;
    if (id == IDOK || id == IDCANCEL) done = true;
    else if (id >= ID_TBUTTON && id < ID_TBUTTON + 8 && t_button) t_button(id - ID_TBUTTON);
}

void dlg_text(HWND owner, const Theme *t, const wchar_t *title, const wchar_t *body) { dlg_text_ex(owner, t, title, body, NULL, 0, NULL, 640, 440); }

// A text with buttons of its own (on the left of Close); a button calls on_button with its number.
void dlg_text_ex(HWND owner, const Theme *t, const wchar_t *title, const wchar_t *body, const wchar_t *const *buttons, int nbuttons, void (*on_button)(int k), int w, int h)
{
    th = t; t_button = on_button;
    open_window(owner, title, w, h);
    for (int k = 0; k < nbuttons && k < 8; k++) button(buttons[k], 10 + k * 128, h - 38, 120, ID_TBUTTON + k);
    HWND e = add(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | WS_TABSTOP, 10, 10, w - 20, h - 60, ID_TEXT);
    SendMessageW(e, WM_SETFONT, (WPARAM)mono_font, FALSE);
    WBuf b; wb_init(&b);
    for (const wchar_t *c = body; *c; c++) { if (*c == '\n' && (c == body || c[-1] != '\r')) wb_addc(&b, '\r'); wb_addc(&b, *c); }
    SetWindowTextW(e, b.s);
    wb_free(&b);
    button(L"Close", w - 94, h - 38, 84, IDOK);
    on_command = t_command;
    run_modal(owner, item(IDOK));
    t_button = NULL;
}

// ------------------------------------------------------------------ About

void dlg_about(HWND owner, const Theme *t, const wchar_t *index_path, int64_t events, int logs)
{
    th = t;
    open_window(owner, L"About QuickEventSearch", 480, 290);
    HWND big = label(L"QuickEventSearch", 20, 18, 440);
    HFONT title = font_like(16, true, NULL);
    SendMessageW(big, WM_SETFONT, (WPARAM)title, FALSE);
    MoveWindow(big, D(20), D(14), D(440), D(34), FALSE);
    wchar_t v[600];
    swprintf(v, 600, L"Version %ls\n\nInstant search in the Windows event logs, with Event Viewer's layout and QuickSearch's search box.\n\n"
                     L"Made by Alexandru Gabriel Vasile.\n\n%lld events of %d logs indexed.",
             QES_VERSION_SHORT, (long long)events, logs);
    add(L"STATIC", v, SS_LEFT | SS_NOPREFIX, 20, 56, 440, 150, 0);
    wchar_t ip[MAX_PATH + 16]; swprintf(ip, MAX_PATH + 16, L"Index: %ls", index_path);
    add(L"STATIC", ip, SS_LEFT | SS_NOPREFIX | SS_PATHELLIPSIS, 20, 212, 440, 20, 0);   // a long path: "…" in its middle
    button(L"OK", 376, 250, 84, IDOK);
    on_command = t_command;
    run_modal(owner, item(IDOK));
    DeleteObject(title);
}
