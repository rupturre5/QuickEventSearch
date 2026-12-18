// Tests of the native setup engine (setup\engine.c), with no administrator rights: the registry under a test key in
// HKEY_CURRENT_USER, the install folder and the shortcuts in a temporary folder, no scheduled task. The self-test runs
// the real program: setup-tests.exe <path of QuickEventSearch.exe>.
#define COBJMACROS
#include "..\setup\setup.h"
#include <objbase.h>
#include <stdio.h>
#include <string.h>

static int pass, fail;
static void check(bool ok, const char *what) { if (ok) pass++; else { fail++; printf("  FAIL %s\n", what); } }

static bool exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static Blob read_file(const wchar_t *path)
{
    Blob b = { 0 };
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return b;
    DWORD size = GetFileSize(h, NULL), got = 0;
    void *data = malloc(size);
    if (data && ReadFile(h, data, size, &got, NULL) && got == size) { b.data = data; b.size = size; }
    CloseHandle(h);
    return b;
}

static bool reg_has(const Setup *s, const wchar_t *sub, const wchar_t *name, wchar_t *out)
{
    wchar_t k[400]; swprintf(k, 400, L"%ls\\%ls", s->reg_base, sub);
    DWORD size = MAX_PATH * sizeof(wchar_t);
    wchar_t tmp[MAX_PATH];
    if (!out) out = tmp;
    return RegGetValueW(s->root, k, name, RRF_RT_ANY, NULL, out, &size) == ERROR_SUCCESS;
}

static void write_text(const wchar_t *path, const char *text)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w; WriteFile(h, text, (DWORD)strlen(text), &w, NULL); CloseHandle(h);
}

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2) { printf("usage: setup-tests.exe <QuickEventSearch.exe>\n"); return 2; }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    wchar_t tmp[MAX_PATH], base[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(base, MAX_PATH, L"%lsqes-setup-test-%lu", tmp, GetCurrentProcessId());
    CreateDirectoryW(base, NULL);
    // the data folder is the program's own (%LOCALAPPDATA%\QuickEventSearch): here a test one, never the real one
    wchar_t home[MAX_PATH]; swprintf(home, MAX_PATH, L"%ls\\data", base);
    SetEnvironmentVariableW(L"QUICKEVENTSEARCH_HOME", home);

    Setup s = { 0 };
    s.root = HKEY_CURRENT_USER;
    swprintf(s.reg_base, 200, L"Software\\QuickEventSearchSetupTest-%lu\\CurrentVersion", GetCurrentProcessId());
    swprintf(s.dir, MAX_PATH, L"%ls\\Program Files\\QuickEventSearch", base);
    swprintf(s.start_menu_lnk, MAX_PATH, L"%ls\\Start\\QuickEventSearch.lnk", base);
    swprintf(s.guide_lnk, MAX_PATH, L"%ls\\Start\\QuickEventSearch User Guide.lnk", base);
    swprintf(s.desktop_lnk, MAX_PATH, L"%ls\\Desktop\\QuickEventSearch.lnk", base);
    s.use_task = false;

    printf("-- versions\n");
    check(setup_compare_versions(L"1.1.8", L"1.1.10") < 0 && setup_compare_versions(L"1.2.0", L"1.1.9") > 0 && setup_compare_versions(L"1.1.8", L"1.1.8") == 0, "version order");
    check(setup_compare_versions(L"", L"0.1.0") < 0 && setup_compare_versions(L"", L"") == 0, "an unknown version is the oldest");

    printf("-- requirements\n");
    Check checks[16];
    int n = setup_checks(s.dir, checks, 16);
    bool windows = false, space = false, folder = false, logs = false;
    for (int i = 0; i < n; i++)
    {
        windows |= !wcscmp(checks[i].name, L"Windows") && checks[i].status == CHECK_PASS;
        space |= !wcscmp(checks[i].name, L"Disk space");
        folder |= !wcscmp(checks[i].name, L"Install folder") && checks[i].status == CHECK_PASS;
        logs |= !wcscmp(checks[i].name, L"Event logs") && checks[i].status == CHECK_PASS;
    }
    check(windows && space && folder && logs && !setup_checks_failed(checks, n), "Windows, disk space, a writable folder (not made yet), the event logs");
    n = setup_checks(L"Q:\\nowhere\\at all", checks, 16);
    check(setup_checks_failed(checks, n), "a folder on a drive that is not there fails");

    printf("-- install\n");
    wchar_t ver[64];
    Options o;
    check(!setup_installed(&s, ver, 64, &o) && o.start_menu && !o.desktop && o.autostart && !o.elevated, "not installed: the default options");
    Payload p = { 0 };
    wchar_t msg[1200];
    check(setup_install(&s, &p, L"1.1.8", o, msg, 1200) == EXIT_PREREQ, "no program inside: requirement error, nothing installed");
    check(!exists(s.dir), "nothing was made");
    p.app = read_file(argv[1]);
    check(p.app.size > 100000, "the program to install was read");
    static const char ico[] = "icon", guide[] = "%PDF-1.7 guide", un[] = "uninstaller";
    p.icon.data = ico; p.icon.size = sizeof(ico);
    p.guide.data = guide; p.guide.size = sizeof(guide);
    p.uninstaller.data = un; p.uninstaller.size = sizeof(un);
    ExitCode c = setup_install(&s, &p, L"1.1.8", o, msg, 1200);
    wprintf(L"    %ls\n", msg);
    check(c == EXIT_OK, "install");
    wchar_t f[MAX_PATH], v[MAX_PATH];
    const wchar_t *files[] = { EXE_NAME, UNINST_NAME, ICON_NAME, GUIDE_NAME };
    bool all = true;
    for (int i = 0; i < 4; i++) { setup_file(&s, files[i], f); all &= exists(f); }
    setup_file(&s, EXE_NAME L".new", f);
    check(all && !exists(f), "the program, uninstaller, icon and guide are in the folder (no .new left)");
    setup_data_dir(&s, f);
    setup_file(&s, L"data", v);
    check(!wcscmp(f, home) && !exists(v), "the data folder is the program's own, none in the install folder");
    check(exists(s.start_menu_lnk) && exists(s.guide_lnk) && !exists(s.desktop_lnk), "Start menu and guide shortcuts, no desktop shortcut");
    check(reg_has(&s, L"Uninstall\\" UNINSTALL_KEY_NAME, L"DisplayVersion", v) && !wcscmp(v, L"1.1.8"), "Settings > Apps: the version");
    check(reg_has(&s, L"Uninstall\\" UNINSTALL_KEY_NAME, L"InstallLocation", v) && !wcscmp(v, s.dir), "Settings > Apps: the folder");
    check(reg_has(&s, L"Uninstall\\" UNINSTALL_KEY_NAME, L"UninstallString", v) && wcsstr(v, UNINST_NAME) != NULL, "Settings > Apps: the uninstaller");
    check(reg_has(&s, L"Uninstall\\" UNINSTALL_KEY_NAME, L"DisplayName", v) && !wcscmp(v, PRODUCT), "Settings > Apps: the name");
    check(reg_has(&s, L"Run", RUN_VALUE, v) && wcsstr(v, L"-hidden") != NULL, "start with Windows (hidden)");
    check(setup_installed(&s, ver, 64, &o) && !wcscmp(ver, L"1.1.8") && o.start_menu && !o.desktop && o.autostart, "installed: version and options read back");
    check(setup_registered_dir(&s, v) && !wcscmp(v, s.dir), "the registered folder");

    printf("-- update\n");
    setup_data_dir(&s, f); CreateDirectoryW(f, NULL); wcscat(f, L"\\settings.json");
    write_text(f, "{ \"theme\": \"Dark\" }");
    o.desktop = true; o.autostart = false; o.start_menu = false;
    c = setup_install(&s, &p, L"1.1.9", o, msg, 1200);
    check(c == EXIT_OK, "update with other options");
    check(exists(s.desktop_lnk) && !exists(s.start_menu_lnk) && !exists(s.guide_lnk), "the shortcuts follow the options");
    check(!reg_has(&s, L"Run", RUN_VALUE, NULL), "start with Windows removed");
    check(setup_installed(&s, ver, 64, &o) && !wcscmp(ver, L"1.1.9"), "the new version is registered");
    check(exists(f), "the settings are kept");

    printf("-- uninstall\n");
    c = setup_uninstall(&s, false, msg, 1200);
    check(c == EXIT_OK && wcsstr(msg, L"kept") != NULL, "uninstall, keeping the data");
    all = true;
    for (int i = 0; i < 4; i++) { wchar_t g[MAX_PATH]; setup_file(&s, files[i], g); all &= !exists(g); }
    check(all && exists(f), "the program files are gone, the data stays");
    check(!exists(s.desktop_lnk) && !reg_has(&s, L"Uninstall\\" UNINSTALL_KEY_NAME, L"DisplayVersion", NULL), "no shortcut, no Apps entry");
    check(!setup_installed(&s, ver, 64, NULL), "not installed any more");
    CreateDirectoryW(s.dir, NULL);   // the folder, emptied, was removed: the user's own file is put back in it
    setup_file(&s, L"mine.txt", v); write_text(v, "a file of the user's");
    o = setup_default_options();
    check(setup_install(&s, &p, L"1.1.8", o, msg, 1200) == EXIT_OK, "install again");
    c = setup_uninstall(&s, true, msg, 1200);
    check(c == EXIT_OK, "uninstall with the data");
    setup_data_dir(&s, f);
    check(!exists(f) && exists(v) && exists(s.dir), "the data is gone; a file setup did not put there stays, and so does its folder");
    DeleteFileW(v);
    check(setup_uninstall(&s, true, msg, 1200) == EXIT_OK && !exists(s.dir), "an empty folder is removed");

    printf("-- self-test failure\n");
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH); wcscat(sys, L"\\whoami.exe");
    Payload bad = p; bad.app = read_file(sys);
    c = setup_install(&s, &bad, L"1.1.8", o, msg, 1200);
    check(c == EXIT_ERROR && wcsstr(msg, L"self-test failed") != NULL, "a program whose self-test fails is reported");
    setup_uninstall(&s, true, msg, 1200);

    // clean up
    wchar_t k[300]; swprintf(k, 300, L"Software\\QuickEventSearchSetupTest-%lu", GetCurrentProcessId());
    RegDeleteTreeW(HKEY_CURRENT_USER, k); RegDeleteKeyW(HKEY_CURRENT_USER, k);
    wchar_t d[MAX_PATH];
    swprintf(d, MAX_PATH, L"%ls\\Start", base); RemoveDirectoryW(d);
    swprintf(d, MAX_PATH, L"%ls\\Desktop", base); RemoveDirectoryW(d);
    swprintf(d, MAX_PATH, L"%ls\\Program Files", base); RemoveDirectoryW(d);
    RemoveDirectoryW(home);
    RemoveDirectoryW(base);
    printf("Setup tests: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
