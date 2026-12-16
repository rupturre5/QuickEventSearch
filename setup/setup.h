// QuickEventSearch setup logic, separate from the window so it can be tested (taken from QuickSearchN's setup).
// Installs for all users (HKEY_LOCAL_MACHINE, all-users shortcuts; setup runs as administrator) into a folder of the
// user's choice, by default Program Files\QuickEventSearch. Settings and the index live in <install>\data, which
// all users may write. It has its own folder, Apps entry, shortcuts and start entry. A running copy is asked to save and exit; it is ended only when the user agrees.
// Start with Windows: a Run entry (normal rights), or with administrator rights a scheduled task at sign-in.
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdbool.h>

typedef enum { EXIT_OK = 0, EXIT_ERROR = 1, EXIT_RUNNING = 2, EXIT_PREREQ = 3 } ExitCode;

#define PRODUCT     L"QuickEventSearch"
#define PUBLISHER   L"Alexandru Gabriel Vasile"
#define EXE_NAME    L"QuickEventSearch.exe"
#define UNINST_NAME L"QuickEventSearch-Uninstall.exe"
#define SETUP_NAME  L"QuickEventSearch-Setup.exe"
#define ICON_NAME   L"QuickEventSearch.ico"
#define GUIDE_NAME  L"QuickEventSearch-User-Guide.pdf"
#define UNINSTALL_KEY_NAME L"QuickEventSearch"   // under ...\Uninstall
#define RUN_VALUE   L"QuickEventSearch"          // under ...\Run
#define TASK_NAME   L"QuickEventSearch"
#define EXIT_EVENT  L"Global\\QuickEventSearch.Exit"   // the program waits on it (app.c)

typedef struct { bool start_menu, desktop, autostart, elevated; } Options;

typedef struct { const void *data; DWORD size; } Blob;
typedef struct { Blob app, uninstaller, icon, guide; } Payload;

typedef struct {
    HKEY root;                       // HKEY_LOCAL_MACHINE (tests: HKEY_CURRENT_USER)
    wchar_t reg_base[200];           // Software\Microsoft\Windows\CurrentVersion (tests: a key of their own)
    wchar_t dir[MAX_PATH];           // the install folder
    wchar_t start_menu_lnk[MAX_PATH], guide_lnk[MAX_PATH], desktop_lnk[MAX_PATH];
    bool use_task;                   // start with administrator rights through a scheduled task (tests: off)
    void (*progress)(const wchar_t *text);
} Setup;

// Where each file goes, from s->dir.
void setup_file(const Setup *s, const wchar_t *name, wchar_t *out);   // <dir>\<name>
void setup_data_dir(const Setup *s, wchar_t *out);                    // <dir>\data

// An all-users install: HKEY_LOCAL_MACHINE, the common Start menu and desktop. dir NULL: the default folder.
void setup_init_all_users(Setup *s, const wchar_t *dir);
void setup_default_dir(wchar_t *out);                                 // Program Files\QuickEventSearch

bool setup_registered_dir(const Setup *s, wchar_t *out);              // the folder of the registered install
// Installed (registered, or the program is in the folder): its version ("" if unknown) and options.
bool setup_installed(const Setup *s, wchar_t *version, int vcap, Options *o);
Options setup_default_options(void);

// Running copies of QuickEventSearch.exe (any session): a line each with version and location.
int setup_running(wchar_t lines[][320], int cap);
// Asks them to save and exit and waits up to ms; with force, ends what is left. True when none runs.
bool setup_close_running(const Setup *s, DWORD ms, bool force);

ExitCode setup_install(const Setup *s, const Payload *p, const wchar_t *version, Options o, wchar_t *msg, int cap);
ExitCode setup_uninstall(const Setup *s, bool delete_data, wchar_t *msg, int cap);

// "1.1.8" order; an unknown (empty) version counts as oldest.
int setup_compare_versions(const wchar_t *a, const wchar_t *b);

// The requirements shown before installing.
typedef enum { CHECK_PASS, CHECK_INFO, CHECK_WARN, CHECK_FAIL } CheckStatus;
typedef struct { CheckStatus status; wchar_t name[40], detail[600], fix[240]; } Check;
int setup_checks(const wchar_t *dir, Check *out, int cap);
bool setup_checks_failed(const Check *c, int n);

void setup_log(const wchar_t *fmt, ...);   // %TEMP%\QuickEventSearch-setup.log
void setup_log_path(wchar_t *out);
// Runs a command line hidden, collecting its output; the exit code, or -1 if it could not start or timed out.
int setup_run(const wchar_t *cmdline, wchar_t *out, int cap, DWORD timeout_ms);
