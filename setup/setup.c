// QuickEventSearch-Setup.exe: a one-file installer with QuickEventSearch.exe, the uninstaller, the icon and the user guide
// inside (resources). Built a second time with UNINSTALLER defined as QuickEventSearch-Uninstall.exe (no program inside).
// Both run as administrator (setup.manifest). Taken from QuickSearchN's setup.
//   QuickEventSearch-Setup.exe                          window (Install / Update / Uninstall, install folder)
//   QuickEventSearch-Setup.exe /install /quiet          no window
//       [/dir:"<folder>"] [/ignoreprerequisites] [/nostartmenu] [/desktop] [/noautostart] [/elevated] [/force]
//   QuickEventSearch-Setup.exe /uninstall [/quiet] [/keepdata] [/force]
//   QuickEventSearch-Uninstall.exe [/quiet] [/keepdata] [/force]
// /dir is used for a new install only (default: Program Files\QuickEventSearch); an update stays where it is.
// /force ends QuickEventSearch if it does not close when asked.
// Exit codes: 0 done, 1 error, 2 QuickEventSearch still running, 3 requirement not met.
#define COBJMACROS
#include "setup.h"
#include "..\src\version.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#ifdef UNINSTALLER
static const bool is_uninstaller = true;
#define APP_TITLE L"QuickEventSearch uninstall"
#else
static const bool is_uninstaller = false;
#define APP_TITLE L"QuickEventSearch setup"
#endif
#define WND_CLASS L"QuickEventSearch.Setup"
#define VERSION QES_VERSION_SHORT
#define CLOSE_WAIT 15000

enum { RC_APP = 101, RC_UNINSTALLER, RC_ICON, RC_GUIDE };
enum {
    ID_GUIDE = 100, ID_RECHECK, ID_FOLDER, ID_BROWSE, ID_START_MENU, ID_DESKTOP, ID_AUTOSTART, ID_ELEVATED, ID_DELETE_DATA,
    ID_INSTALL, ID_UNINSTALL, ID_START, ID_CLOSE,
};

static Setup S;
static Payload P;
static ExitCode result = EXIT_OK;

static Blob resource(int id)
{
    Blob b = { 0 };
    HRSRC r = FindResourceW(NULL, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    HGLOBAL g = r ? LoadResource(NULL, r) : NULL;
    if (g) { b.data = LockResource(g); b.size = SizeofResource(NULL, r); }
    return b;
}

// ------------------------------------------------------------------ console (quiet mode)

static void out(const wchar_t *fmt, ...)
{
    wchar_t text[2048];
    va_list a; va_start(a, fmt); vswprintf(text, 2040, fmt, a); va_end(a);
    wcscat(text, L"\r\n");
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD w;
    if (h && h != INVALID_HANDLE_VALUE && !WriteConsoleW(h, text, (DWORD)wcslen(text), &w, NULL))
    {
        char utf8[6144];
        int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, sizeof(utf8), NULL, NULL);
        if (n > 1) WriteFile(h, utf8, (DWORD)n - 1, &w, NULL);
    }
}
static void out_progress(const wchar_t *s) { out(L"%ls", s); }

// ------------------------------------------------------------------ window state

static HWND wnd, logo, title, tagline, desc, all_users, close_note, guide_link, req_head, recheck, summary;
static HWND folder_head, folder_edit, browse, folder_note, options_head, start_menu, desktop, autostart, elevated, delete_data;
static HWND status, b_install, b_uninstall, b_start, b_close, footer;
static HWND check_glyph[16], check_text[16], check_fix[16];
static int ncheck_rows;
static Check checks[16]; static int nchecks;
static HFONT f_body, f_head, f_title, f_tag, f_small, f_glyph, f_link;
static int dpi = 96;
typedef struct { HWND h; COLORREF c; } Color;
static Color colors[64]; static int ncolors;

#define GRAY RGB(0x6D, 0x6D, 0x6D)
#define GREEN RGB(0x1E, 0x7B, 0x34)
#define AMBER RGB(0xB2, 0x6A, 0x00)
#define RED RGB(0xB3, 0x26, 0x1E)
#define BLUE RGB(0x1F, 0x5F, 0xBF)
#define LINK RGB(0x00, 0x66, 0xCC)

static int D(int px) { return MulDiv(px, dpi, 96); }

static void set_color(HWND h, COLORREF c)
{
    for (int i = 0; i < ncolors; i++) if (colors[i].h == h) { colors[i].c = c; InvalidateRect(h, NULL, TRUE); return; }
    if (ncolors < 64) { colors[ncolors].h = h; colors[ncolors].c = c; ncolors++; }
    InvalidateRect(h, NULL, TRUE);
}

static HFONT font(const wchar_t *face, int tenths, bool bold, bool underline)
{
    return CreateFontW(-MulDiv(tenths, dpi, 720), 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, FALSE, underline, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

static HWND make(const wchar_t *cls, const wchar_t *text, DWORD style, int id, HFONT f)
{
    HWND h = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, wnd, (HMENU)(INT_PTR)id, GetModuleHandleW(NULL), NULL);
    SendMessageW(h, WM_SETFONT, (WPARAM)f, FALSE);
    return h;
}
static HWND label(const wchar_t *text, HFONT f, COLORREF c) { HWND h = make(L"STATIC", text, SS_LEFT | SS_NOPREFIX, 0, f); if (c) set_color(h, c); return h; }
static HWND link(const wchar_t *text, int id) { HWND h = make(L"STATIC", text, SS_LEFT | SS_NOTIFY | SS_NOPREFIX, id, f_link); set_color(h, LINK); return h; }
static HWND option(const wchar_t *text, bool on, int id)
{
    HWND h = make(L"BUTTON", text, BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP, id, f_body);
    SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    return h;
}
static HWND button(const wchar_t *text, int id) { return make(L"BUTTON", text, BS_PUSHBUTTON | WS_TABSTOP, id, f_body); }
static bool checked(HWND h) { return SendMessageW(h, BM_GETCHECK, 0, 0) == BST_CHECKED; }
static void show(HWND h, bool on) { ShowWindow(h, on ? SW_SHOW : SW_HIDE); }
// Shown or not by its own style (IsWindowVisible is false for every control until the window itself is shown).
static bool shown(HWND h) { return (GetWindowLongW(h, GWL_STYLE) & WS_VISIBLE) != 0; }

// The height of a control's text wrapped at width w.
static int text_height(HWND h, int w)
{
    wchar_t t[1200]; GetWindowTextW(h, t, 1200);
    HDC dc = GetDC(h);
    HGDIOBJ old = SelectObject(dc, (HFONT)SendMessageW(h, WM_GETFONT, 0, 0));
    RECT r = { 0, 0, w, 0 };
    DrawTextW(dc, t[0] ? t : L" ", -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    SelectObject(dc, old); ReleaseDC(h, dc);
    return r.bottom;
}
static int text_width(HWND h)
{
    wchar_t t[200]; GetWindowTextW(h, t, 200);
    HDC dc = GetDC(h);
    HGDIOBJ old = SelectObject(dc, (HFONT)SendMessageW(h, WM_GETFONT, 0, 0));
    SIZE sz; GetTextExtentPoint32W(dc, t, (int)wcslen(t), &sz);
    SelectObject(dc, old); ReleaseDC(h, dc);
    return sz.cx;
}

// Places the controls top to bottom (the hidden ones take no room) and sizes the window to fit.
static void layout(void)
{
    int x = D(16) + D(64) + D(16), w = D(470), y = D(16);
#define PLACE(h, gap) do { if (shown(h)) { int hh = text_height(h, w); MoveWindow(h, x, y, w, hh, FALSE); y += hh + D(gap); } } while (0)
    MoveWindow(logo, D(16), D(20), D(64), D(64), FALSE);
    PLACE(title, 0); PLACE(tagline, 4); PLACE(desc, 6);
    PLACE(all_users, 6); PLACE(close_note, 4); PLACE(guide_link, 10);
    if (shown(req_head))
    {
        int hw = text_width(req_head) + D(4), hh = text_height(req_head, w);
        MoveWindow(req_head, x, y + D(4), hw, hh, FALSE);
        MoveWindow(recheck, x + hw + D(12), y + D(7), text_width(recheck) + D(4), text_height(recheck, w), FALSE);
        y += D(4) + hh + D(2);
        for (int i = 0; i < ncheck_rows; i++)
        {
            int gw = D(22), th = text_height(check_text[i], w - gw);
            MoveWindow(check_glyph[i], x, y, gw, th, FALSE);
            MoveWindow(check_text[i], x + gw, y + D(1), w - gw, th, FALSE);
            y += th + D(2);
            if (shown(check_fix[i])) { int fh = text_height(check_fix[i], w - gw); MoveWindow(check_fix[i], x + gw, y, w - gw, fh, FALSE); y += fh + D(4); }
        }
        y += D(2);
        PLACE(summary, 8);
    }
    if (shown(folder_head))
    {
        y += D(4); PLACE(folder_head, 2);
        int bw = D(84);
        MoveWindow(folder_edit, x, y + D(2), w - bw - D(6), D(24), FALSE);
        MoveWindow(browse, x + w - bw, y, bw, D(28), FALSE);
        y += D(32);
        PLACE(folder_note, 8);
        y += D(4); PLACE(options_head, 2);
        HWND opts[] = { start_menu, desktop, autostart, elevated };
        for (int i = 0; i < 4; i++)
        {
            int indent = opts[i] == elevated ? D(20) : 0, hh = text_height(opts[i], w - indent - D(24)) + D(4);
            MoveWindow(opts[i], x + indent, y, w - indent, hh, FALSE);
            y += hh + D(1);
        }
    }
    if (shown(delete_data)) { int hh = text_height(delete_data, w - D(24)) + D(4); MoveWindow(delete_data, x, y, w, hh, FALSE); y += hh + D(1); }
    y += D(6); PLACE(status, 8);
    int bx = x;
    HWND bs[] = { b_install, b_uninstall, b_start, b_close };
    for (int i = 0; i < 4; i++)
        if (shown(bs[i])) { int bw = text_width(bs[i]) + D(28); if (bw < D(96)) bw = D(96); MoveWindow(bs[i], bx, y, bw, D(30), FALSE); bx += bw + D(8); }
    y += D(30) + D(8);
    PLACE(footer, 0);
#undef PLACE
    RECT r = { 0, 0, x + w + D(24), y + D(16) };
    DWORD style = (DWORD)GetWindowLongW(wnd, GWL_STYLE), ex = (DWORD)GetWindowLongW(wnd, GWL_EXSTYLE);
    AdjustWindowRectExForDpi(&r, style, FALSE, ex, dpi);
    SetWindowPos(wnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(wnd, NULL, TRUE);
}

// ------------------------------------------------------------------ requirements, state and actions

// The folder in the box as a full path; false when it is not a full path or is a drive root.
static bool chosen_folder(wchar_t *out)
{
    wchar_t t[MAX_PATH];
    GetWindowTextW(folder_edit, t, MAX_PATH);
    wchar_t *s = t; while (iswspace(*s)) s++;
    size_t n = wcslen(s); while (n && iswspace(s[n - 1])) s[--n] = 0;
    if (!(n >= 3 && s[1] == ':' && s[2] == '\\') && !(n >= 2 && s[0] == '\\' && s[1] == '\\')) return false;
    if (!GetFullPathNameW(s, MAX_PATH, out, NULL)) return false;
    n = wcslen(out); while (n && out[n - 1] == '\\') out[--n] = 0;
    return n > 3;
}

static void run_checks(void)
{
    wchar_t dir[MAX_PATH];
    if (!chosen_folder(dir)) GetWindowTextW(folder_edit, dir, MAX_PATH);
    nchecks = setup_checks(dir, checks, 16);
    for (int i = 0; i < ncheck_rows; i++)
    {
        HWND row[] = { check_glyph[i], check_text[i], check_fix[i] };
        for (int k = 0; k < 3; k++)
        {
            for (int j = 0; j < ncolors; j++) if (colors[j].h == row[k]) colors[j--] = colors[--ncolors];
            DestroyWindow(row[k]);
        }
    }
    ncheck_rows = 0;
    int fails = 0, warns = 0;
    for (int i = 0; i < nchecks; i++)
    {
        const Check *c = &checks[i];
        static const wchar_t *const st[] = { L"Pass", L"Info", L"Warning", L"Fail" };
        setup_log(L"  Requirement %ls  %ls: %ls%ls%ls", st[c->status], c->name, c->detail, c->fix[0] ? L"  -> " : L"", c->fix);
        const wchar_t *g = c->status == CHECK_PASS ? L"✔" : c->status == CHECK_WARN ? L"⚠" : c->status == CHECK_FAIL ? L"✖" : L"ℹ";
        COLORREF col = c->status == CHECK_PASS ? GREEN : c->status == CHECK_WARN ? AMBER : c->status == CHECK_FAIL ? RED : BLUE;
        wchar_t text[700]; swprintf(text, 700, L"%ls: %ls", c->name, c->detail);
        check_glyph[ncheck_rows] = label(g, f_glyph, col);
        check_text[ncheck_rows] = label(text, f_body, 0);
        check_fix[ncheck_rows] = label(c->fix, f_body, GRAY);
        show(check_fix[ncheck_rows], c->fix[0] != 0);
        ncheck_rows++;
        fails += c->status == CHECK_FAIL; warns += c->status == CHECK_WARN;
    }
    wchar_t s[200];
    if (fails) swprintf(s, 200, L"%d requirement(s) not met. QuickEventSearch would not work until they are fixed.", fails);
    else if (warns) swprintf(s, 200, L"Ready to install. Please read the warning%ls above.", warns > 1 ? L"s" : L"");
    else wcscpy(s, L"All requirements met.");
    SetWindowTextW(summary, s);
    set_color(summary, fails ? RED : warns ? AMBER : GREEN);
    layout();
}

static void message(const wchar_t *text, bool error)
{
    wchar_t t[1500]; wcsncpy(t, text, 1499); t[1499] = 0;
    for (wchar_t *p = t; *p; p++) if (*p == '\r' || *p == '\n') *p = ' ';
    SetWindowTextW(status, t);
    set_color(status, error ? RGB(0xB2, 0x22, 0x22) : RGB(0x00, 0x64, 0x00));
    layout();
}

static void refresh_state(void)
{
    wchar_t ver[64], t[600];
    bool inst = setup_installed(&S, ver, 64, NULL);
    int cmp = setup_compare_versions(ver, VERSION);
    SetWindowTextW(b_install, !inst ? L"Install" : cmp == 0 ? L"Reinstall" : cmp > 0 ? L"Downgrade" : L"Update");
    EnableWindow(b_uninstall, inst);
    show(delete_data, inst);
    EnableWindow(folder_edit, !inst); EnableWindow(browse, !inst);
    if (inst) SetWindowTextW(folder_edit, S.dir);
    SetWindowTextW(folder_note, inst ? L"QuickEventSearch is installed here; updates go to the same folder. To use another folder, uninstall it first."
                                     : L"Each user's settings and index go in their own data folder (%LOCALAPPDATA%\\QuickEventSearch).");
    if (is_uninstaller) swprintf(t, 600, inst ? L"Installed: version %ls in %ls." : L"Not installed.", ver[0] ? ver : L"unknown", S.dir);
    else if (inst) swprintf(t, 600, L"Installed: version %ls. This setup: version %ls.", ver[0] ? ver : L"unknown", VERSION);
    else swprintf(t, 600, L"Not installed yet. This setup: version %ls.", VERSION);
    SetWindowTextW(status, t);
    set_color(status, GRAY);
    layout();
}

static void join_running(wchar_t *out, int cap)
{
    wchar_t lines[8][320];
    int n = setup_running(lines, 8);
    out[0] = 0;
    for (int i = 0; i < n; i++)
    {
        if (wcslen(out) + wcslen(lines[i]) + 4 >= (size_t)cap) break;
        wcscat(out, L"• "); wcscat(out, lines[i]); wcscat(out, L"\n");
    }
}

static bool ensure_closed(const wchar_t *action)
{
    wchar_t list[2600], t[3000];
    join_running(list, 2600);
    if (!list[0]) return true;
    swprintf(t, 3000, L"QuickEventSearch is running:\n\n%ls\nIt must be closed to %ls. Close it now? It saves its index first.", list, action);
    if (MessageBoxW(wnd, t, APP_TITLE, MB_OKCANCEL | MB_ICONINFORMATION) != IDOK) return false;
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    bool closed = setup_close_running(&S, CLOSE_WAIT, false);
    SetCursor(old);
    if (closed) return true;
    if (MessageBoxW(wnd, L"QuickEventSearch did not close. End it now?\n\nChanges since its last save are picked up again when it next starts, "
                         L"so nothing is lost except a little indexing time.", APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return false;
    if (setup_close_running(&S, 2000, true)) return true;
    join_running(list, 2600);
    swprintf(t, 3000, L"QuickEventSearch could not be closed:\n\n%ls\nA copy started as administrator can only be closed from its tray icon (right-click > Exit).", list);
    MessageBoxW(wnd, t, APP_TITLE, MB_OK | MB_ICONWARNING);
    return false;
}

static void do_install(void)
{
    run_checks();
    if (setup_checks_failed(checks, nchecks))
    {
        wchar_t list[2000] = L"", t[2400];
        for (int i = 0; i < nchecks; i++)
            if (checks[i].status == CHECK_FAIL && wcslen(list) < 1500) { wcscat(list, L"• "); wcscat(list, checks[i].name); wcscat(list, L": "); wcsncat(list, checks[i].detail, 300); wcscat(list, L"\n"); }
        swprintf(t, 2400, L"Some requirements are not met:\n\n%ls\nQuickEventSearch will probably not work. Install anyway?", list);
        if (MessageBoxW(wnd, t, APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES)
        { result = EXIT_PREREQ; message(L"Not installed: requirements not met. See the list above.", true); return; }
        setup_log(L"  Installing despite failed requirements (user confirmed)");
    }
    wchar_t ver[64];
    bool inst = setup_installed(&S, ver, 64, NULL);
    if (!inst)
    {
        wchar_t dir[MAX_PATH], def[MAX_PATH], t[600];
        if (!chosen_folder(dir)) { setup_default_dir(def); swprintf(t, 600, L"Choose a full folder path for QuickEventSearch, for example %ls.", def); message(t, true); return; }
        wcscpy(S.dir, dir);
    }
    if (inst && setup_compare_versions(ver, VERSION) > 0)
    {
        wchar_t t[300]; swprintf(t, 300, L"A newer version (%ls) is installed. Replace it with version %ls?", ver, VERSION);
        if (MessageBoxW(wnd, t, APP_TITLE, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) { SetWindowTextW(status, L"Cancelled. Nothing was changed."); return; }
    }
    if (!ensure_closed(L"install")) { result = EXIT_RUNNING; SetWindowTextW(status, L"Cancelled. Nothing was changed."); return; }
    EnableWindow(b_install, FALSE); EnableWindow(b_uninstall, FALSE);
    HCURSOR old = SetCursor(LoadCursorW(NULL, IDC_WAIT));
    Options o = { checked(start_menu), checked(desktop), checked(autostart), checked(autostart) && checked(elevated) };
    wchar_t msg[1200], t[1500];
    result = setup_install(&S, &P, VERSION, o, msg, 1200);
    SetCursor(old);
    if (result == EXIT_OK)
    {
        swprintf(t, 1500, L"%ls Find it in the Start menu or press the hotkey (Ctrl+Shift+Space).", msg);
        show(b_install, false); show(b_uninstall, false); show(b_start, true); show(delete_data, false);
        EnableWindow(folder_edit, FALSE); EnableWindow(browse, FALSE);
        message(t, false);
    }
    else
    {
        wchar_t log[MAX_PATH]; setup_log_path(log);
        swprintf(t, 1500, L"%ls Details: %ls", msg, log);
        EnableWindow(b_install, TRUE); EnableWindow(b_uninstall, setup_installed(&S, NULL, 0, NULL));
        message(t, true);
    }
}

static void do_uninstall(void)
{
    if (MessageBoxW(wnd, L"Remove QuickEventSearch from this computer?", APP_TITLE, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    if (!ensure_closed(L"uninstall")) { result = EXIT_RUNNING; SetWindowTextW(status, L"Cancelled. Nothing was changed."); return; }
    wchar_t msg[1200];
    result = setup_uninstall(&S, checked(delete_data), msg, 1200);
    refresh_state();
    message(msg, result != EXIT_OK);
}

static void browse_folder(void)
{
    IFileOpenDialog *fd;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&fd))) return;
    DWORD opts;
    IFileOpenDialog_GetOptions(fd, &opts);
    IFileOpenDialog_SetOptions(fd, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    IFileOpenDialog_SetTitle(fd, L"Choose where to install QuickEventSearch. A QuickEventSearch folder is made inside the one you choose.");
    if (SUCCEEDED(IFileOpenDialog_Show(fd, wnd)))
    {
        IShellItem *it;
        if (SUCCEEDED(IFileOpenDialog_GetResult(fd, &it)))
        {
            PWSTR p;
            if (SUCCEEDED(IShellItem_GetDisplayName(it, SIGDN_FILESYSPATH, &p)))
            {
                wchar_t dir[MAX_PATH];
                size_t n = wcslen(p); while (n && p[n - 1] == '\\') p[--n] = 0;
                const wchar_t *last = wcsrchr(p, '\\');
                if (last && !_wcsicmp(last + 1, L"QuickEventSearch")) wcscpy(dir, p);
                else swprintf(dir, MAX_PATH, L"%ls\\QuickEventSearch", p);
                SetWindowTextW(folder_edit, dir);
                CoTaskMemFree(p);
            }
            IShellItem_Release(it);
        }
    }
    IFileOpenDialog_Release(fd);
    run_checks();
}

static void open_guide(void)
{
    if (!P.guide.data) return;
    wchar_t tmp[MAX_PATH], f[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(f, MAX_PATH, L"%ls%ls", tmp, GUIDE_NAME);
    HANDLE h = CreateFileW(f, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    if (h != INVALID_HANDLE_VALUE) { WriteFile(h, P.guide.data, P.guide.size, &w, NULL); CloseHandle(h); }
    if (w != P.guide.size || (INT_PTR)ShellExecuteW(wnd, NULL, f, NULL, NULL, SW_SHOWNORMAL) <= 32)
        MessageBoxW(wnd, L"Could not open the guide.", APP_TITLE, MB_OK | MB_ICONWARNING);
}

// Through Explorer, so QuickEventSearch runs with the user's normal rights, not setup's administrator rights; directly
// (with setup's rights) when it is to run as administrator.
static void start_program(void)
{
    wchar_t exe[MAX_PATH], q[MAX_PATH + 4];
    setup_file(&S, EXE_NAME, exe);
    if (checked(autostart) && checked(elevated)) ShellExecuteW(NULL, NULL, exe, NULL, S.dir, SW_SHOWNORMAL);
    else { swprintf(q, MAX_PATH + 4, L"\"%ls\"", exe); ShellExecuteW(NULL, NULL, L"explorer.exe", q, NULL, SW_SHOWNORMAL); }
    DestroyWindow(wnd);
}

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg)
    {
    case WM_CTLCOLORSTATIC:
    {
        HDC dc = (HDC)wp;
        SetBkColor(dc, GetSysColor(COLOR_BTNFACE));
        COLORREF c = GetSysColor(COLOR_BTNTEXT);
        for (int i = 0; i < ncolors; i++) if (colors[i].h == (HWND)lp && colors[i].c) c = colors[i].c;
        SetTextColor(dc, c);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_SETCURSOR:
        if ((HWND)wp == guide_link || (HWND)wp == recheck) { SetCursor(LoadCursorW(NULL, IDC_HAND)); return TRUE; }
        break;
    case WM_COMMAND:
        switch (LOWORD(wp))
        {
        case ID_GUIDE: if (HIWORD(wp) == STN_CLICKED) open_guide(); return 0;
        case ID_RECHECK: if (HIWORD(wp) == STN_CLICKED) run_checks(); return 0;
        case ID_FOLDER: if (HIWORD(wp) == EN_KILLFOCUS) run_checks(); return 0;
        case ID_BROWSE: browse_folder(); return 0;
        case ID_AUTOSTART: EnableWindow(elevated, checked(autostart)); return 0;
        case ID_INSTALL: do_install(); return 0;
        case ID_UNINSTALL: do_uninstall(); return 0;
        case ID_START: start_program(); return 0;
        case ID_CLOSE: case IDCANCEL: DestroyWindow(h); return 0;
        }
        return 0;
    case WM_APP: do_uninstall(); return 0;   // the uninstaller starts with the question
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static int run_window(bool start_with_uninstall, int show_cmd)
{
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = proc; wc.hInstance = GetModuleHandleW(NULL); wc.lpszClassName = WND_CLASS;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    dpi = (int)GetDpiForSystem();
    f_body = font(L"Segoe UI", 95, false, false); f_head = font(L"Segoe UI", 105, true, false);
    f_title = font(L"Segoe UI", 160, true, false); f_tag = font(L"Segoe UI", 105, false, false);
    f_small = font(L"Segoe UI", 80, false, false); f_glyph = font(L"Segoe UI Symbol", 100, false, false);
    f_link = font(L"Segoe UI", 95, false, true);
    wnd = CreateWindowExW(0, WND_CLASS, APP_TITLE, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, CW_USEDEFAULT, 0, 600, 400,
                          NULL, NULL, wc.hInstance, NULL);
    logo = make(L"STATIC", L"", SS_ICON | SS_REALSIZECONTROL, 0, f_body);
    SendMessageW(logo, STM_SETICON, (WPARAM)LoadImageW(wc.hInstance, MAKEINTRESOURCEW(1), IMAGE_ICON, D(64), D(64), 0), 0);
    title = label(L"QuickEventSearch", f_title, 0);
    tagline = label(L"Instant search in the Windows event logs, as you type.", f_tag, 0);
    desc = label(L"QuickEventSearch indexes the Windows event logs and finds any event by its message, source, ID, level, log or date "
                 L"the moment you type, with a timeline of what it found. It starts fast, uses little memory and needs no runtime.", f_body, 0);
    all_users = label(L"It installs for all users of this computer, so setup asks for administrator rights. The settings and the index stay on "
                      L"this computer, in each user's own data folder (%LOCALAPPDATA%\\QuickEventSearch).", f_body, 0);
    close_note = label(is_uninstaller ? L"If QuickEventSearch is running, the uninstaller asks it to save and close first."
                                      : L"If QuickEventSearch is running, setup asks it to save and close first.", f_body, 0);
    guide_link = link(L"Read the user guide (PDF)", ID_GUIDE);
    req_head = label(L"Requirements", f_head, 0);
    recheck = link(L"Check again", ID_RECHECK);
    summary = label(L"", f_body, GRAY);
    folder_head = label(L"Install folder", f_head, 0);
    folder_edit = make(L"EDIT", S.dir, WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, ID_FOLDER, f_body);
    browse = button(L"Browse…", ID_BROWSE);
    folder_note = label(L"", f_body, GRAY);
    options_head = label(L"Options", f_head, 0);
    Options o;
    setup_installed(&S, NULL, 0, &o);
    start_menu = option(L"Start menu shortcut (for all users)", o.start_menu, ID_START_MENU);
    desktop = option(L"Desktop shortcut (for all users)", o.desktop, ID_DESKTOP);
    autostart = option(L"Start with Windows (in the tray, so the hotkey always works)", o.autostart, ID_AUTOSTART);
    elevated = option(L"With administrator rights (also reads the Security log)", o.elevated, ID_ELEVATED);
    EnableWindow(elevated, o.autostart);
    delete_data = option(L"When uninstalling, also delete your index and settings (%LOCALAPPDATA%\\QuickEventSearch)", true, ID_DELETE_DATA);
    status = label(L"", f_body, GRAY);
    b_install = button(L"Install", ID_INSTALL); b_uninstall = button(L"Uninstall", ID_UNINSTALL);
    b_start = button(L"Start QuickEventSearch", ID_START); b_close = button(L"Close", ID_CLOSE);
    show(b_start, false);
    wchar_t foot[200]; swprintf(foot, 200, L"Version %ls · Created by %ls", VERSION, PUBLISHER);
    footer = label(foot, f_small, GRAY);
    if (is_uninstaller)
    {
        HWND hide[] = { all_users, guide_link, req_head, recheck, summary, folder_head, folder_edit, browse, folder_note, options_head,
                        start_menu, desktop, autostart, elevated, b_install };
        for (size_t i = 0; i < sizeof(hide) / sizeof(hide[0]); i++) show(hide[i], false);
    }
    if (!P.guide.data) show(guide_link, false);
    if (!is_uninstaller) run_checks();
    refresh_state();
    // centred on the screen
    RECT r; GetWindowRect(wnd, &r);
    RECT wa; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    SetWindowPos(wnd, NULL, wa.left + (wa.right - wa.left - (r.right - r.left)) / 2, wa.top + (wa.bottom - wa.top - (r.bottom - r.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    ShowWindow(wnd, show_cmd);
    if (start_with_uninstall) PostMessageW(wnd, WM_APP, 0, 0);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0)
        if (!IsDialogMessageW(wnd, &m)) { TranslateMessage(&m); DispatchMessageW(&m); }
    return (int)result;
}

// ------------------------------------------------------------------ main

static bool arg(int argc, wchar_t **argv, const wchar_t *name)
{
    for (int i = 1; i < argc; i++)
    {
        const wchar_t *a = argv[i];
        while (*a == '-' || *a == '/') a++;
        if (!_wcsicmp(a, name)) return true;
    }
    return false;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE prev, PWSTR cmdline, int show_cmd)
{
    (void)hi; (void)prev; (void)cmdline;
    int argc; wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool quiet = arg(argc, argv, L"quiet") || arg(argc, argv, L"q") || arg(argc, argv, L"silent");
    bool uninstall = is_uninstaller || arg(argc, argv, L"uninstall") || arg(argc, argv, L"u");
    if (quiet) AttachConsole(ATTACH_PARENT_PROCESS);   // print to the command prompt that started us
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    // only one setup or uninstaller at a time on the computer
    HANDLE lock = CreateMutexW(NULL, TRUE, L"Global\\QuickEventSearch.Setup");
    if (!lock || GetLastError() == ERROR_ALREADY_EXISTS)
    {
        DWORD w = lock ? WaitForSingleObject(lock, 0) : WAIT_FAILED;
        if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED)
        {
            const wchar_t *busy = L"QuickEventSearch setup or uninstall is already running. Finish or close it first.";
            HWND other = FindWindowW(WND_CLASS, NULL);
            if (quiet) out(L"%ls", busy);
            else if (other) { ShowWindow(other, SW_RESTORE); SetForegroundWindow(other); }
            else MessageBoxW(NULL, busy, APP_TITLE, MB_OK);
            return EXIT_RUNNING;
        }
    }

    const wchar_t *dir = NULL;
    for (int i = 1; i < argc; i++)
    {
        const wchar_t *a = argv[i];
        while (*a == '-' || *a == '/') a++;
        if (!_wcsnicmp(a, L"dir:", 4)) dir = a + 4;
    }
    wchar_t full[MAX_PATH];
    if (dir && GetFullPathNameW(dir, MAX_PATH, full, NULL)) dir = full;
    setup_init_all_users(&S, dir);
#ifdef DOCSHOT
    S.root = HKEY_CURRENT_USER;   // the guide's screenshot shows a first install, even where QuickEventSearch is installed
    wcscpy(S.reg_base, L"Software\\QuickEventSearchDocShot");
    S.use_task = false;
#endif
    wchar_t registered[MAX_PATH];
    bool is_registered = setup_registered_dir(&S, registered);
    if (is_registered) wcscpy(S.dir, registered);
    P.app = resource(RC_APP); P.uninstaller = resource(RC_UNINSTALLER); P.icon = resource(RC_ICON); P.guide = resource(RC_GUIDE);

    if (is_uninstaller && !is_registered)
    {
        // only the registered install: never the files next to a copy of the uninstaller
        const wchar_t *none = L"QuickEventSearch is not installed on this computer. Nothing was changed.";
        if (quiet) out(L"%ls", none); else MessageBoxW(NULL, none, APP_TITLE, MB_OK);
        return EXIT_OK;
    }
    if (!quiet) return run_window(is_uninstaller, show_cmd);

    S.progress = out_progress;
    wchar_t msg[1200];
    if (!uninstall)
    {
        Check c[16];
        int n = setup_checks(S.dir, c, 16);
        static const wchar_t *const st[] = { L"Pass", L"Info", L"Warning", L"Fail" };
        for (int i = 0; i < n; i++)
        {
            out(L"Requirement %ls  %ls: %ls%ls%ls", st[c[i].status], c[i].name, c[i].detail, c[i].fix[0] ? L"  -> " : L"", c[i].fix);
            setup_log(L"  Requirement %ls  %ls: %ls", st[c[i].status], c[i].name, c[i].detail);
        }
        if (setup_checks_failed(c, n) && !arg(argc, argv, L"ignoreprerequisites"))
        {
            out(L"Requirements not met; nothing was installed. Add /ignoreprerequisites to install anyway.");
            return EXIT_PREREQ;
        }
    }
    wchar_t lines[8][320];
    int r = setup_running(lines, 8);
    for (int i = 0; i < r; i++) out(L"Running: %ls", lines[i]);
    if (r > 0 && !setup_close_running(&S, CLOSE_WAIT, arg(argc, argv, L"force")))
    {
        out(L"QuickEventSearch did not close. Nothing was changed. Add /force to end it.");
        return EXIT_RUNNING;
    }
    ExitCode code;
    if (uninstall) code = setup_uninstall(&S, !arg(argc, argv, L"keepdata"), msg, 1200);
    else
    {
        wchar_t ver[64];
        Options o;
        bool inst = setup_installed(&S, ver, 64, &o);
        if (inst && setup_compare_versions(ver, VERSION) > 0) out(L"Installed version %ls is newer than this setup (%ls); it will be replaced.", ver, VERSION);
        if (arg(argc, argv, L"nostartmenu")) o.start_menu = false;
        if (arg(argc, argv, L"desktop")) o.desktop = true;
        if (arg(argc, argv, L"noautostart")) o.autostart = false;
        if (arg(argc, argv, L"elevated")) o.elevated = true;
        code = setup_install(&S, &P, VERSION, o, msg, 1200);
    }
    out(L"%ls", msg);
    return (int)code;
}
