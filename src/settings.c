// Settings (settings.json) and search history (history.json), in data_dir(). The keys this app knows are written;
// every other key in the file is kept. QuickSearchN's settings.c, adapted: no drives or folders, the event filters.
#include "app.h"
#include "themes.h"

// The themes: the five of the app, then the extra ones (themes.h).
static const wchar_t *const BaseThemes[] = { L"System", L"Light", L"Dark", L"Gray", L"Black" };
int theme_count(void) { return 5 + NEXTRA_THEMES; }
const wchar_t *theme_name(int k) { return k < 5 ? BaseThemes[k < 0 ? 0 : k] : k - 5 < NEXTRA_THEMES ? ExtraThemes[k - 5].name : L""; }
bool theme_is_dark(int k) { return k >= 5 && k - 5 < NEXTRA_THEMES && ExtraThemes[k - 5].dark; }

// An extra theme's colours (k: the theme's number, 5 and up): false for the app's own themes.
bool theme_colors(int k, ThemeColors *c)
{
    if (k < 5 || k - 5 >= NEXTRA_THEMES) return false;
    const ExtraTheme *x = &ExtraThemes[k - 5];
#define C(v) RGB(((v) >> 16) & 255, ((v) >> 8) & 255, (v) & 255)
    c->dark = x->dark; c->bg = C(x->bg); c->surface = C(x->surface); c->surface_2 = C(x->surface_2); c->border = C(x->border);
    c->text = C(x->text); c->muted = C(x->muted); c->accent = C(x->accent); c->hover = C(x->hover);
    c->row_sel = C(x->row_sel); c->row_sel_text = C(x->row_sel_text); c->danger = C(x->danger); c->warn = C(x->warn);
#undef C
    return true;
}
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

static const wchar_t *const ColumnLabels[COL_COUNT] = {
    L"Level", L"Date and Time", L"Source", L"Event ID", L"Task Category", L"Log", L"User", L"Computer", L"Process ID", L"Record", L"Message" };
static const wchar_t *const ColumnNames[COL_COUNT] = {
    L"Level", L"Time", L"Source", L"Id", L"Task", L"Log", L"User", L"Computer", L"Pid", L"Record", L"Message" };

const wchar_t *column_label(int c) { return c >= 0 && c < COL_COUNT ? ColumnLabels[c] : L""; }
static int column_from(const wchar_t *s) { for (int k = 0; k < COL_COUNT; k++) if (!_wcsicmp(s, ColumnNames[k])) return k; return -1; }

static void file_path(const wchar_t *name, wchar_t *out) { swprintf(out, MAX_PATH, L"%ls\\%ls", data_dir(), name); }

bool parse_hotkey(const wchar_t *s, UINT *mods, UINT *vk)
{
    static const struct { const wchar_t *name; UINT vk; } Named[] = {
        { L"space", VK_SPACE }, { L"enter", VK_RETURN }, { L"return", VK_RETURN }, { L"tab", VK_TAB }, { L"escape", VK_ESCAPE },
        { L"back", VK_BACK }, { L"insert", VK_INSERT }, { L"delete", VK_DELETE }, { L"home", VK_HOME }, { L"end", VK_END },
        { L"pageup", VK_PRIOR }, { L"prior", VK_PRIOR }, { L"pagedown", VK_NEXT }, { L"next", VK_NEXT }, { L"left", VK_LEFT },
        { L"right", VK_RIGHT }, { L"up", VK_UP }, { L"down", VK_DOWN }, { L"oemtilde", VK_OEM_3 }, { L"oem3", VK_OEM_3 },
        { L"oemminus", VK_OEM_MINUS }, { L"oemplus", VK_OEM_PLUS }, { L"oemcomma", VK_OEM_COMMA }, { L"oemperiod", VK_OEM_PERIOD },
        { L"oemquestion", VK_OEM_2 }, { L"oem2", VK_OEM_2 }, { L"oemsemicolon", VK_OEM_1 }, { L"oem1", VK_OEM_1 }, { L"pause", VK_PAUSE },
        { L"scroll", VK_SCROLL }, { L"apps", VK_APPS },
    };
    *mods = 0; *vk = 0;
    if (!s) return false;
    wchar_t buf[128]; wcsncpy(buf, s, 127); buf[127] = 0;
    wchar_t *ctx = NULL;
    for (wchar_t *t = wcstok(buf, L"+", &ctx); t; t = wcstok(NULL, L"+", &ctx))
    {
        while (*t == ' ') t++;
        int n = (int)wcslen(t);
        while (n > 0 && t[n - 1] == ' ') t[--n] = 0;
        _wcslwr(t);
        if (!wcscmp(t, L"control") || !wcscmp(t, L"ctrl")) { *mods |= MOD_CONTROL; continue; }
        if (!wcscmp(t, L"shift")) { *mods |= MOD_SHIFT; continue; }
        if (!wcscmp(t, L"alt")) { *mods |= MOD_ALT; continue; }
        if (!wcscmp(t, L"super") || !wcscmp(t, L"win") || !wcscmp(t, L"meta") || !wcscmp(t, L"cmd")) { *mods |= MOD_WIN; continue; }
        if (*vk) return false;
        if (n == 4 && !wcsncmp(t, L"key", 3)) { t += 3; n = 1; }
        else if (n == 6 && !wcsncmp(t, L"digit", 5)) { t += 5; n = 1; }
        if (n == 1 && iswalpha(t[0]) && t[0] < 128) *vk = (UINT)towupper(t[0]);
        else if ((n == 1 && iswdigit(t[0])) || (n == 2 && t[0] == 'd' && iswdigit(t[1]))) *vk = (UINT)t[n - 1];
        else if (t[0] == 'f' && n <= 3 && iswdigit(t[1]) && _wtoi(t + 1) >= 1 && _wtoi(t + 1) <= 24) *vk = VK_F1 + (UINT)_wtoi(t + 1) - 1;
        else if (n > 6 && !wcsncmp(t, L"numpad", 6) && iswdigit(t[6]) && n == 7) *vk = VK_NUMPAD0 + (UINT)(t[6] - '0');
        else
        {
            for (size_t k = 0; k < sizeof(Named) / sizeof(Named[0]) && !*vk; k++) if (!wcscmp(t, Named[k].name)) *vk = Named[k].vk;
            if (!*vk) return false;
        }
    }
    return *vk != 0 && *mods != 0;
}

// ------------------------------------------------------------------ filters

static void add_filter(AppSettings *s, const wchar_t *name, const wchar_t *search, const wchar_t *macro)
{
    s->filters = xrealloc(s->filters, ((size_t)s->nfilters + 1) * sizeof(Filter));
    Filter *f = &s->filters[s->nfilters++];
    f->name = wdup(name); f->search = wdup(search); f->macro = wdup(macro);
    memset(&f->opts, 0, sizeof(f->opts));
}

// The built-in filters: what people look for in the event logs. Each has a macro (crash: in a search inserts it).
void settings_default_filters(AppSettings *s)
{
    add_filter(s, L"Everything", L"", L"");
    add_filter(s, L"Errors and critical", L"level:critical;error", L"errors");
    add_filter(s, L"Warnings", L"level:warning", L"warnings");
    add_filter(s, L"Application crashes", L"<source:\"Application Error\" id:1000> | <source:\"Windows Error Reporting\" id:1001> | <source:\"Application Hang\" id:1002>", L"crash");
    add_filter(s, L"Unexpected shutdowns", L"<source:kernel-power id:41> | <log:system id:6008> | <source:bugcheck id:1001>", L"bsod");
    add_filter(s, L"Start-up and shutdown", L"<source:kernel-general id:12;13> | <source:eventlog id:6005;6006;6009> | <source:user32 id:1074>", L"boot");
    add_filter(s, L"Sign-ins", L"log:security id:4624;4625;4634;4647;4648;4672;4800;4801", L"logon");
    add_filter(s, L"Failed sign-ins", L"log:security id:4625;4771;4776", L"logonfail");
    add_filter(s, L"Services", L"source:\"Service Control Manager\"", L"services");
    add_filter(s, L"Windows Update", L"source:windowsupdateclient | log:windowsupdateclient", L"updates");
    add_filter(s, L"Installs", L"source:msiinstaller | <source:\"Windows Error Reporting\" !level:error>", L"installs");
    add_filter(s, L"PowerShell", L"log:powershell", L"ps");
    add_filter(s, L"Disks and storage", L"source:disk;ntfs;volmgr;volsnap;storport;stornvme;storahci", L"disk");
    add_filter(s, L"Network", L"source:dhcp;dns;tcpip;netbt;wlan;ndis;nlasvc", L"net");
}

Macro *settings_macros(const AppSettings *s, int *n)
{
    Macro *m = xmalloc(((size_t)s->nfilters + 1) * sizeof(Macro));
    *n = 0;
    for (int i = 0; i < s->nfilters; i++)
        if (s->filters[i].macro && s->filters[i].macro[0]) { m[*n].name = s->filters[i].macro; m[*n].search = s->filters[i].search; m[*n].opts = s->filters[i].opts; (*n)++; }
    return m;
}

static SearchOptions read_opts(const JVal *o)
{
    SearchOptions r = { 0 };
    r.match_case = jbool(o, L"MatchCase", false); r.whole_word = jbool(o, L"MatchWholeWord", false);
    r.diacritics = jbool(o, L"MatchDiacritics", false); r.regex = jbool(o, L"Regex", false);
    return r;
}

static JVal *opts_json(SearchOptions o)
{
    JVal *v = jnew(J_OBJ);
    jadd(v, L"MatchCase", jbool_new(o.match_case)); jadd(v, L"MatchWholeWord", jbool_new(o.whole_word));
    jadd(v, L"MatchDiacritics", jbool_new(o.diacritics)); jadd(v, L"Regex", jbool_new(o.regex));
    return v;
}

// ------------------------------------------------------------------ settings

bool settings_were_bad;

void settings_load(AppSettings *s)
{
    memset(s, 0, sizeof(*s));
    wchar_t path[MAX_PATH]; file_path(L"settings.json", path);
    JVal *o = json_read_file(path);
    if ((!o || o->t != J_OBJ) && GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES)
    {   // a settings file that cannot be read is kept beside (its filters and bookmarks), not lost at the next save
        wchar_t bad[MAX_PATH]; file_path(L"settings.bad.json", bad);
        CopyFileW(path, bad, FALSE);
        settings_were_bad = true;
    }
    s->theme = (int)jnum(o, L"Theme", 0);
    if (s->theme < 0 || s->theme >= theme_count()) s->theme = 0;
    s->options = read_opts(jget(o, L"Options"));
    s->sort = column_from(jstr(o, L"Sort", L"Time"));
    if (s->sort < 0) s->sort = COL_TIME;
    s->sort_desc = jbool(o, L"SortDescending", true);
    s->columns[COL_LOG] = true;
    JVal *cols = jget(o, L"Columns");
    if (cols && cols->t == J_ARR)
    {
        for (int c = COL_FIXED; c < COL_COUNT; c++) s->columns[c] = false;
        for (int i = 0; i < cols->count; i++) if (cols->items[i]->t == J_STR) { int c = column_from(cols->items[i]->s); if (c >= COL_FIXED) s->columns[c] = true; }
    }
    JVal *w = jget(o, L"ColumnWidths");
    for (int c = 0; c < COL_COUNT; c++) { s->widths[c] = (int)jnum(w, ColumnNames[c], 0); if (s->widths[c] < 0 || s->widths[c] > 3000) s->widths[c] = 0; }
    s->win_x = (int)jnum(o, L"WindowX", -1); s->win_y = (int)jnum(o, L"WindowY", -1);
    s->win_w = (int)jnum(o, L"WindowWidth", 1280); s->win_h = (int)jnum(o, L"WindowHeight", 800);
    s->maximized = jbool(o, L"Maximized", false);
    { double lw = jnum(o, L"TreeWidth", 270), rw = jnum(o, L"ActionsWidth", 210);   // a hand-edited size within reason
      s->left_w = lw >= 80 && lw <= 2000 ? (int)lw : 270; s->right_w = rw >= 80 && rw <= 2000 ? (int)rw : 210; }
    s->detail_pct = (int)jnum(o, L"EventPanePercent", 40);
    if (s->detail_pct < 10 || s->detail_pct > 80) s->detail_pct = 40;
    s->hide_left = jbool(o, L"HideTree", false); s->hide_right = jbool(o, L"HideActions", false);
    s->crash_symbols = jbool(o, L"CrashSymbols", false);
    s->timeline_h = (int)jnum(o, L"TimelineHeight", 90);
    if (s->timeline_h < 40 || s->timeline_h > 600) s->timeline_h = 90;
    s->chart = (int)jnum(o, L"TimelineChart", 0);
    if (s->chart < 0 || s->chart > 3) s->chart = 0;
    s->when = (int)jnum(o, L"When", 0);
    if (s->when < 0 || s->when > 5) s->when = 0;
    s->retention_days = (int)jnum(o, L"KeepDays", 90);
    if (s->retention_days < 1 || s->retention_days > 3650) s->retention_days = 90;
    s->close_to_tray = jbool(o, L"CloseToTray", true);
    s->start_hidden = jbool(o, L"StartHidden", false);
    s->history_enabled = jbool(o, L"KeepSearchHistory", true);
    s->hotkey_enabled = jbool(o, L"HotkeyEnabled", false);
    wcsncpy_s(s->hotkey, 64, jstr(o, L"Hotkey", L"control+alt+E"), _TRUNCATE);
    if (!parse_hotkey(s->hotkey, &s->hotkey_mods, &s->hotkey_vk)) s->hotkey_enabled = false;
    JVal *fl = jget(o, L"Filters");
    if (fl && fl->t == J_ARR && fl->count > 0)
        for (int i = 0; i < fl->count; i++)
        {
            JVal *f = fl->items[i];
            if (f->t != J_OBJ || !jstr(f, L"Name", NULL)) continue;
            add_filter(s, jstr(f, L"Name", L""), jstr(f, L"Search", L""), jstr(f, L"Macro", L""));
            s->filters[s->nfilters - 1].opts = read_opts(jget(f, L"Options"));
        }
    if (s->nfilters == 0) settings_default_filters(s);
    const wchar_t *active = jstr(o, L"Filter", L"Everything");
    for (int i = 0; i < s->nfilters; i++) if (!wcscmp(s->filters[i].name, active)) { s->filter = i; break; }   // the first of a name, as Organize filters
    JVal *bl = jget(o, L"Bookmarks");
    for (int i = 0; bl && bl->t == J_ARR && i < bl->count; i++)
    {
        JVal *b = bl->items[i];
        if (b->t != J_OBJ || !jstr(b, L"Name", NULL)) continue;
        s->bookmarks = xrealloc(s->bookmarks, ((size_t)s->nbookmarks + 1) * sizeof(Bookmark));
        Bookmark *k = &s->bookmarks[s->nbookmarks++];
        k->name = wdup(jstr(b, L"Name", L"")); k->search = jstr(b, L"Search", NULL) ? wdup(jstr(b, L"Search", NULL)) : NULL; k->filter = wdup(jstr(b, L"Filter", L""));
        k->sort = column_from(jstr(b, L"Sort", L"")); k->desc = jbool(b, L"SortDescending", true);
    }
    jfree(o);
}

void settings_free(AppSettings *s)
{
    for (int i = 0; i < s->nfilters; i++) { xfree(s->filters[i].name); xfree(s->filters[i].search); xfree(s->filters[i].macro); }
    for (int i = 0; i < s->nbookmarks; i++) { xfree(s->bookmarks[i].name); xfree(s->bookmarks[i].search); xfree(s->bookmarks[i].filter); }
    xfree(s->filters); xfree(s->bookmarks);
    memset(s, 0, sizeof(*s));
}

bool settings_save(const AppSettings *s, wchar_t *err, int errcap)
{
    wchar_t path[MAX_PATH]; file_path(L"settings.json", path);
    JVal *o = json_read_file(path);
    if (!o || o->t != J_OBJ) { jfree(o); o = jnew(J_OBJ); }
    jset(o, L"Theme", jnum_new(s->theme));
    jset(o, L"Options", opts_json(s->options));
    jset(o, L"Sort", jstr_new(ColumnNames[s->sort >= 0 && s->sort < COL_COUNT ? s->sort : COL_TIME]));
    jset(o, L"SortDescending", jbool_new(s->sort_desc));
    JVal *cols = jnew(J_ARR);
    for (int c = COL_FIXED; c < COL_COUNT; c++) if (s->columns[c]) jadd(cols, NULL, jstr_new(ColumnNames[c]));
    jset(o, L"Columns", cols);
    JVal *w = jnew(J_OBJ);
    for (int c = 0; c < COL_COUNT; c++) if (s->widths[c] > 0) jadd(w, ColumnNames[c], jnum_new(s->widths[c]));
    jset(o, L"ColumnWidths", w);
    jset(o, L"WindowX", jnum_new(s->win_x)); jset(o, L"WindowY", jnum_new(s->win_y));
    jset(o, L"WindowWidth", jnum_new(s->win_w)); jset(o, L"WindowHeight", jnum_new(s->win_h));
    jset(o, L"Maximized", jbool_new(s->maximized));
    jset(o, L"TreeWidth", jnum_new(s->left_w)); jset(o, L"ActionsWidth", jnum_new(s->right_w)); jset(o, L"EventPanePercent", jnum_new(s->detail_pct));
    jset(o, L"HideTree", jbool_new(s->hide_left)); jset(o, L"HideActions", jbool_new(s->hide_right));
    jset(o, L"CrashSymbols", jbool_new(s->crash_symbols));
    jset(o, L"TimelineHeight", jnum_new(s->timeline_h)); jset(o, L"TimelineChart", jnum_new(s->chart)); jset(o, L"When", jnum_new(s->when));
    jset(o, L"KeepDays", jnum_new(s->retention_days));
    jset(o, L"CloseToTray", jbool_new(s->close_to_tray)); jset(o, L"StartHidden", jbool_new(s->start_hidden));
    jset(o, L"KeepSearchHistory", jbool_new(s->history_enabled));
    jset(o, L"HotkeyEnabled", jbool_new(s->hotkey_enabled)); jset(o, L"Hotkey", jstr_new(s->hotkey));
    JVal *fl = jnew(J_ARR);
    for (int i = 0; i < s->nfilters; i++)
    {
        JVal *f = jnew(J_OBJ);
        jadd(f, L"Name", jstr_new(s->filters[i].name)); jadd(f, L"Search", jstr_new(s->filters[i].search));
        jadd(f, L"Macro", jstr_new(s->filters[i].macro)); jadd(f, L"Options", opts_json(s->filters[i].opts));
        jadd(fl, NULL, f);
    }
    jset(o, L"Filters", fl);
    jset(o, L"Filter", jstr_new(s->filter >= 0 && s->filter < s->nfilters ? s->filters[s->filter].name : L""));
    JVal *bl = jnew(J_ARR);
    for (int i = 0; i < s->nbookmarks; i++)
    {
        JVal *b = jnew(J_OBJ);
        const Bookmark *k = &s->bookmarks[i];
        jadd(b, L"Name", jstr_new(k->name)); if (k->search) jadd(b, L"Search", jstr_new(k->search));   /* none: the bookmark leaves the search as it is */ jadd(b, L"Filter", jstr_new(k->filter ? k->filter : L""));
        if (k->sort >= 0 && k->sort < COL_COUNT) { jadd(b, L"Sort", jstr_new(ColumnNames[k->sort])); jadd(b, L"SortDescending", jbool_new(k->desc)); }
        jadd(bl, NULL, b);
    }
    jset(o, L"Bookmarks", bl);
    bool ok = json_write_file(path, o, err, errcap);
    jfree(o);
    return ok;
}

// ------------------------------------------------------------------ history

HistItem *history_load(int *n)
{
    wchar_t path[MAX_PATH]; file_path(L"history.json", path);
    JVal *a = json_read_file(path);
    *n = 0;
    HistItem *h = NULL;
    for (int i = 0; a && a->t == J_ARR && i < a->count && *n < 500; i++)
    {
        JVal *e = a->items[i];
        if (e->t != J_OBJ || !jstr(e, L"Search", NULL)) continue;
        h = xrealloc(h, ((size_t)*n + 1) * sizeof(HistItem));
        h[*n].search = wdup(jstr(e, L"Search", L"")); h[*n].count = (int)jnum(e, L"Count", 1); h[*n].last = (int64_t)jnum(e, L"Last", 0);
        (*n)++;
    }
    jfree(a);
    return h;
}

void history_save(const HistItem *h, int n)
{
    wchar_t path[MAX_PATH]; file_path(L"history.json", path);
    JVal *a = jnew(J_ARR);
    for (int i = 0; i < n; i++)
    {
        JVal *e = jnew(J_OBJ);
        jadd(e, L"Search", jstr_new(h[i].search)); jadd(e, L"Count", jnum_new(h[i].count)); jadd(e, L"Last", jnum_new((double)h[i].last));
        jadd(a, NULL, e);
    }
    json_write_file(path, a, NULL, 0);
    jfree(a);
}

// Newest first; a search already there moves to the top and counts once more.
void history_add(HistItem **h, int *n, const wchar_t *search)
{
    if (!search || !*search) return;
    int count = 0;
    for (int i = 0; i < *n; i++)
        if (!wcscmp((*h)[i].search, search)) { count = (*h)[i].count; xfree((*h)[i].search); memmove(*h + i, *h + i + 1, (size_t)(*n - i - 1) * sizeof(HistItem)); (*n)--; break; }
    if (*n >= 500) { xfree((*h)[*n - 1].search); (*n)--; }
    *h = xrealloc(*h, ((size_t)*n + 1) * sizeof(HistItem));
    memmove(*h + 1, *h, (size_t)*n * sizeof(HistItem));
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    (*h)[0].search = wdup(search); (*h)[0].count = count + 1;
    (*h)[0].last = ((((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) - FILETIME_UNIX_EPOCH) / 10000000;
    (*n)++;
}

void history_clear(HistItem **h, int *n)
{
    for (int i = 0; i < *n; i++) xfree((*h)[i].search);
    xfree(*h); *h = NULL; *n = 0;
}
