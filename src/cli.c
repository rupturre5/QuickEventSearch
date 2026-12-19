// qes.exe: QuickEventSearch from the command line (tests and measurements).
//   qes index <file.qes> [days] [threads]   builds the index (or brings the saved one up to date) and saves it
//   qes search <file.qes> <search> [n]      the newest n matches (default 20) and the time taken
//   qes batch <file.qes> <searches.txt>     each search (one a line): its count and time
//   qes stats <file.qes>                    events, logs, strings, size
//   qes channels [--all]           the logs with events (--all: every log), with type and record count
//   qes latest <log> [n]           the newest n events of a log (default 20)
//   qes message <log> <record>     an event's message
//   qes xml <log> <record>         an event's XML
//   qes version
// Exit codes: 0 done, 1 error, 2 bad arguments.
#include "qes.h"
#include "version.h"
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <limits.h>
#include <fcntl.h>
#include <io.h>
#include <winevt.h>

static int usage(void)
{
    fwprintf(stderr, L"usage: qes index <file.qes> [days] [threads] | search <file.qes> <search> [n] | batch <file.qes> <searches.txt>\n"
                     L"     | stats <file.qes> | channels [--all] | latest <log> [n] | message <log> <record> | xml <log> <record> | version\n"
                     L"     | props <log> | export <log> <file.evtx> | open <file.qes> <file.evtx> | crash <file.qes> [file.dmp|folder] [--symbols]\n"
                     L"     | err <code or words>\n");
    return 2;
}

// A log the computer has (a name Event Viewer knows), or a message saying it does not; false then.
static bool log_exists(const wchar_t *name)
{
    EVT_HANDLE h = EvtOpenLog(NULL, name, EvtOpenChannelPath);
    if (h) { EvtClose(h); return true; }
    DWORD e = GetLastError();
    // a name Windows refuses as a log's name ("", a\b, x/*, a file's path) is no log either, not "error 15000"
    if (e == ERROR_EVT_CHANNEL_NOT_FOUND || e == ERROR_EVT_INVALID_CHANNEL_PATH) fwprintf(stderr, L"There is no log named %ls.\n", name);
    else if (e == ERROR_ACCESS_DENIED) fwprintf(stderr, L"The log %ls needs administrator rights (access denied).\n", name);
    else fwprintf(stderr, L"The log %ls cannot be read (error %lu).\n", name, e);
    return false;
}

static double ms_since(LARGE_INTEGER t0)
{
    LARGE_INTEGER f, t; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
}

static Store *open_index(const wchar_t *path)
{
    wchar_t err[400];
    Store *s = store_load(path, err, 400);
    if (!s) fwprintf(stderr, L"%ls\n", err);
    return s;
}

static void print_event(const Store *s, int i)
{
    wchar_t when[32];
    evt_format_time(s->time[i], when, 32);
    const wchar_t *msg = store_str(s, s->message[i]);
    if (!*msg) msg = store_str(s, s->data[i]);
    wchar_t line[121]; int k = 0;
    for (; msg[k] && k < 120; k++) line[k] = msg[k] == '\r' || msg[k] == '\n' || msg[k] == '\t' ? ' ' : msg[k];
    line[k] = 0;
    wprintf(L"%-11ls %ls  %5u  %-28.28ls %-36.36ls %ls\n", evt_level_name(s->level[i]), when, s->id[i], store_str(s, s->ch[s->channel[i]].name),
            store_str(s, s->provider[i]), line);
}

static int run_search(Store *s, const wchar_t *text, int show, bool quiet)
{
    wchar_t err[400];
    SearchOptions o = { 0 };
    LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
    Query *q = query_parse(text, o, err, 400);
    if (!q) { wprintf(L"%-40.200ls error: %ls\n", text, err); return -1; }   // a huge search is shown cut short
    int n = 0;
    int *hits = query_run(q, s, NULL, 0, INT64_MAX, &n);
    double ms = ms_since(t0);
    if (!quiet) for (int i = 0; i < n && i < show; i++) print_event(s, hits[i]);
    bool partial = query_incomplete(q);
    wprintf(quiet ? L"%8d  %8.2f ms  %.200ls%ls\n" : L"%d matches in %.2f ms%.0ls%ls\n", n, ms, text, partial ? L"  (incomplete: stopped early)" : L"");
    if (partial) fwprintf(stderr, L"The regular expression is too costly to try on every event: the search stopped early and its results are incomplete (%ls).\n", text);
    xfree(hits); query_free(q);
    return partial ? -1 : n;
}

// A whole number from lo to hi (the n, days, threads and record numbers): anything else is a usage error, not 0.
// Text to the console, whose text mode makes each \n a \r\n: a \r of the text itself is left out (it doubled)
static void put_text(FILE *f, const wchar_t *s)
{
    for (const wchar_t *c = s; *c; )
    {
        const wchar_t *e = wcschr(c, L'\r');
        if (!e) { fwprintf(f, L"%ls", c); break; }
        if (e > c) fwprintf(f, L"%.*ls", (int)(e - c), c);
        c = e + 1;
    }
}

static bool number_arg(const wchar_t *a, long long lo, long long hi, long long *v)
{
    wchar_t *end; errno = 0;
    *v = wcstoll(a, &end, 10);
    return end != a && !*end && errno != ERANGE && *v >= lo && *v <= hi;
}

static int run(int argc, wchar_t **argv);

int wmain(int argc, wchar_t **argv)
{
    qes_console = true;
    _setmode(_fileno(stdout), _O_U8TEXT);
    _setmode(_fileno(stderr), _O_U8TEXT);
    int r = run(argc, argv);
    // output that could not be written (a full disk, a closed output) ended with 0 as if all was written
    if (fflush(stdout) != 0 || ferror(stdout))
    {
        DWORD e = GetLastError();
        bool pipe_closed = GetFileType(GetStdHandle(STD_OUTPUT_HANDLE)) == FILE_TYPE_PIPE && (e == ERROR_NO_DATA || e == ERROR_BROKEN_PIPE);
        if (!pipe_closed) fwprintf(stderr, L"The output could not be written.\n");   // a reader that stopped early (| head) is not news
        if (!r) r = 1;
    }
    return r;
}

static int run(int argc, wchar_t **argv)
{
    if (argc < 2) return usage();
    const wchar_t *cmd = argv[1];
    // more arguments than a command takes (or an option it does not know) were ignored: a mistake, said as one
    // (search and batch take extra words as before; err takes words)
    static const struct { const wchar_t *c; int most; } Most[] = {
        { L"version", 2 }, { L"stats", 3 }, { L"channels", 3 }, { L"latest", 4 }, { L"message", 4 }, { L"xml", 4 },
        { L"props", 3 }, { L"export", 4 }, { L"open", 4 } };
    for (size_t i = 0; i < sizeof(Most) / sizeof(Most[0]); i++) if (!wcscmp(cmd, Most[i].c) && argc > Most[i].most) return usage();
    if (!wcscmp(cmd, L"channels") && argc == 3 && wcscmp(argv[2], L"--all")) return usage();
    if (!wcscmp(cmd, L"version")) { wprintf(L"QuickEventSearch %ls\n", QES_VERSION_SHORT); return 0; }
    if (!wcscmp(cmd, L"index") && argc >= 3)
    {
        long long days = 90, threads = 0;   // days as in Settings (1-3650); threads 0 = one per core
        if (argc > 3 && !number_arg(argv[3], 1, 3650, &days)) return usage();
        if (argc > 4 && !number_arg(argv[4], 0, 64, &threads)) return usage();
        if (argc > 5) return usage();
        if (!argv[2][0]) return usage();   // an empty index name failed only after the whole run
        wchar_t err[400];
        LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
        Store *s = GetFileAttributesW(argv[2]) != INVALID_FILE_ATTRIBUTES ? open_index(argv[2]) : store_new();
        if (!s) return 1;
        double load = ms_since(t0);
        FILETIME now; GetSystemTimeAsFileTime(&now);
        Collect c = { 0 };
        c.store = s; c.threads = (int)threads;
        c.since = (((int64_t)now.dwHighDateTime << 32) | now.dwLowDateTime) - (int64_t)days * 86400 * 10000000LL;
        QueryPerformanceCounter(&t0);
        int64_t added = collect_run(&c);
        double read = ms_since(t0);
        QueryPerformanceCounter(&t0);
        if (store_save(s, argv[2], err, 400)) { fwprintf(stderr, L"%ls\n", err); store_free(s); return 1; }
        double save = ms_since(t0);
        int unreadable = 0;
        for (int i = 0; i < s->nch; i++) if (s->ch[i].error[0]) { unreadable++; wprintf(L"  %ls: %ls\n", store_str(s, s->ch[i].name), s->ch[i].error); }
        wprintf(L"%lld events added from %ld logs (%d could not be read) in %.0f ms; %d events, %d strings in the index; load %.0f ms, save %.0f ms\n",
                (long long)added, c.channels_total, unreadable, read, store_live(s), s->nstr, load, save);
        store_free(s);
        return 0;
    }
    if (!wcscmp(cmd, L"search") && argc >= 4)
    {
        Store *s = open_index(argv[2]);
        if (!s) return 1;
        long long show = 20;   // 0: the count only
        if (argc > 4 && !number_arg(argv[4], 0, INT_MAX, &show)) { store_free(s); return usage(); }
        int r = run_search(s, argv[3], (int)show, false);
        store_free(s);
        return r < 0 ? 1 : 0;
    }
    if (!wcscmp(cmd, L"batch") && argc >= 4)
    {
        Store *s = open_index(argv[2]);
        if (!s) return 1;
        FILE *f = _wfopen(argv[3], L"rt, ccs=UTF-8");
        if (!f) { fwprintf(stderr, L"could not open %ls\n", argv[3]); store_free(s); return 1; }
        // one search per line, however long (a line is not cut into several searches)
        size_t cap = 1024, l = 0; wchar_t *line = xmalloc(cap * sizeof(wchar_t)); int bad = 0;
        for (;;)
        {
            wint_t ch = fgetwc(f);
            if (ch != WEOF && ch != '\n') { if (l + 1 >= cap) { cap *= 2; line = xrealloc(line, cap * sizeof(wchar_t)); } line[l++] = (wchar_t)ch; continue; }
            while (l && (line[l - 1] == '\r' || line[l - 1] == 0xFEFF)) l--;
            line[l] = 0;
            const wchar_t *t = line; while (*t == ' ' || *t == '\t') t++;
            if (*t && *t != '#' && run_search(s, line, 0, true) < 0) bad++;   // blank (spaces too) and # lines are skipped
            l = 0;
            if (ch == WEOF) break;
        }
        xfree(line);
        fclose(f); store_free(s);
        return bad ? 1 : 0;
    }
    if (!wcscmp(cmd, L"err") && argc >= 3)
    {
        // qes err <code or words>: the error code glossary (5, 0x80070005, -2147024891, access denied)
        WBuf qb; wb_init(&qb);   // the words, of any length (the glossary search reads the first 16)
        for (int i = 2; i < argc; i++) { if (i > 2) wb_add(&qb, L" "); wb_add(&qb, argv[i]); }
        const wchar_t *q = qb.s ? qb.s : L"";
        int *hits = xmalloc((size_t)err_count() * sizeof(int));
        int n = err_find(q, hits, err_count());
        for (int k = 0; k < n && k < 50; k++)
        {
            WBuf b; wb_init(&b);
            if (n <= 5) { err_text(hits[k], &b); wb_add(&b, L"\r\n"); }
            else
            {
                const ErrCode *e = err_get(hits[k]); wchar_t t[400];
                swprintf(t, 400, L"0x%08X  %-10.10ls %hs: %.120ls\r\n", e->code, e->kind == ERR_WIN32 ? L"Win32" : e->kind == ERR_HRESULT ? L"HRESULT" : e->kind == ERR_NTSTATUS ? L"NTSTATUS" : L"Bug check", e->name, err_desc(hits[k]));
                wb_add(&b, t);
            }
            put_text(stdout, b.s ? b.s : L"");
            wb_free(&b);
        }
        if (n > 50) fwprintf(stdout, L"… and %d more\n", n - 50);
        if (!n) fwprintf(stderr, L"No error code matches.\n");   // the reason of exit 1, on the error output (as the guide says)
        xfree(hits); wb_free(&qb);
        return n ? 0 : 1;
    }
    if (!wcscmp(cmd, L"crash") && argc >= 3)
    {
        // qes crash <file.qes> [file.dmp | folder] [--symbols]: the crash analysis, as text
        int flags = 0; const wchar_t *path = NULL;
        for (int i = 3; i < argc; i++)
            if (!wcscmp(argv[i], L"--symbols")) flags |= CRASH_SYMBOLS;
            else if (path) return usage();   // two dumps or folders: one at a time (it took the last)
            else path = argv[i];
        if (path && GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES)
        {
            fwprintf(stderr, L"Could not open %ls (error %lu).\n", path, GetLastError());
            return 1;
        }
        if (path && (GetFileAttributesW(path) & FILE_ATTRIBUTE_DIRECTORY)) flags |= CRASH_FOLDER;
        Store *s = path ? NULL : open_index(argv[2]);
        if (!path && !s) return 1;
        SRWLOCK lock = SRWLOCK_INIT;
        CrashReport *r = crash_analyze(s, &lock, path, flags);
        wchar_t *t = crash_text(r);
        { wchar_t *o = t; for (wchar_t *q = t; *q; q++) if (*q != '\r') *o++ = *q; *o = 0; }   // the console adds \r itself
        wprintf(L"%ls\n", t);
        xfree(t); crash_free(r); if (s) store_free(s);
        return 0;
    }
    if (!wcscmp(cmd, L"stats") && argc >= 3)
    {
        LARGE_INTEGER t0; QueryPerformanceCounter(&t0);
        Store *s = open_index(argv[2]);
        if (!s) return 1;
        double ms = ms_since(t0);
        int64_t mn = INT64_MAX, mx = 0;
        for (int i = 0; i < s->n; i++) { if (s->time[i] < mn) mn = s->time[i]; if (s->time[i] > mx) mx = s->time[i]; }
        wchar_t a[32] = L"", b[32] = L"";
        if (s->n) { evt_format_time(mn, a, 32); evt_format_time(mx, b, 32); }
        wprintf(L"%d events in %d logs, %ls .. %ls; %d strings, %.1f MB of text; loaded in %.0f ms\n", store_live(s), s->nch, a, b, s->nstr,
                (double)s->text_len * 2 / 1048576.0, ms);
        // the text by column (each text counted once, in the first column that uses it) and the largest texts
        static const wchar_t *const names[] = { L"message", L"data", L"provider", L"task", L"computer", L"user" };
        uint32_t *cols[] = { s->message, s->data, s->provider, s->task_name, s->computer, s->user };
        uint8_t *seen = xcalloc((size_t)s->nstr, 1);
        for (int c = 0; c < 6; c++)
        {
            int64_t chars = 0; int strings = 0;
            for (int i = 0; i < s->n; i++) if (!seen[cols[c][i]]) { seen[cols[c][i]] = 1; chars += store_len(s, cols[c][i]); strings++; }
            wprintf(L"  %-9ls %7d texts, %8.1f MB\n", names[c], strings, (double)chars * 2 / 1048576.0);
        }
        xfree(seen);
        int top[5] = { 0 };
        for (int i = 1; i < s->nstr; i++)
            for (int k = 0; k < 5; k++)
                if (!top[k] || store_len(s, i) > store_len(s, top[k])) { for (int j = 4; j > k; j--) top[j] = top[j - 1]; top[k] = i; break; }
        for (int k = 0; k < 5 && top[k]; k++)
        {
            int use = 0, col = -1, ev = -1;
            for (int c = 0; c < 6; c++) for (int i = 0; i < s->n; i++) if (cols[c][i] == (uint32_t)top[k]) { use++; if (col < 0) { col = c; ev = i; } }
            wprintf(L"  largest: %d chars, %ls of %d events, e.g. %ls id %u\n", store_len(s, top[k]), col >= 0 ? names[col] : L"-", use,
                    ev >= 0 ? store_str(s, s->provider[ev]) : L"-", ev >= 0 ? s->id[ev] : 0);
        }
        store_free(s);
        return 0;
    }
    if (!wcscmp(cmd, L"channels"))
    {
        bool all = argc > 2 && !wcscmp(argv[2], L"--all");
        static const wchar_t *const types[] = { L"Admin", L"Operational", L"Analytic", L"Debug" };
        ULONGLONG t0 = GetTickCount64();
        int n = 0, shown = 0;
        int64_t total = 0;
        Channel *c = evt_channels(&n, true);
        if (!c) { fwprintf(stderr, L"the logs could not be listed (error %lu)\n", GetLastError()); return 1; }
        for (int i = 0; i < n; i++)
        {
            if (!all && c[i].records <= 0) continue;
            shown++;
            if (c[i].records > 0) total += c[i].records;
            wprintf(L"%10lld  %-11ls %ls%ls\n", (long long)c[i].records, types[c[i].type & 3], c[i].name, c[i].enabled ? L"" : L"  (disabled)");
        }
        wprintf(L"%d logs shown of %d, %lld events, listed in %llu ms\n", shown, n, (long long)total, GetTickCount64() - t0);
        evt_channels_free(c, n);
        return 0;
    }
    if (!wcscmp(cmd, L"latest") && argc >= 3)
    {
        int max = 20, n = 0;
        if (argc > 3)
        {   // a whole number from 1; more than a log can hold reads the whole log
            wchar_t *end; errno = 0;
            long long v = wcstoll(argv[3], &end, 10);
            if (end == argv[3] || *end || v <= 0 || errno == ERANGE) return usage();   // 2^63 or more, as message and xml
            max = errno == ERANGE || v > 100000000 ? 100000000 : (int)v;
        }
        if (!log_exists(argv[2])) return 1;
        wchar_t err[400], when[32];
        ULONGLONG t0 = GetTickCount64();
        EventRow *r = evt_read_latest(argv[2], max, &n, err, 400);
        if (err[0]) { fwprintf(stderr, L"%ls\n", err); evt_rows_free(r, n); return 1; }
        for (int i = 0; i < n; i++)
        {
            evt_format_time(r[i].time, when, 32);
            wprintf(L"%-11ls %ls  %5u  %-40ls %ls  #%llu\n", evt_level_name(r[i].level), when, r[i].id, r[i].provider, r[i].task_name,
                    (unsigned long long)r[i].record);
        }
        wprintf(L"%d events in %llu ms\n", n, GetTickCount64() - t0);
        evt_rows_free(r, n);
        return 0;
    }
    if ((!wcscmp(cmd, L"message") || !wcscmp(cmd, L"xml")) && argc >= 4)
    {
        long long recv;
        if (!number_arg(argv[3], 1, LLONG_MAX, &recv)) return usage();
        uint64_t rec = (uint64_t)recv;
        bool xml = !wcscmp(cmd, L"xml");
        wchar_t *s = xml ? evt_xml(argv[2], rec) : evt_message(argv[2], rec);
        // an event the log no longer has (or never had) is an error, for scripts
        bool missing = xml ? !s[0] : !wcscmp(s, L"The event is no longer in the log.");
        if (missing) { if (log_exists(argv[2])) fwprintf(stderr, L"The event is no longer in the log.\n"); }   // else log_exists said which log is missing
        else { put_text(stdout, s); wprintf(L"\n"); }
        xfree(s);
        return missing ? 1 : 0;
    }
    if (!wcscmp(cmd, L"props") && argc >= 3)
    {
        if (!log_exists(argv[2])) return 1;
        wchar_t *t = evt_log_properties(argv[2]); wprintf(L"%ls", t); xfree(t); return 0;
    }
    if (!wcscmp(cmd, L"export") && argc >= 4)
    {
        wchar_t err[400];
        if (GetFileAttributesW(argv[3]) != INVALID_FILE_ATTRIBUTES)
        {   // it replaced any file of that name, unasked
            fwprintf(stderr, L"%ls already exists: delete it first, or give another name.\n", argv[3]);
            return 1;
        }
        if (!log_exists(argv[2])) return 1;   // as props and latest say it, not "the channel could not be found"
        if (!evt_export_log(argv[2], NULL, argv[3], err, 400)) { fwprintf(stderr, L"%ls\n", err); return 1; }
        wprintf(L"saved %ls\n", argv[3]);
        return 0;
    }
    if (!wcscmp(cmd, L"open") && argc >= 4)
    {
        // a saved log into an index (made if missing)
        wchar_t err[400];
        Store *s = GetFileAttributesW(argv[2]) != INVALID_FILE_ATTRIBUTES ? store_load(argv[2], err, 400) : store_new();
        if (!s) { fwprintf(stderr, L"%ls\n", err); return 1; }
        Collect c = { 0 };
        c.store = s;
        const wchar_t *base = wcsrchr(argv[3], '\\');
        wchar_t name[300]; swprintf(name, 300, L"Saved: %ls", base ? base + 1 : argv[3]);
        int64_t n = collect_file(&c, argv[3], name, err, 400);
        if (n < 0) { fwprintf(stderr, L"%ls\n", err); store_free(s); return 1; }
        if (n == 0)
        {   // an empty or damaged log: the index is left as it was (it got an empty log)
            fwprintf(stderr, L"No event could be read from %ls (an empty or damaged log); the index is unchanged.\n", argv[3]);
            store_free(s); return 1;
        }
        int r = store_save(s, argv[2], err, 400);
        wprintf(L"%lld events read as \"%ls\"; the index holds %d events\n", (long long)n, name, store_live(s));
        store_free(s);
        return r ? 1 : 0;
    }
    return usage();
}
