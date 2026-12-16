// The index: the events in memory, column by column, with every text kept once (see qes.h), and its file.
#include "qes.h"
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define MAGIC "QESI0002"

// ------------------------------------------------------------------ strings

static uint32_t hash(const wchar_t *s, int n)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) { h ^= s[i]; h *= 16777619u; }
    return h;
}

static void rehash(Store *s, int cap)
{
    xfree(s->slots);
    s->slots = xcalloc((size_t)cap, sizeof(int32_t));
    s->slots_cap = cap;
    for (int i = 0; i < s->nstr; i++)
    {
        uint32_t k = hash(store_str(s, i), s->str_len[i]) & (uint32_t)(cap - 1);
        while (s->slots[k]) k = (k + 1) & (uint32_t)(cap - 1);
        s->slots[k] = i + 1;
    }
}

// Appends a string (no look-up); its id.
static uint32_t push_str(Store *s, const wchar_t *str, int len)
{
    if (s->text_len + len + 1 > s->text_cap)
    {
        int64_t cap = s->text_cap ? s->text_cap : 1 << 16;
        while (s->text_len + len + 1 > cap) cap *= 2;
        s->text = xrealloc(s->text, (size_t)cap * sizeof(wchar_t));
        s->fold = xrealloc(s->fold, (size_t)cap * sizeof(wchar_t));
        s->text_cap = cap;
    }
    if (s->nstr == s->str_cap)
    {
        s->str_cap = s->str_cap ? s->str_cap * 2 : 1024;
        s->str_off = xrealloc(s->str_off, (size_t)s->str_cap * sizeof(int64_t));
        s->str_len = xrealloc(s->str_len, (size_t)s->str_cap * sizeof(int32_t));
    }
    wchar_t *t = s->text + s->text_len, *f = s->fold + s->text_len;
    wmemcpy(t, str, (size_t)len); t[len] = 0;
    wmemcpy(f, str, (size_t)len); f[len] = 0;
    w_lower(f, len); w_fold(f, len);
    s->str_off[s->nstr] = s->text_len; s->str_len[s->nstr] = len;
    s->text_len += len + 1;
    return (uint32_t)s->nstr++;
}

uint32_t store_intern(Store *s, const wchar_t *str, int len)
{
    if (!str || len <= 0) return 0;
    if ((s->nstr + 1) * 2 > s->slots_cap) rehash(s, s->slots_cap ? s->slots_cap * 2 : 4096);
    uint32_t k = hash(str, len) & (uint32_t)(s->slots_cap - 1);
    for (; s->slots[k]; k = (k + 1) & (uint32_t)(s->slots_cap - 1))
    {
        int id = s->slots[k] - 1;
        if (s->str_len[id] == len && !wmemcmp(store_str(s, id), str, (size_t)len)) return (uint32_t)id;
    }
    uint32_t id = push_str(s, str, len);
    s->slots[k] = (int32_t)id + 1;
    return id;
}

static uint32_t intern_z(Store *s, const wchar_t *str) { return str ? store_intern(s, str, (int)wcslen(str)) : 0; }

// ------------------------------------------------------------------ store

Store *store_new(void)
{
    Store *s = xcalloc(1, sizeof(Store));
    push_str(s, L"", 0);
    rehash(s, 4096);
    return s;
}

#define COLUMNS(X) X(time) X(record) X(provider) X(message) X(data) X(task_name) X(computer) X(user) X(pid) X(id) X(task) X(channel) X(level) X(dead)

void store_free(Store *s)
{
    if (!s) return;
    xfree(s->text); xfree(s->fold); xfree(s->str_off); xfree(s->str_len); xfree(s->slots); xfree(s->ch);
#define FREE(c) xfree(s->c);
    COLUMNS(FREE)
#undef FREE
    xfree(s);
}

static void grow(Store *s, int need)
{
    if (need <= s->cap) return;
    int cap = s->cap ? s->cap : 4096;
    while (cap < need) cap *= 2;
#define GROW(c) s->c = xrealloc(s->c, (size_t)cap * sizeof(*s->c));
    COLUMNS(GROW)
#undef GROW
    s->cap = cap;
}

int store_find_channel(const Store *s, const wchar_t *name)
{
    for (int i = 0; i < s->nch; i++) if (!_wcsicmp(store_str(s, s->ch[i].name), name)) return i;
    return -1;
}

int store_channel(Store *s, const wchar_t *name)
{
    int i = store_find_channel(s, name);
    if (i >= 0) return i;
    if (s->nch == s->ch_cap) { s->ch_cap = s->ch_cap ? s->ch_cap * 2 : 64; s->ch = xrealloc(s->ch, (size_t)s->ch_cap * sizeof(StoreChannel)); }
    StoreChannel *c = &s->ch[s->nch];
    memset(c, 0, sizeof(*c));
    c->name = intern_z(s, name);
    return s->nch++;
}

void store_add(Store *s, const EventIn *e)
{
    grow(s, s->n + 1);
    int i = s->n++;
    s->time[i] = e->time; s->record[i] = e->record;
    s->provider[i] = intern_z(s, e->provider); s->message[i] = intern_z(s, e->message); s->data[i] = intern_z(s, e->data);
    s->task_name[i] = intern_z(s, e->task_name); s->computer[i] = intern_z(s, e->computer); s->user[i] = intern_z(s, e->user);
    s->pid[i] = e->pid; s->id[i] = e->id; s->task[i] = e->task; s->channel[i] = (uint16_t)e->channel; s->level[i] = e->level;
    s->dead[i] = 0;
    if (e->channel >= 0 && e->channel < s->nch && e->record > s->ch[e->channel].last_record) s->ch[e->channel].last_record = e->record;
    InterlockedIncrement64(&s->gen);
}

int store_live(const Store *s) { return s->n - s->ndead; }

static void kill(Store *s, int i) { if (!s->dead[i]) { s->dead[i] = 1; s->ndead++; } }

void store_remove_channel(Store *s, int ch, uint64_t below_record)
{
    int before = s->ndead;
    for (int i = 0; i < s->n; i++) if (s->channel[i] == ch && s->record[i] < below_record) kill(s, i);
    if (below_record == UINT64_MAX && ch >= 0 && ch < s->nch) s->ch[ch].last_record = 0;
    if (s->ndead != before) InterlockedIncrement64(&s->gen);
}

void store_prune_before(Store *s, int64_t filetime)
{
    int before = s->ndead;
    for (int i = 0; i < s->n; i++) if (s->time[i] < filetime && !s->ch[s->channel[i]].saved) kill(s, i);
    if (s->ndead != before) InterlockedIncrement64(&s->gen);
}

void store_compact(Store *s)
{
    // the events left, in order
    int k = 0;
    for (int i = 0; i < s->n; i++)
    {
        if (s->dead[i]) continue;
        if (k != i)
        {
#define MOVE(c) s->c[k] = s->c[i];
            COLUMNS(MOVE)
#undef MOVE
        }
        k++;
    }
    s->n = k; s->ndead = 0;
    // the strings still used: channel names and the events' texts, renumbered in their old order
    uint32_t *map = xcalloc((size_t)s->nstr, sizeof(uint32_t));   // old id -> new id + 1 (0: unused)
    map[0] = 1;
    for (int c = 0; c < s->nch; c++) map[s->ch[c].name] = 1;
    uint32_t *cols[] = { s->provider, s->message, s->data, s->task_name, s->computer, s->user };
    for (int c = 0; c < 6; c++) for (int i = 0; i < s->n; i++) map[cols[c][i]] = 1;
    int used = 0;
    for (int i = 0; i < s->nstr; i++) if (map[i]) used++;
    if (used < s->nstr)
    {
        Store t = { 0 };   // the new string pool
        for (int i = 0; i < s->nstr; i++) if (map[i]) map[i] = push_str(&t, store_str(s, i), s->str_len[i]) + 1;
        for (int c = 0; c < s->nch; c++) s->ch[c].name = map[s->ch[c].name] - 1;
        for (int c = 0; c < 6; c++) for (int i = 0; i < s->n; i++) cols[c][i] = map[cols[c][i]] - 1;
        xfree(s->text); xfree(s->fold); xfree(s->str_off); xfree(s->str_len);
        s->text = t.text; s->fold = t.fold; s->text_len = t.text_len; s->text_cap = t.text_cap;
        s->str_off = t.str_off; s->str_len = t.str_len; s->nstr = t.nstr; s->str_cap = t.str_cap;
        rehash(s, s->slots_cap);
    }
    xfree(map);
    InterlockedIncrement64(&s->gen);
}

// ------------------------------------------------------------------ the file

typedef struct { HANDLE h; bool ok; } Out;
static void put(Out *o, const void *p, size_t n)
{
    const char *c = p;
    while (o->ok && n)
    {
        DWORD part = n > (1u << 30) ? (1u << 30) : (DWORD)n, w = 0;
        if (!WriteFile(o->h, c, part, &w, NULL) || w != part) o->ok = false;
        c += part; n -= part;
    }
}

int store_save(Store *s, const wchar_t *path, wchar_t *err, int errcap)
{
    if (s->ndead) store_compact(s);   // only then: it renumbers the events and texts the window holds
    wchar_t tmp[MAX_PATH + 8];
    swprintf(tmp, MAX_PATH + 8, L"%ls.tmp", path);
    Out o = { CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL), true };
    if (o.h == INVALID_HANDLE_VALUE) { swprintf(err, errcap, L"Could not write %ls (error %lu)", tmp, GetLastError()); return 1; }
    put(&o, MAGIC, 8);
    int32_t counts[3] = { s->nstr, s->nch, s->n };
    put(&o, counts, sizeof(counts));
    put(&o, &s->text_len, sizeof(int64_t));
    put(&o, s->str_len, (size_t)s->nstr * sizeof(int32_t));
    put(&o, s->text, (size_t)s->text_len * sizeof(wchar_t));
    for (int c = 0; c < s->nch; c++) { put(&o, &s->ch[c].name, 4); put(&o, &s->ch[c].last_record, 8); put(&o, &s->ch[c].saved, 1); }
#define PUT(c) put(&o, s->c, (size_t)s->n * sizeof(*s->c));
    COLUMNS(PUT)
#undef PUT
    put(&o, MAGIC, 8);   // the end: a file cut short is noticed
    CloseHandle(o.h);
    if (!o.ok) { DeleteFileW(tmp); swprintf(err, errcap, L"Could not write %ls (the disk may be full)", tmp); return 1; }
    if (!MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp); swprintf(err, errcap, L"Could not replace %ls (error %lu)", path, GetLastError()); return 1; }
    return 0;
}

typedef struct { const char *p, *end; bool ok; } In;
static void get(In *in, void *dst, size_t n)
{
    if (!in->ok || (size_t)(in->end - in->p) < n) { in->ok = false; memset(dst, 0, n); return; }
    memcpy(dst, in->p, n); in->p += n;
}

Store *store_load(const wchar_t *path, wchar_t *err, int errcap)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (h == INVALID_HANDLE_VALUE) { swprintf(err, errcap, L"Could not open %ls (error %lu)", path, GetLastError()); return NULL; }
    LARGE_INTEGER size; GetFileSizeEx(h, &size);
    if (size.QuadPart < 36 || size.QuadPart > ((int64_t)1 << 40)) { CloseHandle(h); swprintf(err, errcap, L"%ls is not a QuickEventSearch index", path); return NULL; }
    char *buf = xmalloc((size_t)size.QuadPart);
    bool read_ok = true;
    for (int64_t done = 0; done < size.QuadPart && read_ok;)
    {
        DWORD part = (DWORD)min(size.QuadPart - done, 1 << 30), r = 0;
        read_ok = ReadFile(h, buf + done, part, &r, NULL) && r == part;
        done += r;
    }
    CloseHandle(h);
    In in = { buf, buf + size.QuadPart, read_ok };
    Store *s = NULL;
    char magic[8];
    get(&in, magic, 8);
    int32_t counts[3]; int64_t text_len;
    get(&in, counts, sizeof(counts)); get(&in, &text_len, 8);
    int64_t left = in.end - in.p;
    if (!in.ok || memcmp(magic, MAGIC, 8) || memcmp(in.end - 8, MAGIC, 8) || counts[0] < 1 || counts[1] < 0 || counts[2] < 0 ||
        counts[1] > 65535 || text_len < counts[0] || (int64_t)counts[0] * 4 > left || text_len * 2 > left || (int64_t)counts[2] * 8 > left)
        goto bad;
    s = xcalloc(1, sizeof(Store));
    int32_t *lens = xmalloc((size_t)counts[0] * sizeof(int32_t));
    get(&in, lens, (size_t)counts[0] * sizeof(int32_t));
    const wchar_t *text = (const wchar_t *)in.p;
    if (!in.ok || (in.end - in.p) < text_len * 2) { xfree(lens); goto bad; }
    in.p += text_len * 2;
    int64_t off = 0;
    for (int i = 0; i < counts[0]; i++)
    {
        if (lens[i] < 0 || off + lens[i] + 1 > text_len || text[off + lens[i]] != 0) { xfree(lens); goto bad; }
        push_str(s, text + off, lens[i]);
        off += lens[i] + 1;
    }
    xfree(lens);
    if (s->str_len[0] != 0) goto bad;
    int cap = 4096;
    while (s->nstr * 2 > cap) cap *= 2;   // room first: rehash puts every string in
    rehash(s, cap);
    for (int c = 0; c < counts[1]; c++)
    {
        uint32_t name; uint64_t last; uint8_t saved;
        get(&in, &name, 4); get(&in, &last, 8); get(&in, &saved, 1);
        if (!in.ok || name >= (uint32_t)s->nstr) goto bad;
        int k = store_channel(s, store_str(s, name));
        s->ch[k].last_record = last; s->ch[k].saved = saved ? 1 : 0;
    }
    grow(s, counts[2]);
    s->n = counts[2];
#define GET(c) get(&in, s->c, (size_t)s->n * sizeof(*s->c));
    COLUMNS(GET)
#undef GET
    if (!in.ok || in.end - in.p != 8) goto bad;
    for (int i = 0; i < s->n; i++)
    {
        uint32_t ids[] = { s->provider[i], s->message[i], s->data[i], s->task_name[i], s->computer[i], s->user[i] };
        for (int k = 0; k < 6; k++) if (ids[k] >= (uint32_t)s->nstr) goto bad;
        if (s->channel[i] >= s->nch) goto bad;
        if (s->dead[i]) s->ndead++;
    }
    xfree(buf);
    return s;
bad:
    store_free(s);
    xfree(buf);
    swprintf(err, errcap, L"%ls is not a QuickEventSearch index (or it is damaged)", path);
    return NULL;
}

// ------------------------------------------------------------------ data folder

const wchar_t *data_dir(void)
{
    static wchar_t dir[MAX_PATH];
    if (dir[0]) return dir;
    DWORD n = GetEnvironmentVariableW(L"QUICKEVENTSEARCH_HOME", dir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
    {
        wchar_t *local = NULL;
        if (SUCCEEDED(SHGetKnownFolderPath(&FOLDERID_LocalAppData, 0, NULL, &local))) swprintf(dir, MAX_PATH, L"%ls\\QuickEventSearch", local);
        else GetTempPathW(MAX_PATH, dir), wcscat(dir, L"QuickEventSearch");
        CoTaskMemFree(local);
    }
    CreateDirectoryW(dir, NULL);
    return dir;
}
