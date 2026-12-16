// Reading the event logs into the index (see collect_run in qes.h). Each worker thread takes one log at a time:
// it reads the events after the newest one the index has (the first time, those since the retention starts),
// renders them (the system values, the event's data and its message, as Event Viewer's General tab shows it) and adds
// them to the index in batches, under the lock. The publishers' metadata and the names of tasks and accounts are kept
// per thread, as they repeat.
#include "qes.h"
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define BATCH 512

// ------------------------------------------------------------------ per-thread caches

typedef struct { wchar_t *key; wchar_t *value; EVT_HANDLE meta; } CacheItem;
typedef struct { CacheItem *items; int n, cap; } Cache;

static CacheItem *cache_find(Cache *c, const wchar_t *key)
{
    for (int i = 0; i < c->n; i++) if (!wcscmp(c->items[i].key, key)) return &c->items[i];
    return NULL;
}

static CacheItem *cache_add(Cache *c, const wchar_t *key)
{
    if (c->n == c->cap) { c->cap = c->cap ? c->cap * 2 : 32; c->items = xrealloc(c->items, (size_t)c->cap * sizeof(CacheItem)); }
    CacheItem *it = &c->items[c->n++];
    it->key = wdup(key); it->value = NULL; it->meta = NULL;
    return it;
}

static void cache_free(Cache *c)
{
    for (int i = 0; i < c->n; i++) { xfree(c->items[i].key); xfree(c->items[i].value); if (c->items[i].meta) EvtClose(c->items[i].meta); }
    xfree(c->items);
}

typedef struct {
    Collect *c;
    EVT_HANDLE sys_ctx, user_ctx;
    Cache publishers, tasks, accounts;
    EVT_VARIANT *buf; DWORD bufcap;
    wchar_t *fmt; DWORD fmtcap;
} Worker;

static EVT_HANDLE publisher(Worker *w, const wchar_t *provider)
{
    CacheItem *it = cache_find(&w->publishers, provider);
    if (!it) { it = cache_add(&w->publishers, provider); it->meta = EvtOpenPublisherMetadata(NULL, provider, NULL, 0, 0); }
    return it->meta;
}

// EvtFormatMessage into w->fmt; NULL when the publisher has no such text.
static const wchar_t *format(Worker *w, EVT_HANDLE meta, EVT_HANDLE ev, DWORD flags)
{
    DWORD used = 0;
    if (!EvtFormatMessage(meta, ev, 0, 0, NULL, flags, w->fmtcap, w->fmt, &used))
    {
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return NULL;
        w->fmtcap = used + 64; w->fmt = xrealloc(w->fmt, (size_t)w->fmtcap * sizeof(wchar_t));
        if (!EvtFormatMessage(meta, ev, 0, 0, NULL, flags, w->fmtcap, w->fmt, &used)) return NULL;
    }
    // some messages end in blank lines
    int len = (int)wcslen(w->fmt);
    while (len > 0 && (w->fmt[len - 1] == '\r' || w->fmt[len - 1] == '\n' || w->fmt[len - 1] == ' ')) w->fmt[--len] = 0;
    return w->fmt;
}

static const wchar_t *task_name(Worker *w, EVT_HANDLE meta, EVT_HANDLE ev, const wchar_t *provider, unsigned task)
{
    if (!task) return L"None";
    wchar_t key[300];
    swprintf(key, 300, L"%u|%ls", task, provider);
    CacheItem *it = cache_find(&w->tasks, key);
    if (!it)
    {
        it = cache_add(&w->tasks, key);
        const wchar_t *t = meta ? format(w, meta, ev, EvtFormatMessageTask) : NULL;
        if (t && *t) it->value = wdup(t);
        else { it->value = xmalloc(16 * sizeof(wchar_t)); swprintf(it->value, 16, L"(%u)", task); }
    }
    return it->value;
}

// DOMAIN\user, as Event Viewer's User field; the SID when it has no name.
static const wchar_t *account(Worker *w, PSID sid)
{
    wchar_t *str = NULL;
    if (!sid || !ConvertSidToStringSidW(sid, &str)) return L"";
    CacheItem *it = cache_find(&w->accounts, str);
    if (!it)
    {
        it = cache_add(&w->accounts, str);
        wchar_t name[256], dom[256]; DWORD nn = 256, dn = 256; SID_NAME_USE use;
        if (LookupAccountSidW(NULL, sid, name, &nn, dom, &dn, &use))
        {
            it->value = xmalloc((wcslen(name) + wcslen(dom) + 2) * sizeof(wchar_t));
            swprintf(it->value, wcslen(name) + wcslen(dom) + 2, dom[0] ? L"%ls\\%ls" : L"%ls%ls", dom, name);
        }
        else it->value = wdup(str);
    }
    LocalFree(str);
    return it->value;
}

// One value of the event's data as text (appended to b).
static void variant_text(Worker *w, const EVT_VARIANT *v, WBuf *b)
{
    wchar_t t[80];
    t[0] = 0;
    if (v->Type & EVT_VARIANT_TYPE_ARRAY) return;   // rare; the message has them
    switch (v->Type)
    {
    case EvtVarTypeString: if (v->StringVal) wb_add(b, v->StringVal); return;
    case EvtVarTypeAnsiString:
        if (v->AnsiStringVal) { int n = MultiByteToWideChar(CP_ACP, 0, v->AnsiStringVal, -1, NULL, 0); wchar_t *s = xmalloc((size_t)n * sizeof(wchar_t)); MultiByteToWideChar(CP_ACP, 0, v->AnsiStringVal, -1, s, n); wb_add(b, s); xfree(s); }
        return;
    case EvtVarTypeSByte: swprintf(t, 80, L"%d", v->SByteVal); break;
    case EvtVarTypeByte: swprintf(t, 80, L"%u", v->ByteVal); break;
    case EvtVarTypeInt16: swprintf(t, 80, L"%d", v->Int16Val); break;
    case EvtVarTypeUInt16: swprintf(t, 80, L"%u", v->UInt16Val); break;
    case EvtVarTypeInt32: swprintf(t, 80, L"%d", v->Int32Val); break;
    case EvtVarTypeUInt32: swprintf(t, 80, L"%u", v->UInt32Val); break;
    case EvtVarTypeInt64: swprintf(t, 80, L"%lld", (long long)v->Int64Val); break;
    case EvtVarTypeUInt64: swprintf(t, 80, L"%llu", (unsigned long long)v->UInt64Val); break;
    case EvtVarTypeSingle: swprintf(t, 80, L"%g", v->SingleVal); break;
    case EvtVarTypeDouble: swprintf(t, 80, L"%g", v->DoubleVal); break;
    case EvtVarTypeBoolean: wcscpy(t, v->BooleanVal ? L"true" : L"false"); break;
    case EvtVarTypeSizeT: swprintf(t, 80, L"%llu", (unsigned long long)v->SizeTVal); break;
    case EvtVarTypeHexInt32: swprintf(t, 80, L"0x%x", v->UInt32Val); break;
    case EvtVarTypeHexInt64: swprintf(t, 80, L"0x%llx", (unsigned long long)v->UInt64Val); break;
    case EvtVarTypeGuid:
        if (v->GuidVal) { const GUID *g = v->GuidVal; swprintf(t, 80, L"{%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}", g->Data1, g->Data2, g->Data3,
                                  g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3], g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]); }
        break;
    case EvtVarTypeFileTime: evt_format_time((int64_t)v->FileTimeVal, t, 80); break;
    case EvtVarTypeSysTime:
        if (v->SysTimeVal) { FILETIME ft; if (SystemTimeToFileTime(v->SysTimeVal, &ft)) evt_format_time(((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime, t, 80); }
        break;
    case EvtVarTypeSid: wb_add(b, account(w, v->SidVal)); return;
    case EvtVarTypeBinary:
        for (DWORD i = 0; i < v->Count && i < 32; i++) { wchar_t x[4]; swprintf(x, 4, L"%02X", v->BinaryVal[i]); wb_add(b, x); }
        if (v->Count > 32) wb_add(b, L"…");
        return;
    default: return;
    }
    wb_add(b, t);
}

// Renders ev with ctx into w->buf; the number of values, 0 on failure.
static DWORD render(Worker *w, EVT_HANDLE ctx, EVT_HANDLE ev)
{
    DWORD used = 0, count = 0;
    if (EvtRender(ctx, ev, EvtRenderEventValues, w->bufcap, w->buf, &used, &count)) return count;
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return 0;
    w->bufcap = used + 256; w->buf = xrealloc(w->buf, w->bufcap);
    return EvtRender(ctx, ev, EvtRenderEventValues, w->bufcap, w->buf, &used, &count) ? count : 0;
}

// ------------------------------------------------------------------ one log

// The events read but not added yet: their strings live in one buffer (offsets, as it grows).
typedef struct { EventIn e; size_t provider, message, data, task_name, computer, user; } Pending;

typedef struct {
    Pending *p; int n;
    WBuf text;
} Batch;

static size_t keep(Batch *b, const wchar_t *s) { size_t at = (size_t)b->text.len; wb_add(&b->text, s ? s : L""); wb_addc(&b->text, 0); return at; }

static void flush(Worker *w, Batch *b)
{
    if (!b->n) return;
    Collect *c = w->c;
    if (c->lock) AcquireSRWLockExclusive(c->lock);
    for (int i = 0; i < b->n; i++)
    {
        Pending *p = &b->p[i];
        const wchar_t *t = b->text.s;
        p->e.provider = t + p->provider; p->e.message = t + p->message; p->e.data = t + p->data;
        p->e.task_name = t + p->task_name; p->e.computer = t + p->computer; p->e.user = t + p->user;
        store_add(c->store, &p->e);
    }
    if (c->lock) ReleaseSRWLockExclusive(c->lock);
    InterlockedAdd64(&c->events_added, b->n);
    b->n = 0; wb_clear(&b->text);
}

static void log_info(const wchar_t *name, uint64_t *oldest, uint64_t *count)
{
    *oldest = 0; *count = 0;
    EVT_HANDLE log = EvtOpenLog(NULL, name, EvtOpenChannelPath);
    if (!log) return;
    EVT_VARIANT v; DWORD u = 0;
    if (EvtGetLogInfo(log, EvtLogOldestRecordNumber, sizeof(v), &v, &u) && v.Type == EvtVarTypeUInt64) *oldest = v.UInt64Val;
    if (EvtGetLogInfo(log, EvtLogNumberOfLogRecords, sizeof(v), &v, &u) && v.Type == EvtVarTypeUInt64) *count = v.UInt64Val;
    EvtClose(log);
}

static void set_error(Collect *c, int ch, const wchar_t *msg)
{
    if (c->lock) AcquireSRWLockExclusive(c->lock);
    wcsncpy_s(c->store->ch[ch].error, 160, msg, _TRUNCATE);
    if (c->lock) ReleaseSRWLockExclusive(c->lock);
}

static void read_query(Worker *w, int ch, EVT_HANDLE q);

static void read_log(Worker *w, const wchar_t *name)
{
    Collect *c = w->c;
    uint64_t oldest, count;
    log_info(name, &oldest, &count);
    if (c->lock) AcquireSRWLockExclusive(c->lock);
    int ch = store_channel(c->store, name);
    uint64_t last = c->store->ch[ch].last_record;
    c->store->ch[ch].error[0] = 0;
    // cleared (the newest record is older than the newest read): read it again; overwritten: drop what it lost
    if (last && count && oldest + count - 1 < last) { store_remove_channel(c->store, ch, UINT64_MAX); last = 0; }
    else if (last && oldest) store_remove_channel(c->store, ch, oldest);
    if (last && !count) { store_remove_channel(c->store, ch, UINT64_MAX); last = 0; }
    if (c->lock) ReleaseSRWLockExclusive(c->lock);

    wchar_t xpath[160];
    if (last) swprintf(xpath, 160, L"*[System[EventRecordID>%llu]]", (unsigned long long)last);
    else
    {
        FILETIME ft = { (DWORD)c->since, (DWORD)(c->since >> 32) }; SYSTEMTIME st;
        FileTimeToSystemTime(&ft, &st);
        swprintf(xpath, 160, L"*[System[TimeCreated[@SystemTime>='%04d-%02d-%02dT%02d:%02d:%02d.000Z']]]", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    }
    EVT_HANDLE q = EvtQuery(NULL, name, xpath, EvtQueryChannelPath | EvtQueryForwardDirection);
    if (!q)
    {
        DWORD e = GetLastError();
        if (e == ERROR_ACCESS_DENIED) { InterlockedIncrement(&c->denied); set_error(c, ch, L"Access is denied: this log needs administrator rights."); }
        else { wchar_t m[160]; swprintf(m, 160, L"Could not read the log (error %lu).", e); set_error(c, ch, m); }
        return;
    }
    read_query(w, ch, q);
    EvtClose(q);
}

// Every event of q into the store, as log ch.
static void read_query(Worker *w, int ch, EVT_HANDLE q)
{
    Collect *c = w->c;
    Batch b = { xmalloc(BATCH * sizeof(Pending)), 0 };
    wb_init(&b.text);
    WBuf data; wb_init(&data);
    EVT_HANDLE evs[64]; DWORD got = 0;
    while (!(c->stop && *c->stop) && EvtNext(q, 64, evs, INFINITE, 0, &got))
    {
        for (DWORD i = 0; i < got; i++)
        {
            EVT_HANDLE ev = evs[i];
            DWORD nv = render(w, w->sys_ctx, ev);
            if (nv > EvtSystemUserID)
            {
                EVT_VARIANT *v = w->buf;
                Pending *p = &b.p[b.n];
                memset(p, 0, sizeof(*p));
                p->e.channel = ch;
                p->e.id = v[EvtSystemEventID].Type == EvtVarTypeUInt16 ? v[EvtSystemEventID].UInt16Val : 0;
                p->e.level = v[EvtSystemLevel].Type == EvtVarTypeByte ? v[EvtSystemLevel].ByteVal : 0;
                p->e.task = v[EvtSystemTask].Type == EvtVarTypeUInt16 ? v[EvtSystemTask].UInt16Val : 0;
                p->e.time = v[EvtSystemTimeCreated].Type == EvtVarTypeFileTime ? (int64_t)v[EvtSystemTimeCreated].FileTimeVal : 0;
                p->e.record = v[EvtSystemEventRecordId].Type == EvtVarTypeUInt64 ? v[EvtSystemEventRecordId].UInt64Val : 0;
                p->e.pid = v[EvtSystemProcessID].Type == EvtVarTypeUInt32 ? v[EvtSystemProcessID].UInt32Val : 0;
                const wchar_t *prov = v[EvtSystemProviderName].Type == EvtVarTypeString ? v[EvtSystemProviderName].StringVal : L"";
                p->provider = keep(&b, prov);
                p->computer = keep(&b, v[EvtSystemComputer].Type == EvtVarTypeString ? v[EvtSystemComputer].StringVal : L"");
                p->user = keep(&b, v[EvtSystemUserID].Type == EvtVarTypeSid ? account(w, v[EvtSystemUserID].SidVal) : L"");
                // the system values are no longer needed: w->buf is used again below
                uint16_t task = p->e.task;
                wchar_t provider[256]; wcsncpy_s(provider, 256, prov, _TRUNCATE);
                EVT_HANDLE meta = provider[0] ? publisher(w, provider) : NULL;
                p->task_name = keep(&b, task_name(w, meta, ev, provider, task));
                const wchar_t *msg = meta ? format(w, meta, ev, EvtFormatMessageEvent) : NULL;
                p->message = keep(&b, msg);
                wb_clear(&data);
                DWORD nd = render(w, w->user_ctx, ev);
                for (DWORD k = 0; k < nd; k++)
                {
                    int before = data.len;
                    if (data.len) wb_add(&data, L" | ");
                    int mark = data.len;
                    variant_text(w, &w->buf[k], &data);
                    if (data.len == mark) { data.len = before; if (data.s) data.s[before] = 0; }   // nothing: no separator
                }
                p->data = keep(&b, data.len ? data.s : L"");
                if (++b.n == BATCH) flush(w, &b);
            }
            EvtClose(ev);
        }
    }
    flush(w, &b);
    xfree(b.p); wb_free(&b.text); wb_free(&data);
}

// ------------------------------------------------------------------ the workers

typedef struct { Collect *c; Channel *logs; int nlogs; volatile LONG next; } Work;

static void worker_init(Worker *w, Collect *c)
{
    memset(w, 0, sizeof(*w));
    w->c = c;
    w->sys_ctx = EvtCreateRenderContext(0, NULL, EvtRenderContextSystem);
    w->user_ctx = EvtCreateRenderContext(0, NULL, EvtRenderContextUser);
    w->bufcap = 8192; w->buf = xmalloc(w->bufcap);
    w->fmtcap = 4096; w->fmt = xmalloc(w->fmtcap * sizeof(wchar_t));
}

static void worker_done(Worker *w)
{
    cache_free(&w->publishers); cache_free(&w->tasks); cache_free(&w->accounts);
    xfree(w->buf); xfree(w->fmt);
    if (w->sys_ctx) EvtClose(w->sys_ctx);
    if (w->user_ctx) EvtClose(w->user_ctx);
}

static DWORD WINAPI worker(void *arg)
{
    Work *wk = arg;
    Worker w;
    worker_init(&w, wk->c);
    for (;;)
    {
        if (wk->c->stop && *wk->c->stop) break;
        LONG i = InterlockedIncrement(&wk->next) - 1;
        if (i >= wk->nlogs) break;
        read_log(&w, wk->logs[i].name);
        InterlockedIncrement(&wk->c->channels_done);
    }
    worker_done(&w);
    return 0;
}

int64_t collect_file(Collect *c, const wchar_t *path, const wchar_t *as_name, wchar_t *err, int errcap)
{
    err[0] = 0;
    EVT_HANDLE q = EvtQuery(NULL, path, L"*", EvtQueryFilePath | EvtQueryForwardDirection);
    if (!q) { swprintf(err, errcap, L"Could not open %ls (error %lu).", path, GetLastError()); return -1; }
    SRWLOCK own = SRWLOCK_INIT;
    bool mine = !c->lock;
    if (mine) c->lock = &own;
    AcquireSRWLockExclusive(c->lock);
    int ch = store_channel(c->store, as_name);
    store_remove_channel(c->store, ch, UINT64_MAX);   // opened again: read again
    c->store->ch[ch].saved = 1;
    ReleaseSRWLockExclusive(c->lock);
    int64_t before = c->events_added;
    Worker w;
    worker_init(&w, c);
    read_query(&w, ch, q);
    worker_done(&w);
    EvtClose(q);
    if (mine) c->lock = NULL;
    return c->events_added - before;
}

// ------------------------------------------------------------------ live: subscriptions to the logs' new events

typedef struct LiveCtx { struct Live *live; int i; } LiveCtx;

struct Live {
    int n;
    EVT_HANDLE *subs;
    wchar_t **names;
    volatile LONG *changed;
    LiveCtx *ctx;           // one per subscription: its callback's context
    HANDLE wake;
};

static DWORD WINAPI on_log_event(EVT_SUBSCRIBE_NOTIFY_ACTION action, PVOID ctx, EVT_HANDLE ev)
{
    (void)ev; (void)action;
    LiveCtx *x = ctx;
    InterlockedExchange(&x->live->changed[x->i], 1);
    SetEvent(x->live->wake);
    return 0;
}

Live *live_start(const wchar_t *const *names, int n, HANDLE wake)
{
    Live *l = xcalloc(1, sizeof(Live));
    l->n = n; l->wake = wake;
    l->subs = xcalloc((size_t)(n ? n : 1), sizeof(EVT_HANDLE));
    l->names = xcalloc((size_t)(n ? n : 1), sizeof(wchar_t *));
    l->changed = xcalloc((size_t)(n ? n : 1), sizeof(LONG));
    LiveCtx *ctx = l->ctx = xcalloc((size_t)(n ? n : 1), sizeof(LiveCtx));
    for (int i = 0; i < n; i++)
    {
        l->names[i] = wdup(names[i]);
        ctx[i].live = l; ctx[i].i = i;
        // a log this user may not read (Security without administrator rights) has no subscription
        l->subs[i] = EvtSubscribe(NULL, NULL, names[i], L"*", NULL, &ctx[i], on_log_event, EvtSubscribeToFutureEvents);
    }
    return l;
}

int live_count(const Live *l) { int k = 0; for (int i = 0; i < l->n; i++) k += l->subs[i] != NULL; return k; }

wchar_t **live_take(Live *l, int *n)
{
    *n = 0;
    wchar_t **out = xmalloc((size_t)(l->n ? l->n : 1) * sizeof(wchar_t *));
    for (int i = 0; i < l->n; i++) if (InterlockedExchange(&l->changed[i], 0)) out[(*n)++] = l->names[i];
    return out;
}

void live_stop(Live *l)
{
    if (!l) return;
    for (int i = 0; i < l->n; i++) { if (l->subs[i]) EvtClose(l->subs[i]); xfree(l->names[i]); }   // EvtClose waits for a running callback
    xfree(l->subs); xfree(l->names); xfree((void *)l->changed);
    xfree(l->ctx);
    xfree(l);
}

int64_t collect_run(Collect *c)
{
    int64_t before = c->events_added;
    SRWLOCK own = SRWLOCK_INIT;
    if (!c->lock) c->lock = &own;   // the workers add to the store together: it is always locked
    int n = 0;
    Channel *all = evt_channels(&n, true);
    if (!all) return 0;
    // the logs to read: those with events (a log that cannot be opened is tried too, so its error is known), and
    // those the index has events of (cleared since)
    Work wk = { c, xmalloc((size_t)(n ? n : 1) * sizeof(Channel)), 0, 0 };
    for (int i = 0; i < n; i++)
    {
        if (c->only && _wcsicmp(all[i].name, c->only)) continue;
        if (c->only_list)
        {
            bool listed = false;
            for (int k = 0; k < c->nonly && !listed; k++) listed = !_wcsicmp(all[i].name, c->only_list[k]);
            if (!listed) continue;
        }
        bool known = false;
        if (c->lock) AcquireSRWLockShared(c->lock);
        int k = store_find_channel(c->store, all[i].name);
        known = k >= 0 && c->store->ch[k].last_record > 0;
        if (c->lock) ReleaseSRWLockShared(c->lock);
        // analytic and debug logs are traces that cannot be read while they run (Event Viewer hides them); a log
        // that cannot be opened is tried when it is a Windows log, so the window can say why (Security)
        bool trace = all[i].type == CHANNEL_ANALYTIC || all[i].type == CHANNEL_DEBUG;
        bool want = all[i].records > 0 || (all[i].records < 0 && evt_is_windows_log(all[i].name));
        if ((!trace && want) || known || c->only || c->only_list) wk.logs[wk.nlogs++] = all[i];
    }
    // the biggest first, so one big log does not end up alone at the end
    for (int i = 1; i < wk.nlogs; i++)
        for (int j = i; j > 0 && wk.logs[j].records > wk.logs[j - 1].records; j--) { Channel t = wk.logs[j]; wk.logs[j] = wk.logs[j - 1]; wk.logs[j - 1] = t; }
    c->channels_total = wk.nlogs; c->channels_done = 0; c->denied = 0;
    SYSTEM_INFO si; GetSystemInfo(&si);
    int threads = c->threads > 0 ? c->threads : (int)si.dwNumberOfProcessors;
    if (threads > 8) threads = 8;
    if (threads > wk.nlogs) threads = wk.nlogs > 0 ? wk.nlogs : 1;
    HANDLE h[8]; int nh = 0;
    for (int i = 1; i < threads; i++) { h[nh] = CreateThread(NULL, 0, worker, &wk, 0, NULL); if (h[nh]) nh++; }
    worker(&wk);
    if (nh) WaitForMultipleObjects(nh, h, TRUE, INFINITE);
    for (int i = 0; i < nh; i++) CloseHandle(h[i]);
    if (c->lock) AcquireSRWLockExclusive(c->lock);
    store_prune_before(c->store, c->since);
    if (c->lock) ReleaseSRWLockExclusive(c->lock);
    xfree(wk.logs);
    evt_channels_free(all, n);
    if (c->lock == &own) c->lock = NULL;
    return c->events_added - before;
}
