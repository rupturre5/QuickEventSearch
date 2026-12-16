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
