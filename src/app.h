// The window's parts: settings (settings.c), JSON (json.c), dialogs (dialogs.c). QuickSearchN's app.h, adapted.
#pragma once
#include "qes.h"

// ------------------------------------------------------------------ JSON (json.c, QuickSearchN's reader and writer)

typedef enum { J_NULL, J_BOOL, J_NUM, J_STR, J_ARR, J_OBJ } JType;
typedef struct JVal {
    JType t;
    bool b; double n; wchar_t *s;
    struct JVal **items; wchar_t **keys; int count;   // array items, or object values with their keys
} JVal;

JVal *json_read_file(const wchar_t *path);            // NULL if missing or not JSON
bool json_write_file(const wchar_t *path, const JVal *v, wchar_t *err, int errcap);
void jfree(JVal *v);
JVal *jget(const JVal *o, const wchar_t *key);
bool jbool(const JVal *o, const wchar_t *key, bool def);
const wchar_t *jstr(const JVal *o, const wchar_t *key, const wchar_t *def);
double jnum(const JVal *o, const wchar_t *key, double def);
JVal *jnew(JType t);
JVal *jstr_new(const wchar_t *s);
JVal *jbool_new(bool b);
JVal *jnum_new(double n);
void jadd(JVal *a, const wchar_t *key, JVal *item);   // key NULL for an array
void jset(JVal *o, const wchar_t *key, JVal *v);

// ------------------------------------------------------------------ settings (settings.c)

// The list's columns (COL_* in qes.h); the first five are always shown. The sort keys are the same.
#define COL_FIXED 5

typedef struct { wchar_t *name, *search, *macro; SearchOptions opts; } Filter;
typedef struct { wchar_t *name, *search, *filter; int sort; bool desc; } Bookmark;

typedef struct {
    int theme;                              // 0 system, 1 light, 2 dark, 3 gray, 4 black, 5+: the extra themes (themes.h)
    SearchOptions options;                  // the Search menu
    Filter *filters; int nfilters; int filter;
    Bookmark *bookmarks; int nbookmarks;
    int sort; bool sort_desc;
    bool columns[COL_COUNT];                // the optional ones shown
    int widths[COL_COUNT];                  // 96-dpi pixels, 0: the default
    int win_x, win_y, win_w, win_h;         // 96-dpi; x -1: centred
    bool maximized;
    int left_w, right_w, detail_pct;        // the panes: tree and Actions widths (96-dpi), the event pane's share (%)
    bool hide_left, hide_right;
    bool crash_symbols;                     // CrashForensics: function names from Microsoft's symbol server (off by default)             // the tree, the Actions pane hidden (the arrows by the search box)
    int timeline_h;                         // the timeline's height (96-dpi)
    int chart;                              // the timeline's chart: 0 stacked bars, 1 lines, 2 area, 3 heat map
    int when;                               // the time window searched: 0 all, last hour, 4 hours, day, week, year
    int retention_days;
    bool close_to_tray, start_hidden, history_enabled, hotkey_enabled;
    wchar_t hotkey[64]; UINT hotkey_mods, hotkey_vk;
} AppSettings;

void settings_load(AppSettings *s);
extern bool settings_were_bad;   // settings_load found a settings.json it could not read (kept as settings.bad.json)
bool settings_save(const AppSettings *s, wchar_t *err, int errcap);   // every key this app knows; other keys kept
void settings_free(AppSettings *s);
void settings_default_filters(AppSettings *s);
// "control+shift+E", "alt+F12": false if not a valid hotkey.
bool parse_hotkey(const wchar_t *s, UINT *mods, UINT *vk);
const wchar_t *column_label(int c);
// The filters with a macro name, for query_build.
Macro *settings_macros(const AppSettings *s, int *n);

// Search history (history.json in data_dir()): newest first, at most 500.
typedef struct { wchar_t *search; int count; int64_t last; } HistItem;
HistItem *history_load(int *n);
void history_save(const HistItem *h, int n);
void history_add(HistItem **h, int *n, const wchar_t *search);
void history_clear(HistItem **h, int *n);

// ------------------------------------------------------------------ dialogs (dialogs.c)

typedef struct {
    HFONT font; int dpi; bool dark;
    COLORREF fg, bg, dim, edit_bg, accent;
    HBRUSH bg_brush, edit_brush;
} Theme;

bool dlg_filters(HWND owner, const Theme *t, AppSettings *s, const wchar_t *add_search);      // true: s changed (saved)
bool dlg_add_bookmark(HWND owner, const Theme *t, AppSettings *s, const wchar_t *search);      // true: added (saved)
bool dlg_bookmarks(HWND owner, const Theme *t, AppSettings *s, int *open);                     // *open: to apply now, or -1
wchar_t *dlg_history(HWND owner, const Theme *t, AppSettings *s, HistItem **h, int *n);       // the search chosen, or NULL
wchar_t *dlg_advanced(HWND owner, const Theme *t, const wchar_t *log);                       // Filter Current Log: the search built
void dlg_syntax(HWND owner, const Theme *t);
bool dlg_busy(void);   // a modal dialog is open: no other may open (a tray or hotkey command meanwhile)
void dlg_about(HWND owner, const Theme *t, const wchar_t *index_path, int64_t events, int logs);

// Settings: true when OK saved them. *action: 0 nothing, 1 rebuild the index, 2 restart as administrator.
bool dlg_settings(HWND owner, const Theme *t, AppSettings *s, const wchar_t *index_path, int *action);

// Event properties (Enter on an event). get(k, text, xml) fills the k-th event of the list (caller frees); it
// returns false past either end. The Previous and Next buttons move k.
typedef bool (*EventGetter)(int k, wchar_t **title, wchar_t **text, wchar_t **xml);
void dlg_event(HWND owner, const Theme *t, int k, EventGetter get);
bool dlg_event_retitle(const wchar_t *title);   // false when Event Properties is not open
void dlg_event_nav(bool prev, bool next);       // Previous and Next greyed at the ends of the results

// A text shown read-only (log properties).
void dlg_text(HWND owner, const Theme *t, const wchar_t *title, const wchar_t *text);
void dlg_text_ex(HWND owner, const Theme *t, const wchar_t *title, const wchar_t *text, const wchar_t *const *buttons, int nbuttons, void (*on_button)(int k), int w, int h);

// ------------------------------------------------------------------ the timeline (timeline.c)

#define TIMELINE_CLASS L"QuickEventSearch.Timeline"
typedef struct { HFONT font; int dpi; int chart; COLORREF bg, edge, fg, dim, line, accent; } TimelineStyle;
enum { TLN_CLICK = 1, TLN_RANGE, TLN_MENU, TLN_VIEW };   // WM_NOTIFY codes
typedef struct { NMHDR hdr; int64_t lo, hi; POINT pt; } TimelineNotify;   // RANGE: lo, hi (hi 0: cleared); MENU: pt (screen)

void timeline_register(HINSTANCE hi);
void timeline_set_data(int64_t *times, uint8_t *levels, int n, bool keep_view);   // takes the arrays
void timeline_style(const TimelineStyle *s);
void timeline_set_range(int64_t lo, int64_t hi);
void timeline_reset_zoom(void);
void timeline_zoom_to_range(void);
void timeline_view(int64_t *lo, int64_t *hi, int64_t *bin);
int timeline_bins(int64_t *first, int64_t *bin, int (**counts)[3]);
void timeline_heat(int heat[7][24]);

// ------------------------------------------------------------------ PDF (pdf.c) and reports (report.c)

typedef struct Pdf Pdf;
enum { PDF_REGULAR, PDF_BOLD, PDF_MONO };
Pdf *pdf_new(const char *footer);          // A4, 48 pt margins; the footer on every page with its number
void pdf_page(Pdf *p);
void pdf_text(Pdf *p, double x, double y, const wchar_t *s, double size, int font, COLORREF color);   // y: baseline from the top
void pdf_rect(Pdf *p, double x, double y, double w, double h, COLORREF fill);
void pdf_line(Pdf *p, double x1, double y1, double x2, double y2, double width, COLORREF color);
double pdf_width(const wchar_t *s, int n, double size, int font);
double pdf_y(Pdf *p); double pdf_left(Pdf *p); double pdf_right(Pdf *p);
void pdf_need(Pdf *p, double h); void pdf_space(Pdf *p, double h); void pdf_move(Pdf *p, double y);
void pdf_para(Pdf *p, double x, const wchar_t *s, double size, int font, COLORREF color);
void pdf_heading(Pdf *p, const wchar_t *s, double size);
void pdf_row(Pdf *p, const double *xs, int cols, const wchar_t *const *cells, double size, int font, COLORREF band);   // band -1: none
bool pdf_save(Pdf *p, const wchar_t *path, wchar_t *err, int errcap);
void pdf_free(Pdf *p);

bool write_utf8(const wchar_t *path, const wchar_t *text, wchar_t *err, int errcap);   // with a BOM (app.c)

typedef struct { const Store *store; const int *hits; int nhits; const wchar_t *search, *filter, *when, *range; } ReportInfo;
bool report_timeline(const ReportInfo *ri, const wchar_t *path, bool pdf, wchar_t *err, int errcap);   // the store read-locked
bool report_crash(const CrashReport *r, const wchar_t *path, bool pdf, wchar_t *err, int errcap);

// The themes (settings.c): the app's five, then the extra ones of themes.h.
typedef struct { bool dark; COLORREF bg, surface, surface_2, border, text, muted, accent, hover, row_sel, row_sel_text, danger, warn; } ThemeColors;
int theme_count(void);
const wchar_t *theme_name(int k);
bool theme_is_dark(int k);
bool theme_colors(int k, ThemeColors *c);
