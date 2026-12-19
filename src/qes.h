// QuickEventSearch (C, Win32): shared declarations. util.c comes from QuickSearchN unchanged.
#pragma once
#ifndef UNICODE
#define UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winevt.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// ------------------------------------------------------------------ memory and text (util.c)

extern bool qes_console;   // the command-line tool: errors go to stderr, never to a message box
void *xmalloc(size_t n);
void *xcalloc(size_t count, size_t size);
void *xrealloc(void *p, size_t n);
void xfree(void *p);
wchar_t *wdup(const wchar_t *s);
wchar_t *wdupn(const wchar_t *s, int n);

// A growable UTF-16 string.
typedef struct { wchar_t *s; int len, cap; } WBuf;
void wb_init(WBuf *b);
void wb_free(WBuf *b);
void wb_clear(WBuf *b);
void wb_addn(WBuf *b, const wchar_t *s, int n);
void wb_add(WBuf *b, const wchar_t *s);
void wb_addc(WBuf *b, wchar_t c);

// UTF-8 <-> UTF-16 (lone surrogates become U+FFFD). Return the length written.
int utf8_to_w(const uint8_t *s, int len, wchar_t *out, int cap);
int w_to_utf8(const wchar_t *s, int len, uint8_t *out, int cap);
wchar_t *utf8_to_wdup(const uint8_t *s, int len);
void w_lower(wchar_t *s, int len);
wchar_t *w_lower_dup(const wchar_t *s, int len);
wchar_t fold_char(wchar_t c);
void w_fold(wchar_t *s, int len);
bool w_is_ascii(const wchar_t *s, int len);
bool w_wildcard(const wchar_t *p, int plen, const wchar_t *s, int slen);

// Local date and time <-> unix seconds (UTC), with the Windows time zone rules of that year.
typedef struct { int y, mo, d, h, mi, s; } LocalTime;
int64_t local_to_unix(LocalTime t);
int64_t ft_local(int64_t ft);          // a UTC FILETIME on the local clock, with that moment's offset
int64_t ft_from_local(int64_t lft);    // and back
LocalTime local_now(void);
int64_t days_from_civil(int y, int m, int d);
void civil_from_days(int64_t z, int *y, int *m, int *d);
LocalTime lt_add_days(LocalTime t, int days);
LocalTime lt_add_months(LocalTime t, int months);
int lt_weekday(LocalTime t);   // 0 = Monday
int date_order(void);          // Windows short date order: 0 M/D/Y, 1 D/M/Y, 2 Y/M/D

// ------------------------------------------------------------------ event logs (evt.c)

// Channel types, as EvtChannelConfigType gives them.
enum { CHANNEL_ADMIN = 0, CHANNEL_OPERATIONAL = 1, CHANNEL_ANALYTIC = 2, CHANNEL_DEBUG = 3 };

typedef struct {
    wchar_t *name;          // "Microsoft-Windows-Kernel-Power/Thermal-Operational"
    int type;               // CHANNEL_*
    bool enabled;
    int64_t records;        // -1: unknown (not readable, for example Security without administrator rights)
} Channel;

// Every channel of this computer, sorted by name (case ignored). *n receives the count; NULL if none could be listed.
// with_counts: also the number of records of each (slower: opens every log).
Channel *evt_channels(int *n, bool with_counts);
void evt_channels_free(Channel *c, int n);
bool evt_is_windows_log(const wchar_t *name);   // Application, Security, Setup, System, ForwardedEvents

// One event, read for the list (M0: straight from the log; M1 replaces this with the index).
typedef struct {
    uint8_t level;          // 0 LogAlways, 1 Critical, 2 Error, 3 Warning, 4 Information, 5 Verbose
    uint16_t id;
    uint16_t task;
    int64_t time;           // FILETIME, UTC
    uint64_t record;
    wchar_t *provider;
    wchar_t *task_name;     // "" when the publisher names none
} EventRow;

// The newest events of a channel, newest first, at most max. *n receives the count; *err an error message (or "").
EventRow *evt_read_latest(const wchar_t *channel, int max, int *n, wchar_t *err, int errcap);
void evt_rows_free(EventRow *r, int n);
// The message of one event (as Event Viewer's General tab shows it), by channel and record id. Caller frees.
wchar_t *evt_message(const wchar_t *channel, uint64_t record);
// The event as XML (Details > XML View). Caller frees.
wchar_t *evt_xml(const wchar_t *channel, uint64_t record);
const wchar_t *evt_level_name(int level);   // "Error", "Warning", ...
void evt_format_time(int64_t filetime, wchar_t *out, int cap);   // local time, "2026-12-16 09:12:05"
wchar_t *evt_log_properties(const wchar_t *name);   // a log's configuration and size, as text (lines)
// Clears a log (backup: a .evtx path to save it to first, or NULL). Administrator rights for most logs.
bool evt_clear_log(const wchar_t *name, const wchar_t *backup, wchar_t *err, int errcap);
// Saves a log's events (query: an XPath query, NULL for all) as an .evtx file.
bool evt_export_log(const wchar_t *name, const wchar_t *query, const wchar_t *path, wchar_t *err, int errcap);

// ------------------------------------------------------------------ numbers and dates in searches (ranges.c)

// [lo, hi): numbers (x, >x, a..b, a-b) and dates in unix seconds (today, last2hours, 2026-12-16, a..b, ...).
// The value is lower-case.
bool range_number(const wchar_t *s, int n, int64_t *lo, int64_t *hi);
bool range_date(const wchar_t *s, int n, int64_t *lo, int64_t *hi);
#define FILETIME_UNIX_EPOCH 116444736000000000LL   // 1970-01-01 as a FILETIME
static inline int64_t unix_to_filetime(int64_t u) { return u * 10000000LL + FILETIME_UNIX_EPOCH; }

// ------------------------------------------------------------------ the index: events in memory (store.c)

// Every text (message, source, data, ...) is kept once; ids index it. Each also has a folded copy (lower-case, accents
// removed) with the same length and place, which searches use. String 0 is "".
typedef struct {
    uint32_t name;          // string id
    uint64_t last_record;   // the newest record read
    uint8_t saved;          // a saved log (.evtx) opened: not read again, not pruned by age
    wchar_t error[160];     // why it could not be read ("" when it could); not saved
} StoreChannel;

typedef struct Store {
    wchar_t *text, *fold; int64_t text_len, text_cap;
    int64_t *str_off; int32_t *str_len; int nstr, str_cap;
    int32_t *slots; int slots_cap;                 // open addressing: string id + 1, 0 = empty
    StoreChannel *ch; int nch, ch_cap;
    int n, cap, ndead;
    int64_t *time;          // FILETIME, UTC
    uint64_t *record;
    uint32_t *provider, *message, *data, *task_name, *computer, *user, *pid;
    uint16_t *id, *task, *channel;
    uint8_t *level, *dead;
    volatile LONG64 gen;    // changes whenever the events change
} Store;

// One event to add; the strings are copied (interned).
typedef struct {
    int channel;
    int64_t time; uint64_t record;
    const wchar_t *provider, *message, *data, *task_name, *computer, *user;
    uint32_t pid; uint16_t id, task; uint8_t level;
} EventIn;

Store *store_new(void);
void store_free(Store *s);
uint32_t store_intern(Store *s, const wchar_t *str, int len);
static inline const wchar_t *store_str(const Store *s, uint32_t id) { return s->text + s->str_off[id]; }
static inline const wchar_t *store_fold(const Store *s, uint32_t id) { return s->fold + s->str_off[id]; }
static inline int store_len(const Store *s, uint32_t id) { return s->str_len[id]; }
int store_channel(Store *s, const wchar_t *name);          // its index (added if new)
int store_find_channel(const Store *s, const wchar_t *name);   // -1 if not there
void store_add(Store *s, const EventIn *e);
int store_live(const Store *s);
void store_remove_channel(Store *s, int ch, uint64_t below_record);   // records below this one (UINT64_MAX: all)
void store_prune_before(Store *s, int64_t filetime);
void store_compact(Store *s);                              // drops removed events and unused strings
// 0 = OK; otherwise an error message in err. The file: "QESI0002", strings, channels, events.
int store_save(Store *s, const wchar_t *path, wchar_t *err, int errcap);
Store *store_load(const wchar_t *path, wchar_t *err, int errcap);

// ------------------------------------------------------------------ reading the logs into the index (collect.c)

typedef struct {
    Store *store;
    SRWLOCK *lock;              // held exclusively while events are added (NULL: no lock)
    int64_t since;              // FILETIME: older events are not kept (the retention)
    int threads;                // 0: as many as the processor has, at most 8
    volatile LONG *stop;        // set to stop early (may be NULL)
    const wchar_t *only;        // read only this log (NULL: every log with events)
    const wchar_t *const *only_list; int nonly;   // or only these logs (live updates)
    // progress, read by others
    volatile LONG channels_total, channels_done, denied;
    volatile LONG64 events_added;
} Collect;

// Brings the index up to date: the new events of every log with events (the first time, those since c->since), the
// events a log no longer has (cleared, overwritten) and those older than c->since removed. Returns the events added.
int64_t collect_run(Collect *c);
// A saved log (.evtx) into the store as the log as_name (marked saved: kept whatever its age). Events added, -1 on error.
int64_t collect_file(Collect *c, const wchar_t *path, const wchar_t *as_name, wchar_t *err, int errcap);

// Live: a subscription to the new events of each log; one coming marks its log changed and sets wake.
typedef struct Live Live;
Live *live_start(const wchar_t *const *names, int n, HANDLE wake);
int live_count(const Live *l);                  // the logs subscribed to
wchar_t **live_take(Live *l, int *n);           // the logs changed since the last call (the array is the caller's)
void live_stop(Live *l);

// ------------------------------------------------------------------ searches (query.c)

typedef struct { bool match_case, whole_word, diacritics, regex; } SearchOptions;
typedef struct Query Query;
// A filter's macro: name: in a search inserts its search (with its own options); name:value adds value (AND).
typedef struct { const wchar_t *name, *search; SearchOptions opts; } Macro;
// NULL on error (message in err).
Query *query_parse(const wchar_t *text, SearchOptions o, wchar_t *err, int errcap);
// The search box and the active filter's search (ANDed), with the filters' macros.
Query *query_build(const wchar_t *text, SearchOptions o, const wchar_t *filter, SearchOptions fo, const Macro *macros, int nmacros,
                   wchar_t *err, int errcap);
void query_free(Query *q);
int query_limit(const Query *q);   // count:<n>, -1 = none
bool query_incomplete(const Query *q);
bool query_is_field(const wchar_t *name);   // the last run gave up on a too costly regular expression
// The matching events (store indices), newest first. channels: NULL for every log, else one byte per store channel
// (non-zero: searched). [lo, hi): the time (FILETIME) searched (0, INT64_MAX: all). The caller holds the store's
// lock (shared) and frees the result.
int *query_run(Query *q, const Store *s, const uint8_t *channels, int64_t lo, int64_t hi, int *n);

// The list's columns (the window's) and the orders they sort in.
enum { COL_LEVEL, COL_TIME, COL_SOURCE, COL_ID, COL_TASK, COL_LOG, COL_USER, COL_COMPUTER, COL_PID, COL_RECORD, COL_MESSAGE, COL_COUNT };
// Sorts hits by a column (ties: newest first). The caller holds the store's lock.
void results_sort(int *hits, int n, const Store *s, int column, bool desc);

// ------------------------------------------------------------------ where the data goes

// %LOCALAPPDATA%\QuickEventSearch (created): the index holds what the logs hold, Security too, so it stays in the
// user's own profile. QUICKEVENTSEARCH_HOME, when set, is used instead.
const wchar_t *data_dir(void);

// ------------------------------------------------------------------ crash analysis (crash.c)

typedef struct { bool kernel; int bits; uint32_t code, build, dump_type; uint64_t p[4]; int64_t time; } CrashDumpInfo;
bool crash_dump_header(const uint8_t *h, size_t n, CrashDumpInfo *d);   // a kernel dump header ("PAGEDU64") or "MDMP"
const wchar_t *crash_bugcheck_name(uint32_t code);
void crash_bugcheck_text(uint32_t code, WBuf *b);   // what a bug check means, its cause and parameters (if known)
const wchar_t *crash_exception_name(uint32_t code); // what an exception code means (if known)

// ---- the error code glossary (errcodes.c): names from the Windows SDK, descriptions from Windows (FormatMessage)
enum { ERR_WIN32, ERR_HRESULT, ERR_NTSTATUS, ERR_BUGCHECK, ERR_KINDS };
typedef struct { uint32_t code; uint8_t kind; const char *name; } ErrCode;
int err_count(void);
const ErrCode *err_get(int i);
const wchar_t *err_kind_name(int kind);
const wchar_t *err_desc(int i);                     // Windows' text ("" if it has none); cached
void err_text(int i, WBuf *b);                      // the whole entry: code, name, kind, description, notes
int err_find(const wchar_t *query, int *out, int cap);   // numbers (dec, hex, negative) or words; the matches' indexes
void err_doc_url(int i, wchar_t *url, int cap);     // Microsoft's documentation of the entry
int err_codes_in(const wchar_t *text, wchar_t *query, int cap);   // the error codes written in a text, as a query

enum { CF_BSOD, CF_STOP, CF_GPU, CF_HARDWARE, CF_DISK, CF_DUMPFAIL, CF_APP, CF_HANG };
typedef struct { wchar_t name[96], path[MAX_PATH], version[48]; uint32_t code; int count; wchar_t *stack; } CrashModule;   // stack: from a dump of a crash in it (heap; given to the finding)   // version: the crash's, not the file's now
typedef struct {
    int kind, count, confidence;            // confidence: 0 low, 1 medium, 2 high
    int64_t first, last;                    // FILETIME, UTC
    uint32_t code; uint64_t p[4];           // stop code and parameters, or a program's error code
    wchar_t title[160], app[96], app_company[96], module[96], company[96], desc[128], version[48], detail[160];
    wchar_t meaning[400], cause[700], evidence[300];
    int addr_hit, dumps, power_button; bool codes_differ, fatal;
    CrashModule mods[8]; int nmods;         // a program's crashes: the modules and codes
    wchar_t params[600];                    // a stop error's parameters explained ("" if not known)
    wchar_t *stack, *drivers, *occ; int nocc;   // from a dump: the stack, drivers not made by Microsoft; the occurrences (heap)
} CrashFinding;
typedef struct { wchar_t module[96], company[96], desc[128]; int crashes, confidence; bool system; } CrashSuspect;
typedef struct {
    CrashFinding *f; int n;                 // the most serious first
    wchar_t *summary, *notes;               // the assumption; what could not be read
    wchar_t scope[200], dump_setting[80];
    int64_t since; int dumps_found; bool symbols;
    wchar_t *config;                        // the crash dump settings and advice
    CrashSuspect *sus; int nsus;            // the modules named, ranked
} CrashReport;
enum { CRASH_FOLDER = 1, CRASH_SYMBOLS = 2 };
// path NULL: this computer (the index, WER reports, the dump folders); a dump; or a folder (CRASH_FOLDER). s may be NULL with a path.
CrashReport *crash_analyze(Store *s, SRWLOCK *lock, const wchar_t *path, int flags);
bool crash_symbols_available(void);         // Debugging Tools for Windows is installed (function names on the stacks)
void crash_finding_extra(const CrashFinding *x, WBuf *b);
wchar_t *crash_text(const CrashReport *r);
const wchar_t *crash_confidence(int c);
const wchar_t *crash_kind_name(int kind);
void crash_free(CrashReport *r);
