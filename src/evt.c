// The Windows event logs through the Event Log API (wevtapi): the channels, the newest events of one, an event's
// message and XML. M1 adds the reader that fills the index; the window uses this module directly until then.
#include "qes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// ------------------------------------------------------------------ channels

static int by_name(const void *a, const void *b) { return _wcsicmp(((const Channel *)a)->name, ((const Channel *)b)->name); }

static bool config_value(EVT_HANDLE cfg, EVT_CHANNEL_CONFIG_PROPERTY_ID id, EVT_VARIANT *out)
{
    DWORD used = 0;
    // the values read here (a number or a flag) fit in the variant itself
    return EvtGetChannelConfigProperty(cfg, id, 0, sizeof(*out), out, &used) != FALSE;
}

Channel *evt_channels(int *n, bool with_counts)
{
    *n = 0;
    EVT_HANDLE en = EvtOpenChannelEnum(NULL, 0);
    if (!en) return NULL;
    int cap = 256;
    Channel *c = xmalloc(cap * sizeof(Channel));
    wchar_t *name = xmalloc(512 * sizeof(wchar_t));
    DWORD namecap = 512, used = 0;
    for (;;)
    {
        if (!EvtNextChannelPath(en, namecap, name, &used))
        {
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) { namecap = used; name = xrealloc(name, namecap * sizeof(wchar_t)); continue; }
            break;   // ERROR_NO_MORE_ITEMS
        }
        if (*n == cap) { cap *= 2; c = xrealloc(c, cap * sizeof(Channel)); }
        Channel *ch = &c[(*n)++];
        ch->name = wdup(name); ch->type = CHANNEL_OPERATIONAL; ch->enabled = false; ch->records = -1;
        EVT_HANDLE cfg = EvtOpenChannelConfig(NULL, name, 0);
        if (cfg)
        {
            EVT_VARIANT v;
            if (config_value(cfg, EvtChannelConfigType, &v) && v.Type == EvtVarTypeUInt32) ch->type = (int)v.UInt32Val;
            if (config_value(cfg, EvtChannelConfigEnabled, &v) && v.Type == EvtVarTypeBoolean) ch->enabled = v.BooleanVal != 0;
            EvtClose(cfg);
        }
        if (with_counts)
        {
            EVT_HANDLE log = EvtOpenLog(NULL, name, EvtOpenChannelPath);
            if (log)
            {
                EVT_VARIANT v; DWORD u = 0;
                if (EvtGetLogInfo(log, EvtLogNumberOfLogRecords, sizeof(v), &v, &u) && v.Type == EvtVarTypeUInt64) ch->records = (int64_t)v.UInt64Val;
                EvtClose(log);
            }
        }
    }
    xfree(name);
    EvtClose(en);
    qsort(c, *n, sizeof(Channel), by_name);
    return c;
}

void evt_channels_free(Channel *c, int n)
{
    for (int i = 0; i < n; i++) xfree(c[i].name);
    xfree(c);
}

bool evt_is_windows_log(const wchar_t *name)
{
    static const wchar_t *const logs[] = { L"Application", L"Security", L"Setup", L"System", L"ForwardedEvents" };
    for (int i = 0; i < 5; i++) if (!_wcsicmp(name, logs[i])) return true;
    return false;
}

// ------------------------------------------------------------------ events

// Publisher metadata, opened once per provider for one read (task names).
typedef struct { wchar_t *provider; EVT_HANDLE meta; } Publisher;
typedef struct { Publisher *p; int n, cap; } Publishers;

static EVT_HANDLE publisher(Publishers *ps, const wchar_t *provider)
{
    for (int i = 0; i < ps->n; i++) if (!wcscmp(ps->p[i].provider, provider)) return ps->p[i].meta;
    if (ps->n == ps->cap) { ps->cap = ps->cap ? ps->cap * 2 : 16; ps->p = xrealloc(ps->p, ps->cap * sizeof(Publisher)); }
    EVT_HANDLE m = EvtOpenPublisherMetadata(NULL, provider, NULL, 0, 0);
    ps->p[ps->n].provider = wdup(provider); ps->p[ps->n].meta = m; ps->n++;
    return m;
}

static void publishers_free(Publishers *ps)
{
    for (int i = 0; i < ps->n; i++) { xfree(ps->p[i].provider); if (ps->p[i].meta) EvtClose(ps->p[i].meta); }
    xfree(ps->p);
}

// EvtFormatMessage into a new string, or NULL.
static wchar_t *format(EVT_HANDLE meta, EVT_HANDLE ev, DWORD flags)
{
    DWORD used = 0;
    if (EvtFormatMessage(meta, ev, 0, 0, NULL, flags, 0, NULL, &used) || GetLastError() != ERROR_INSUFFICIENT_BUFFER || !used) return NULL;
    wchar_t *s = xmalloc(((size_t)used + 1) * sizeof(wchar_t));
    if (!EvtFormatMessage(meta, ev, 0, 0, NULL, flags, used, s, &used)) { xfree(s); return NULL; }
    s[used ? used - 1 : 0] = 0;
    return s;
}

static wchar_t *render_xml(EVT_HANDLE ev)
{
    DWORD used = 0, count = 0;
    if (EvtRender(NULL, ev, EvtRenderEventXml, 0, NULL, &used, &count) || GetLastError() != ERROR_INSUFFICIENT_BUFFER) return NULL;
    wchar_t *s = xmalloc(used + sizeof(wchar_t));
    if (!EvtRender(NULL, ev, EvtRenderEventXml, used, s, &used, &count)) { xfree(s); return NULL; }
    s[used / sizeof(wchar_t)] = 0;
    return s;
}

static void api_error(const wchar_t *what, wchar_t *err, int errcap)
{
    DWORD e = GetLastError();
    wchar_t m[300] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, e, 0, m, 300, NULL);
    for (size_t l = wcslen(m); l && (m[l - 1] == '\n' || m[l - 1] == '\r' || m[l - 1] == ' '); ) m[--l] = 0;
    swprintf(err, errcap, L"%ls: %ls (error %lu)", what, m, e);
}

EventRow *evt_read_latest(const wchar_t *channel, int max, int *n, wchar_t *err, int errcap)
{
    *n = 0; err[0] = 0;
    EVT_HANDLE q = EvtQuery(NULL, channel, L"*", EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!q) { api_error(L"Could not read the log", err, errcap); return NULL; }
    EVT_HANDLE ctx = EvtCreateRenderContext(0, NULL, EvtRenderContextSystem);
    EventRow *rows = xcalloc(max > 0 ? max : 1, sizeof(EventRow));
    Publishers pubs = { 0 };
    DWORD bufcap = 4096;
    EVT_VARIANT *buf = xmalloc(bufcap);
    EVT_HANDLE batch[64];
    DWORD got = 0;
    while (*n < max && EvtNext(q, 64, batch, INFINITE, 0, &got))
    {
        for (DWORD i = 0; i < got; i++)
        {
            if (*n < max)
            {
                DWORD used = 0, count = 0;
                if (!EvtRender(ctx, batch[i], EvtRenderEventValues, bufcap, buf, &used, &count) && GetLastError() == ERROR_INSUFFICIENT_BUFFER)
                {
                    bufcap = used; buf = xrealloc(buf, bufcap);
                    if (!EvtRender(ctx, batch[i], EvtRenderEventValues, bufcap, buf, &used, &count)) count = 0;
                }
                if (count > EvtSystemEventRecordId)
                {
                    EventRow *r = &rows[(*n)++];
                    r->provider = wdup(buf[EvtSystemProviderName].Type == EvtVarTypeString ? buf[EvtSystemProviderName].StringVal : L"");
                    r->id = buf[EvtSystemEventID].Type == EvtVarTypeUInt16 ? buf[EvtSystemEventID].UInt16Val : 0;
                    r->level = buf[EvtSystemLevel].Type == EvtVarTypeByte ? buf[EvtSystemLevel].ByteVal : 0;
                    r->task = buf[EvtSystemTask].Type == EvtVarTypeUInt16 ? buf[EvtSystemTask].UInt16Val : 0;
                    r->time = buf[EvtSystemTimeCreated].Type == EvtVarTypeFileTime ? (int64_t)buf[EvtSystemTimeCreated].FileTimeVal : 0;
                    r->record = buf[EvtSystemEventRecordId].Type == EvtVarTypeUInt64 ? buf[EvtSystemEventRecordId].UInt64Val : 0;
                    wchar_t *task = NULL;
                    if (r->task)
                    {
                        EVT_HANDLE meta = r->provider[0] ? publisher(&pubs, r->provider) : NULL;
                        if (meta) task = format(meta, batch[i], EvtFormatMessageTask);
                        if (!task) { task = xmalloc(16 * sizeof(wchar_t)); swprintf(task, 16, L"(%u)", r->task); }
                    }
                    r->task_name = task ? task : wdup(L"None");
                }
            }
            EvtClose(batch[i]);
        }
    }
    if (*n == 0 && GetLastError() != ERROR_NO_MORE_ITEMS && GetLastError() != ERROR_SUCCESS) api_error(L"Could not read the log", err, errcap);
    xfree(buf);
    publishers_free(&pubs);
    if (ctx) EvtClose(ctx);
    EvtClose(q);
    return rows;
}

void evt_rows_free(EventRow *r, int n)
{
    for (int i = 0; i < n; i++) { xfree(r[i].provider); xfree(r[i].task_name); }
    xfree(r);
}

// The event of channel with this record id, or NULL.
static EVT_HANDLE open_record(const wchar_t *channel, uint64_t record)
{
    wchar_t xpath[96];
    swprintf(xpath, 96, L"*[System[EventRecordID=%llu]]", (unsigned long long)record);
    EVT_HANDLE q = EvtQuery(NULL, channel, xpath, EvtQueryChannelPath);
    if (!q) return NULL;
    EVT_HANDLE ev = NULL; DWORD got = 0;
    if (!EvtNext(q, 1, &ev, INFINITE, 0, &got) || got != 1) ev = NULL;
    EvtClose(q);
    return ev;
}

wchar_t *evt_message(const wchar_t *channel, uint64_t record)
{
    EVT_HANDLE ev = open_record(channel, record);
    if (!ev) return wdup(L"The event is no longer in the log.");
    EVT_HANDLE ctx = EvtCreateRenderContext(0, NULL, EvtRenderContextSystem);
    wchar_t *msg = NULL;
    DWORD cap = 4096, used = 0, count = 0;
    EVT_VARIANT *buf = xmalloc(cap);
    BOOL ok = ctx && EvtRender(ctx, ev, EvtRenderEventValues, cap, buf, &used, &count);
    if (!ok && ctx && GetLastError() == ERROR_INSUFFICIENT_BUFFER)
    {
        cap = used; buf = xrealloc(buf, cap);
        ok = EvtRender(ctx, ev, EvtRenderEventValues, cap, buf, &used, &count);
    }
    if (ok && count > EvtSystemProviderName && buf[EvtSystemProviderName].Type == EvtVarTypeString)
    {
        EVT_HANDLE meta = EvtOpenPublisherMetadata(NULL, buf[EvtSystemProviderName].StringVal, NULL, 0, 0);
        if (meta) { msg = format(meta, ev, EvtFormatMessageEvent); EvtClose(meta); }
    }
    if (!msg)
    {
        // as Event Viewer does when the publisher's message is missing: say so and show the event's data
        wchar_t *xml = render_xml(ev);
        WBuf b; wb_init(&b);
        wb_add(&b, L"The description of this event cannot be found: its source is not installed on this computer or its "
                   L"message file is missing. The event's data:\r\n\r\n");
        wb_add(&b, xml ? xml : L"");
        xfree(xml);
        msg = b.s;
    }
    xfree(buf);
    if (ctx) EvtClose(ctx);
    EvtClose(ev);
    return msg;
}

wchar_t *evt_xml(const wchar_t *channel, uint64_t record)
{
    EVT_HANDLE ev = open_record(channel, record);
    if (!ev) return wdup(L"");
    wchar_t *xml = render_xml(ev);
    EvtClose(ev);
    return xml ? xml : wdup(L"");
}

const wchar_t *evt_level_name(int level)
{
    switch (level)
    {
    case 1: return L"Critical";
    case 2: return L"Error";
    case 3: return L"Warning";
    case 5: return L"Verbose";
    default: return L"Information";   // 0 (LogAlways) and 4
    }
}

void evt_format_time(int64_t filetime, wchar_t *out, int cap)
{
    FILETIME ft = { (DWORD)filetime, (DWORD)(filetime >> 32) };
    SYSTEMTIME u, l;
    if (!filetime || !FileTimeToSystemTime(&ft, &u) || !SystemTimeToTzSpecificLocalTime(NULL, &u, &l)) { out[0] = 0; return; }
    swprintf(out, cap, L"%04d-%02d-%02d %02d:%02d:%02d", l.wYear, l.wMonth, l.wDay, l.wHour, l.wMinute, l.wSecond);
}
