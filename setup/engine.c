// QuickEventSearch setup logic (see setup.h). Taken from QuickSearchN's setup.
#define COBJMACROS
#include "setup.h"
#include <shlobj.h>
#include <shobjidl.h>
#include <aclapi.h>
#include <sddl.h>
#include <tlhelp32.h>
#include <winevt.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

// ------------------------------------------------------------------ log

void setup_log_path(wchar_t *out)
{
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(out, MAX_PATH, L"%lsQuickEventSearch-setup.log", tmp);
}

void setup_log(const wchar_t *fmt, ...)
{
    wchar_t line[2048], path[MAX_PATH];
    SYSTEMTIME t; GetLocalTime(&t);
    int n = swprintf(line, 2048, L"%04d-%02d-%02d %02d:%02d:%02d  ", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    va_list a; va_start(a, fmt); vswprintf(line + n, 2048 - n - 3, fmt, a); va_end(a);
    wcscat(line, L"\r\n");
    char utf8[6144];
    int len = WideCharToMultiByte(CP_UTF8, 0, line, -1, utf8, sizeof(utf8), NULL, NULL);
    setup_log_path(path);
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w; if (len > 1) WriteFile(h, utf8, (DWORD)len - 1, &w, NULL);
    CloseHandle(h);
}

static void say(const Setup *s, const wchar_t *fmt, ...)
{
    wchar_t text[1024];
    va_list a; va_start(a, fmt); vswprintf(text, 1024, fmt, a); va_end(a);
    setup_log(L"  %ls", text);
    if (s->progress) s->progress(text);
}

static void last_error(wchar_t *out, int cap, const wchar_t *what, const wchar_t *path)
{
    DWORD e = GetLastError();
    wchar_t sys[400] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0, sys, 400, NULL);
    size_t l = wcslen(sys); while (l && (sys[l - 1] == '\n' || sys[l - 1] == '\r' || sys[l - 1] == '.')) sys[--l] = 0;
    swprintf(out, cap, L"%ls %ls: %ls (error %lu).", what, path, sys, e);
}

// ------------------------------------------------------------------ paths

void setup_file(const Setup *s, const wchar_t *name, wchar_t *out) { swprintf(out, MAX_PATH, L"%ls\\%ls", s->dir, name); }
void setup_data_dir(const Setup *s, wchar_t *out) { swprintf(out, MAX_PATH, L"%ls\\data", s->dir); }

static void known(const KNOWNFOLDERID *id, const wchar_t *name, wchar_t *out)
{
    PWSTR p = NULL;
    out[0] = 0;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, NULL, &p))) swprintf(out, MAX_PATH, L"%ls\\%ls", p, name);
    CoTaskMemFree(p);
}

void setup_default_dir(wchar_t *out) { known(&FOLDERID_ProgramFiles, L"QuickEventSearch", out); }

void setup_init_all_users(Setup *s, const wchar_t *dir)
{
    ZeroMemory(s, sizeof(*s));
    s->root = HKEY_LOCAL_MACHINE;
    wcscpy(s->reg_base, L"Software\\Microsoft\\Windows\\CurrentVersion");
    if (dir && dir[0]) wcscpy(s->dir, dir); else setup_default_dir(s->dir);
    known(&FOLDERID_CommonPrograms, L"QuickEventSearch.lnk", s->start_menu_lnk);
    known(&FOLDERID_CommonPrograms, L"QuickEventSearch User Guide.lnk", s->guide_lnk);
    known(&FOLDERID_PublicDesktop, L"QuickEventSearch.lnk", s->desktop_lnk);
    s->use_task = true;
}

static void uninstall_key(const Setup *s, wchar_t *out) { swprintf(out, 400, L"%ls\\Uninstall\\%ls", s->reg_base, UNINSTALL_KEY_NAME); }
static void run_key(const Setup *s, wchar_t *out) { swprintf(out, 400, L"%ls\\Run", s->reg_base); }

static bool exists(const wchar_t *p) { return p[0] && GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

// ------------------------------------------------------------------ registry

static bool reg_set(HKEY root, const wchar_t *key, const wchar_t *name, DWORD type, const void *data, DWORD size)
{
    HKEY k;
    if (RegCreateKeyExW(root, key, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return false;
    LSTATUS r = RegSetValueExW(k, name, 0, type, data, size);
    RegCloseKey(k);
    return r == ERROR_SUCCESS;
}
static bool reg_str(HKEY root, const wchar_t *key, const wchar_t *name, const wchar_t *v)
{
    return reg_set(root, key, name, REG_SZ, v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t)));
}
static bool reg_dword(HKEY root, const wchar_t *key, const wchar_t *name, DWORD v) { return reg_set(root, key, name, REG_DWORD, &v, sizeof(v)); }
static bool reg_get(HKEY root, const wchar_t *key, const wchar_t *name, wchar_t *out, DWORD cap)
{
    DWORD size = cap * sizeof(wchar_t), type;
    out[0] = 0;
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ, &type, out, &size) != ERROR_SUCCESS) { out[0] = 0; return false; }
    return true;
}
static void reg_delete_value(HKEY root, const wchar_t *key, const wchar_t *name)
{
    HKEY k;
    if (RegOpenKeyExW(root, key, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    RegDeleteValueW(k, name);
    RegCloseKey(k);
}

// ------------------------------------------------------------------ files

static bool write_all(const wchar_t *path, const Blob *b)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    BOOL ok = b->size == 0 || (WriteFile(h, b->data, b->size, &w, NULL) && w == b->size);
    CloseHandle(h);
    if (!ok) DeleteFileW(path);
    return ok != 0;
}

// Antivirus often holds a program file for a moment after it ran or was written: retry "in use" for up to 5 seconds.
static bool retrying(bool (*op)(const wchar_t *, const void *), const wchar_t *path, const void *arg)
{
    for (ULONGLONG until = GetTickCount64() + 5000;;)
    {
        if (op(path, arg)) return true;
        DWORD e = GetLastError();
        if ((e != ERROR_SHARING_VIOLATION && e != ERROR_ACCESS_DENIED && e != ERROR_LOCK_VIOLATION) || GetTickCount64() > until) { SetLastError(e); return false; }
        Sleep(250);
    }
}
static bool op_write(const wchar_t *path, const void *b) { return write_all(path, b); }
static bool op_move(const wchar_t *to, const void *from) { return MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING) != 0; }
static bool op_delete(const wchar_t *path, const void *unused) { (void)unused; return DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND; }

static void delete_tree(const wchar_t *dir)
{
    wchar_t pat[MAX_PATH], p[MAX_PATH];
    swprintf(pat, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            swprintf(p, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) delete_tree(p);
            else { SetFileAttributesW(p, FILE_ATTRIBUTE_NORMAL); if (!DeleteFileW(p)) setup_log(L"  could not delete %ls (error %lu)", p, GetLastError()); }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!RemoveDirectoryW(dir)) setup_log(L"  could not delete %ls (error %lu)", dir, GetLastError());
}

static bool dir_empty(const wchar_t *dir)
{
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return true;
    bool empty = true;
    do if (wcscmp(fd.cFileName, L".") && wcscmp(fd.cFileName, L"..")) empty = false; while (empty && FindNextFileW(h, &fd));
    FindClose(h);
    return empty;
}

// A file that cannot be deleted now (the running uninstaller itself): deleted by a hidden command shortly after.
static void schedule_delete(const wchar_t *file)
{
    wchar_t dir[MAX_PATH], cmd[3 * MAX_PATH + 100], sys[MAX_PATH];
    wcscpy(dir, file); *wcsrchr(dir, '\\') = 0;
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(cmd, 3 * MAX_PATH + 100, L"\"%ls\\cmd.exe\" /c ping -n 3 127.0.0.1 >nul & del /f /q \"%ls\" & rmdir \"%ls\"", sys, file, dir);
    STARTUPINFOW si = { sizeof(si) }; PROCESS_INFORMATION pi;
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}

// Every user of the computer may change files in dir (the data folder).
static bool allow_users_write(const wchar_t *dir)
{
    PSID users = NULL;
    if (!ConvertStringSidToSidW(L"S-1-5-32-545", &users)) return false;
    PACL old = NULL, acl = NULL; PSECURITY_DESCRIPTOR sd = NULL;
    bool ok = false;
    if (GetNamedSecurityInfoW(dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, &old, NULL, &sd) == ERROR_SUCCESS)
    {
        EXPLICIT_ACCESSW ea = { 0 };
        ea.grfAccessPermissions = 0x1301BF;   // Modify
        ea.grfAccessMode = GRANT_ACCESS;
        ea.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID; ea.Trustee.TrusteeType = TRUSTEE_IS_GROUP; ea.Trustee.ptstrName = (LPWSTR)users;
        DWORD r = SetEntriesInAclW(1, &ea, old, &acl);
        if (r == ERROR_SUCCESS) r = SetNamedSecurityInfoW((LPWSTR)dir, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, NULL, NULL, acl, NULL);
        ok = r == ERROR_SUCCESS;
        if (!ok) SetLastError(r);
    }
    if (acl) LocalFree(acl);
    if (sd) LocalFree(sd);
    LocalFree(users);
    return ok;
}

static HRESULT make_shortcut(const wchar_t *lnk, const wchar_t *target, const wchar_t *icon, const wchar_t *desc)
{
    wchar_t dir[MAX_PATH];
    wcscpy(dir, lnk); *wcsrchr(dir, '\\') = 0;
    SHCreateDirectoryExW(NULL, dir, NULL);
    wcscpy(dir, target); *wcsrchr(dir, '\\') = 0;
    IShellLinkW *sl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl);
    if (FAILED(hr)) return hr;
    IShellLinkW_SetPath(sl, target);
    IShellLinkW_SetWorkingDirectory(sl, dir);
    if (icon) IShellLinkW_SetIconLocation(sl, icon, 0);
    IShellLinkW_SetDescription(sl, desc);
    IPersistFile *pf = NULL;
    hr = IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf);
    if (SUCCEEDED(hr)) { hr = IPersistFile_Save(pf, lnk, TRUE); IPersistFile_Release(pf); }
    IShellLinkW_Release(sl);
    return hr;
}

// ------------------------------------------------------------------ processes

int setup_run(const wchar_t *cmdline, wchar_t *out, int cap, DWORD timeout_ms)
{
    if (out && cap) out[0] = 0;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = { sizeof(si) };
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = wr; si.hStdError = wr; si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    wchar_t *cmd = _wcsdup(cmdline);
    BOOL started = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    free(cmd);
    CloseHandle(wr);
    if (!started) { CloseHandle(rd); return -1; }
    char buf[8192]; DWORD total = 0, got;
    ULONGLONG until = GetTickCount64() + timeout_ms;
    for (;;)
    {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0)
        {
            if (total < sizeof(buf) - 1 && ReadFile(rd, buf + total, min(avail, (DWORD)(sizeof(buf) - 1 - total)), &got, NULL)) total += got;
            else { char sink[512]; ReadFile(rd, sink, min(avail, 512), &got, NULL); }
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0)
        {
            while (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail > 0 && total < sizeof(buf) - 1 &&
                   ReadFile(rd, buf + total, min(avail, (DWORD)(sizeof(buf) - 1 - total)), &got, NULL)) total += got;
            break;
        }
        if (GetTickCount64() > until) { TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(rd); return -1; }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess); CloseHandle(rd);
    buf[total] = 0;
    if (out && cap)
    {
        int n = MultiByteToWideChar(CP_UTF8, 0, buf, (int)total, out, cap - 1);
        if (n <= 0) n = MultiByteToWideChar(CP_OEMCP, 0, buf, (int)total, out, cap - 1);
        out[n > 0 ? n : 0] = 0;
    }
    return (int)code;
}

static void file_version(const wchar_t *path, wchar_t *out, int cap)
{
    out[0] = 0;
    DWORD h, size = GetFileVersionInfoSizeW(path, &h);
    if (!size) return;
    void *data = malloc(size);
    VS_FIXEDFILEINFO *fi; UINT fl;
    if (data && GetFileVersionInfoW(path, 0, size, data) && VerQueryValueW(data, L"\\", (void **)&fi, &fl))
        swprintf(out, cap, L"%u.%u.%u", HIWORD(fi->dwFileVersionMS), LOWORD(fi->dwFileVersionMS), HIWORD(fi->dwFileVersionLS));
    free(data);
}

// The process ids of running QuickEventSearch.exe copies.
static int running_ids(DWORD *ids, int cap)
{
    int n = 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { sizeof(pe) };
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (!_wcsicmp(pe.szExeFile, EXE_NAME) && n < cap) ids[n++] = pe.th32ProcessID;
    CloseHandle(snap);
    return n;
}

int setup_running(wchar_t lines[][320], int cap)
{
    DWORD ids[64], me_session = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &me_session);
    int n = running_ids(ids, 64), k = 0;
    for (int i = 0; i < n && k < cap; i++, k++)
    {
        wchar_t path[MAX_PATH] = L"", ver[32] = L"";
        DWORD size = MAX_PATH, session = me_session;
        ProcessIdToSessionId(ids[i], &session);
        const wchar_t *other = session != me_session ? L" (another Windows session)" : L"";
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, ids[i]);
        if (h && QueryFullProcessImageNameW(h, 0, path, &size))
        {
            file_version(path, ver, 32);
            swprintf(lines[k], 320, L"QuickEventSearch %ls — %ls%ls", ver[0] ? ver : L"(no version)", path, other);
        }
        else swprintf(lines[k], 320, L"QuickEventSearch (process %lu)%ls running as administrator: close it from its tray icon (right-click > Exit)", ids[i], other);
        if (h) CloseHandle(h);
    }
    return k;
}

static int running_count(void) { DWORD ids[64]; return running_ids(ids, 64); }

static void request_exit(void)
{
    HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, EXIT_EVENT);
    if (e) { SetEvent(e); CloseHandle(e); }
}

static void kill_all(void)
{
    DWORD ids[64];
    int n = running_ids(ids, 64);
    for (int i = 0; i < n; i++)
    {
        HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, ids[i]);
        if (h) { TerminateProcess(h, 1); WaitForSingleObject(h, 3000); CloseHandle(h); }
    }
}

bool setup_close_running(const Setup *s, DWORD ms, bool force)
{
    if (running_count() == 0) return true;
    say(s, L"Asking QuickEventSearch to save its index and close…");
    bool closed = false;
    for (ULONGLONG until = GetTickCount64() + ms; GetTickCount64() < until;)
    {
        request_exit();   // the event wakes one copy at a time: signalled again until none is left
        Sleep(200);
        if (running_count() == 0) { closed = true; break; }
    }
    // a signal no copy took must not end the next start of the program
    HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, EXIT_EVENT);
    if (e) { ResetEvent(e); CloseHandle(e); }
    if (closed) { say(s, L"QuickEventSearch closed."); return true; }
    if (force) { say(s, L"Ending QuickEventSearch…"); kill_all(); Sleep(500); }
    return running_count() == 0;
}

// ------------------------------------------------------------------ start with Windows (scheduled task)

static int schtasks(const wchar_t *args, wchar_t *out, int cap)
{
    wchar_t sys[MAX_PATH], cmd[1024];
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(cmd, 1024, L"\"%ls\\schtasks.exe\" %ls", sys, args);
    return setup_run(cmd, out, cap, 30000);
}

static bool has_task(void) { wchar_t o[2000]; return schtasks(L"/query /tn " TASK_NAME, o, 2000) == 0; }

static void xml_escape(const wchar_t *s, wchar_t *out, int cap)
{
    int n = 0;
    for (; *s && n < cap - 7; s++)
    {
        const wchar_t *r = *s == '&' ? L"&amp;" : *s == '<' ? L"&lt;" : *s == '>' ? L"&gt;" : *s == '"' ? L"&quot;" : *s == '\'' ? L"&apos;" : NULL;
        if (r) { wcscpy(out + n, r); n += (int)wcslen(r); } else out[n++] = *s;
    }
    out[n] = 0;
}

// The task for every user who signs in (the Users group): administrators get their full rights without a prompt.
static bool set_task(const wchar_t *exe, bool on, wchar_t *err, int cap)
{
    wchar_t out[2000];
    if (!on) { if (has_task()) schtasks(L"/delete /tn " TASK_NAME L" /f", out, 2000); return true; }
    wchar_t dir[MAX_PATH], ex[2 * MAX_PATH], dx[2 * MAX_PATH], xml[4096], file[MAX_PATH], tmp[MAX_PATH];
    wcscpy(dir, exe); *wcsrchr(dir, '\\') = 0;
    xml_escape(exe, ex, 2 * MAX_PATH); xml_escape(dir, dx, 2 * MAX_PATH);
    swprintf(xml, 4096,
        L"\xFEFF<?xml version=\"1.0\" encoding=\"UTF-16\"?>\r\n"
        L"<Task version=\"1.2\" xmlns=\"http://schemas.microsoft.com/windows/2004/02/mit/task\">"
        L"<RegistrationInfo><Description>Starts QuickEventSearch with administrator rights at sign-in, so it also reads the Security log.</Description></RegistrationInfo>"
        L"<Triggers><LogonTrigger><Enabled>true</Enabled></LogonTrigger></Triggers>"
        L"<Principals><Principal id=\"Users\"><GroupId>S-1-5-32-545</GroupId><RunLevel>HighestAvailable</RunLevel></Principal></Principals>"
        L"<Settings><MultipleInstancesPolicy>Parallel</MultipleInstancesPolicy><DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>"
        L"<StopIfGoingOnBatteries>false</StopIfGoingOnBatteries><ExecutionTimeLimit>PT0S</ExecutionTimeLimit><Priority>5</Priority></Settings>"
        L"<Actions Context=\"Users\"><Exec><Command>%ls</Command><Arguments>-hidden</Arguments><WorkingDirectory>%ls</WorkingDirectory></Exec></Actions></Task>",
        ex, dx);
    GetTempPathW(MAX_PATH, tmp);
    swprintf(file, MAX_PATH, L"%lsQuickEventSearch-task.xml", tmp);
    Blob b = { xml, (DWORD)(wcslen(xml) * sizeof(wchar_t)) };
    if (!write_all(file, &b)) { last_error(err, cap, L"Could not write", file); return false; }
    wchar_t args[MAX_PATH + 80];
    swprintf(args, MAX_PATH + 80, L"/create /tn " TASK_NAME L" /xml \"%ls\" /f", file);
    int r = schtasks(args, out, 2000);
    DeleteFileW(file);
    if (r != 0) { swprintf(err, cap, L"Could not add the task that starts QuickEventSearch with Windows: %ls", out); return false; }
    return true;
}

// ------------------------------------------------------------------ installed state

Options setup_default_options(void) { Options o = { true, false, true, false }; return o; }

bool setup_registered_dir(const Setup *s, wchar_t *out)
{
    wchar_t k[400]; uninstall_key(s, k);
    return reg_get(s->root, k, L"InstallLocation", out, MAX_PATH) && out[0];
}

bool setup_installed(const Setup *s, wchar_t *version, int vcap, Options *o)
{
    wchar_t k[400], ver[64], exe[MAX_PATH], run[400], v[MAX_PATH];
    uninstall_key(s, k);
    bool reg = reg_get(s->root, k, L"DisplayVersion", ver, 64);
    setup_file(s, EXE_NAME, exe);
    bool inst = reg || exists(exe);
    if (version) { wcsncpy(version, reg ? ver : L"", vcap - 1); version[vcap - 1] = 0; }
    if (o)
    {
        if (!inst) *o = setup_default_options();
        else
        {
            bool task = s->use_task && has_task();
            run_key(s, run);
            o->start_menu = exists(s->start_menu_lnk);
            o->desktop = exists(s->desktop_lnk);
            o->autostart = task || reg_get(s->root, run, RUN_VALUE, v, MAX_PATH);
            o->elevated = task;
        }
    }
    return inst;
}

int setup_compare_versions(const wchar_t *a, const wchar_t *b)
{
    bool ha = a && a[0], hb = b && b[0];
    if (!ha || !hb) return ha == hb ? 0 : ha ? 1 : -1;
    for (int k = 0; k < 4; k++)
    {
        long x = wcstol(a, (wchar_t **)&a, 10), y = wcstol(b, (wchar_t **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    return 0;
}

// ------------------------------------------------------------------ install and uninstall

static void set_shortcut(const Setup *s, const wchar_t *lnk, bool want)
{
    if (!lnk[0]) return;
    wchar_t exe[MAX_PATH], icon[MAX_PATH];
    setup_file(s, EXE_NAME, exe); setup_file(s, ICON_NAME, icon);
    if (want) make_shortcut(lnk, exe, icon, L"Instant search in the Windows event logs");
    else DeleteFileW(lnk);
}

static bool register_uninstall(const Setup *s, const wchar_t *version)
{
    wchar_t k[400], un[MAX_PATH], icon[MAX_PATH], v[MAX_PATH + 20];
    uninstall_key(s, k);
    setup_file(s, UNINST_NAME, un); setup_file(s, ICON_NAME, icon);
    bool ok = reg_str(s->root, k, L"DisplayName", PRODUCT) && reg_str(s->root, k, L"DisplayVersion", version) &&
              reg_str(s->root, k, L"Publisher", PUBLISHER) && reg_str(s->root, k, L"InstallLocation", s->dir) &&
              reg_str(s->root, k, L"DisplayIcon", icon);
    swprintf(v, MAX_PATH + 20, L"\"%ls\"", un); ok = ok && reg_str(s->root, k, L"UninstallString", v);
    swprintf(v, MAX_PATH + 20, L"\"%ls\" /quiet", un); ok = ok && reg_str(s->root, k, L"QuietUninstallString", v);
    ok = ok && reg_dword(s->root, k, L"NoModify", 1) && reg_dword(s->root, k, L"NoRepair", 1);
    // EstimatedSize: the files in the install folder, in KB
    ULONGLONG bytes = 0;
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\*", s->dir);
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) bytes += ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow; while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return ok && reg_dword(s->root, k, L"EstimatedSize", (DWORD)(bytes / 1024));
}

static ExitCode install_inner(const Setup *s, const Payload *p, const wchar_t *version, Options o, wchar_t *msg, int cap)
{
    if (!p->app.data || p->app.size < 1024) { swprintf(msg, cap, L"This setup file is incomplete (%ls is missing). Build it with build-native.cmd.", EXE_NAME); return EXIT_PREREQ; }
    if (running_count() > 0) { swprintf(msg, cap, L"QuickEventSearch is running. Close it and try again."); return EXIT_RUNNING; }
    wchar_t exe[MAX_PATH], tmp[MAX_PATH], f[MAX_PATH], data[MAX_PATH], err[600];
    setup_file(s, EXE_NAME, exe);
    say(s, L"Installing to %ls", s->dir);
    int r = SHCreateDirectoryExW(NULL, s->dir, NULL);
    if (r != ERROR_SUCCESS && r != ERROR_ALREADY_EXISTS && r != ERROR_FILE_EXISTS) { SetLastError(r); last_error(msg, cap, L"Could not create", s->dir); return EXIT_ERROR; }
    // Written next to the old file, then swapped, so a failed copy never leaves half a program.
    swprintf(tmp, MAX_PATH, L"%ls.new", exe);
    if (!write_all(tmp, &p->app)) { last_error(msg, cap, L"Could not write", tmp); return EXIT_ERROR; }
    if (!retrying(op_move, exe, tmp)) { last_error(msg, cap, L"Could not replace", exe); DeleteFileW(tmp); return EXIT_ERROR; }
    setup_file(s, ICON_NAME, f);
    if (!write_all(f, &p->icon)) { last_error(msg, cap, L"Could not write", f); return EXIT_ERROR; }
    if (p->guide.data && p->guide.size)
    {
        setup_file(s, GUIDE_NAME, f);
        if (!write_all(f, &p->guide)) { last_error(msg, cap, L"Could not write", f); return EXIT_ERROR; }
    }
    if (p->uninstaller.data && p->uninstaller.size)
    {
        setup_file(s, UNINST_NAME, f);
        if (!retrying(op_write, f, &p->uninstaller)) { last_error(msg, cap, L"Could not write", f); return EXIT_ERROR; }
    }
    setup_data_dir(s, data);
    say(s, L"Preparing the data folder %ls", data);
    CreateDirectoryW(data, NULL);
    if (!allow_users_write(data)) { last_error(msg, cap, L"Could not let all users write to", data); return EXIT_ERROR; }

    say(s, L"Creating shortcuts");
    set_shortcut(s, s->start_menu_lnk, o.start_menu);
    if (s->guide_lnk[0])
    {
        setup_file(s, GUIDE_NAME, f);
        if (o.start_menu && exists(f)) make_shortcut(s->guide_lnk, f, NULL, L"QuickEventSearch user guide");
        else DeleteFileW(s->guide_lnk);
    }
    set_shortcut(s, s->desktop_lnk, o.desktop);
    bool elevated = o.autostart && o.elevated;
    if (s->use_task && !set_task(exe, elevated, err, 600)) { swprintf(msg, cap, L"%ls", err); return EXIT_ERROR; }
    wchar_t run[400], v[MAX_PATH + 20];
    run_key(s, run);
    swprintf(v, MAX_PATH + 20, L"\"%ls\" -hidden", exe);
    if (o.autostart && !elevated) { if (!reg_str(s->root, run, RUN_VALUE, v)) { swprintf(msg, cap, L"Could not add QuickEventSearch to the programs that start with Windows."); return EXIT_ERROR; } }
    else reg_delete_value(s->root, run, RUN_VALUE);

    say(s, L"Adding QuickEventSearch to Settings > Apps");
    if (!register_uninstall(s, version)) { swprintf(msg, cap, L"Could not add QuickEventSearch to Settings > Apps (the registry)."); return EXIT_ERROR; }

    say(s, L"Testing the installed program");
    wchar_t cmd[MAX_PATH + 20], out[2000];
    swprintf(cmd, MAX_PATH + 20, L"\"%ls\" --self-test", exe);
    int code = setup_run(cmd, out, 2000, 30000);
    for (size_t l = wcslen(out); l && (out[l - 1] == '\n' || out[l - 1] == '\r'); ) out[--l] = 0;
    if (code != 0)
    {
        swprintf(msg, cap, L"QuickEventSearch was installed but its self-test failed: %ls", code == -1 ? L"it did not start or did not finish in 30 seconds" : out);
        return EXIT_ERROR;
    }
    swprintf(msg, cap, L"QuickEventSearch %ls is installed. Self-test passed: %ls", version, out);
    return EXIT_OK;
}

ExitCode setup_install(const Setup *s, const Payload *p, const wchar_t *version, Options o, wchar_t *msg, int cap)
{
    setup_log(L"Install %ls started, start menu %d, desktop %d, start with Windows %d, as administrator %d, folder %ls",
              version, o.start_menu, o.desktop, o.autostart, o.elevated, s->dir);
    ExitCode c = install_inner(s, p, version, o, msg, cap);
    setup_log(c == EXIT_OK ? L"  %ls" : L"  ERROR %ls", msg);
    return c;
}

ExitCode setup_uninstall(const Setup *s, bool delete_data, wchar_t *msg, int cap)
{
    setup_log(L"Uninstall started, delete data: %d, folder %ls", delete_data, s->dir);
    if (running_count() > 0) { swprintf(msg, cap, L"QuickEventSearch is running. Close it and try again."); setup_log(L"  ERROR %ls", msg); return EXIT_RUNNING; }
    wchar_t exe[MAX_PATH], k[400], run[400], data[MAX_PATH], f[MAX_PATH];
    setup_file(s, EXE_NAME, exe);
    say(s, L"Removing shortcuts and start with Windows");
    const wchar_t *lnks[] = { s->start_menu_lnk, s->desktop_lnk, s->guide_lnk };
    for (int i = 0; i < 3; i++) if (lnks[i][0]) DeleteFileW(lnks[i]);
    run_key(s, run); reg_delete_value(s->root, run, RUN_VALUE);
    if (s->use_task) { wchar_t err[600]; set_task(exe, false, err, 600); }
    uninstall_key(s, k);
    RegDeleteTreeW(s->root, k); RegDeleteKeyW(s->root, k);
    say(s, L"Removing the program");
    if (!retrying(op_delete, exe, NULL))
    {
        swprintf(msg, cap, L"%ls is in use (is it still running?).", EXE_NAME);
        setup_log(L"  ERROR %ls", msg);
        return EXIT_RUNNING;
    }
    setup_data_dir(s, data);
    if (delete_data && exists(data)) { say(s, L"Deleting the index and settings"); delete_tree(data); }
    // Only setup's own files: the folder may be one the user chose and share with other things.
    const wchar_t *names[] = { EXE_NAME L".new", UNINST_NAME, ICON_NAME, GUIDE_NAME, SETUP_NAME };
    for (int i = 0; i < 5; i++)
    {
        setup_file(s, names[i], f);
        if (exists(f) && !DeleteFileW(f)) schedule_delete(f);   // the running uninstaller removes itself after it exits
    }
    if (dir_empty(s->dir)) RemoveDirectoryW(s->dir);
    if (delete_data) swprintf(msg, cap, L"QuickEventSearch has been removed.");
    else swprintf(msg, cap, L"QuickEventSearch has been removed. Your index and settings were kept in %ls.", data);
    setup_log(L"  %ls", msg);
    return EXIT_OK;
}

// ------------------------------------------------------------------ requirements

static Check *add_check(Check *out, int *n, int cap, CheckStatus st, const wchar_t *name, const wchar_t *fix)
{
    if (*n >= cap) return NULL;
    Check *c = &out[(*n)++];
    c->status = st; wcsncpy(c->name, name, 39); c->name[39] = 0; c->detail[0] = 0;
    wcsncpy(c->fix, fix ? fix : L"", 239); c->fix[239] = 0;
    return c;
}

// The folder, or the nearest existing folder above it.
static bool nearest_existing(const wchar_t *dir, wchar_t *out)
{
    if (!GetFullPathNameW(dir, MAX_PATH, out, NULL)) return false;
    for (;;)
    {
        DWORD a = GetFileAttributesW(out);
        if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return true;
        wchar_t *sl = wcsrchr(out, '\\');
        if (!sl || sl - out < 2 || !sl[1]) return false;   // no parent, or a drive root ("Q:\") that is not there
        *sl = 0;
        if (wcslen(out) == 2 && out[1] == ':') wcscat(out, L"\\");
    }
}

int setup_checks(const wchar_t *dir, Check *out, int cap)
{
    int n = 0;
    Check *c;
    wchar_t build[32], display[64];
    const wchar_t *cv = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    if (!reg_get(HKEY_LOCAL_MACHINE, cv, L"CurrentBuild", build, 32)) { c = add_check(out, &n, cap, CHECK_INFO, L"Windows", NULL); if (c) wcscpy(c->detail, L"Version could not be read."); }
    else
    {
        int b = _wtoi(build);
        reg_get(HKEY_LOCAL_MACHINE, cv, L"DisplayVersion", display, 64);
        const wchar_t *name = b >= 22000 ? L"Windows 11" : b >= 10240 ? L"Windows 10" : L"Windows";
        c = add_check(out, &n, cap, b >= 10240 ? CHECK_PASS : CHECK_WARN, L"Windows",
                      b >= 10240 ? NULL : L"QuickEventSearch is made for Windows 10 and 11; older versions are not tested.");
        if (c) swprintf(c->detail, 600, L"%ls%ls%ls (build %d)", name, display[0] ? L" " : L"", display, b);
    }
    wchar_t folder_up[MAX_PATH];
    bool found = nearest_existing(dir, folder_up);
    ULARGE_INTEGER freeb;
    if (found && GetDiskFreeSpaceExW(folder_up, &freeb, NULL, NULL))
    {
        double gb = freeb.QuadPart / 1073741824.0;
        CheckStatus st = freeb.QuadPart < (100ULL << 20) ? CHECK_FAIL : freeb.QuadPart < (1024ULL << 20) ? CHECK_WARN : CHECK_PASS;
        c = add_check(out, &n, cap, st, L"Disk space", st == CHECK_FAIL ? L"Free at least 1 GB; the index needs room." : st == CHECK_WARN ? L"Indexing millions of events needs a few hundred MB." : NULL);
        if (c) swprintf(c->detail, 600, L"%.1f GB free", gb);
    }
    bool can = false;
    if (found)
    {
        wchar_t probe[MAX_PATH];
        swprintf(probe, MAX_PATH, L"%ls%lsquickeventsearch-write-test-%lu.tmp", folder_up, folder_up[wcslen(folder_up) - 1] == '\\' ? L"" : L"\\", GetTickCount());
        HANDLE h = CreateFileW(probe, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_FLAG_DELETE_ON_CLOSE, NULL);
        if (h != INVALID_HANDLE_VALUE) { can = true; CloseHandle(h); }
    }
    c = add_check(out, &n, cap, can ? CHECK_PASS : CHECK_FAIL, L"Install folder", can ? NULL : L"Allow setup to run as administrator, or choose another folder.");
    if (c) swprintf(c->detail, 600, can ? L"%ls can be written." : L"Cannot write to %ls.", dir);

    int logs = 0;
    EVT_HANDLE en = EvtOpenChannelEnum(NULL, 0);
    if (en)
    {
        wchar_t name[512]; DWORD used;
        while (EvtNextChannelPath(en, 512, name, &used)) logs++;
        EvtClose(en);
    }
    c = add_check(out, &n, cap, logs > 0 ? CHECK_PASS : CHECK_WARN, L"Event logs",
                  logs > 0 ? NULL : L"The Windows Event Log service must be running (services.msc > Windows Event Log).");
    if (c) swprintf(c->detail, 600, logs > 0 ? L"%d logs on this computer." : L"The logs could not be listed.", logs);
    c = add_check(out, &n, cap, CHECK_INFO, L"Security log", NULL);
    if (c) wcscpy(c->detail, L"QuickEventSearch runs with normal rights and reads every log except Security. "
                             L"Restart as administrator (Settings), or start with Windows with administrator rights, to read it too.");
    wchar_t lines[8][320];
    int r = setup_running(lines, 8);
    if (r > 0 && (c = add_check(out, &n, cap, CHECK_INFO, L"QuickEventSearch", L"Setup asks it to save and close when you install.")))
    {
        wcscpy(c->detail, L"Running now: ");
        for (int i = 0; i < r; i++) { if (i) wcscat(c->detail, L"; "); if (wcslen(c->detail) + wcslen(lines[i]) < 590) wcscat(c->detail, lines[i]); }
        wcscat(c->detail, L".");
    }
    return n;
}

bool setup_checks_failed(const Check *c, int n) { for (int i = 0; i < n; i++) if (c[i].status == CHECK_FAIL) return true; return false; }
