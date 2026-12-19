// Engine tests: the index (strings, removal, compaction, the file) and the search language, on events made here (no
// event log is read, so the results do not depend on the computer). qes-tests.exe; exit code 0 when all pass.
#include "qes.h"
#include <stdio.h>
#include <string.h>

static int pass, fail;
static void check(bool ok, const char *what) { if (ok) pass++; else { fail++; printf("FAIL: %s\n", what); } }

static int64_t ft(int y, int mo, int d, int h)
{
    SYSTEMTIME st = { (WORD)y, (WORD)mo, 0, (WORD)d, (WORD)h, 0, 0, 0 };
    FILETIME f; SystemTimeToFileTime(&st, &f);
    return ((int64_t)f.dwHighDateTime << 32) | f.dwLowDateTime;
}

static void add(Store *s, const wchar_t *log, uint64_t rec, int64_t time, uint8_t level, uint16_t id, const wchar_t *provider,
                const wchar_t *msg, const wchar_t *data, const wchar_t *user)
{
    EventIn e = { 0 };
    e.channel = store_channel(s, log); e.record = rec; e.time = time; e.level = level; e.id = id;
    e.provider = provider; e.message = msg; e.data = data; e.user = user; e.task_name = L"None"; e.computer = L"PC1";
    store_add(s, &e);
}

static Store *sample(void)
{
    Store *s = store_new();
    add(s, L"System", 1, ft(2026, 12, 1, 8), 4, 6005, L"EventLog", L"The Event log service was started.", L"", L"");
    add(s, L"System", 2, ft(2026, 12, 2, 9), 1, 41, L"Microsoft-Windows-Kernel-Power", L"The system has rebooted without cleanly shutting down first.", L"0 | 0", L"NT AUTHORITY\\SYSTEM");
    add(s, L"System", 3, ft(2026, 12, 3, 10), 2, 7000, L"Service Control Manager", L"The Spooler service failed to start due to the following error.", L"Spooler | %%1053", L"");
    add(s, L"Application", 1, ft(2026, 12, 3, 11), 2, 1000, L"Application Error", L"Faulting application name: notepad.exe, version 10.0", L"notepad.exe | 10.0", L"");
    add(s, L"Application", 2, ft(2026, 12, 4, 12), 3, 1530, L"Microsoft-Windows-User Profiles Service", L"Windows detected your registry file is still in use.", L"", L"PC1\\Ana");
    add(s, L"Application", 3, ft(2026, 12, 5, 13), 4, 16384, L"Microsoft-Windows-Security-SPP", L"Successfully scheduled Software Protection service for re-start.", L"", L"");
    add(s, L"Security", 10, ft(2026, 12, 5, 14), 0, 4625, L"Microsoft-Windows-Security-Auditing", L"An account failed to log on. Șters.", L"Ana | 0xc000006d", L"");
    return s;
}

static int count(Store *s, const wchar_t *text)
{
    wchar_t err[300];
    SearchOptions o = { 0 };
    Query *q = query_parse(text, o, err, 300);
    if (!q) return -1;
    int n = 0;
    int *h = query_run(q, s, NULL, 0, INT64_MAX, &n);
    xfree(h); query_free(q);
    return n;
}

static void expect(Store *s, const wchar_t *text, int want)
{
    int got = count(s, text);
    char what[400];
    snprintf(what, 400, "%ls: %d (wanted %d)", text, got, want);
    check(got == want, what);
}

int main(void)
{
    printf("-- strings\n");
    Store *s = store_new();
    uint32_t a = store_intern(s, L"Hello", 5), b = store_intern(s, L"Hello", 5), c = store_intern(s, L"Hellö", 5);
    uint32_t ro = store_intern(s, L"ȘȚșț", 4);
    check(!wcscmp(store_fold(s, ro), L"stst"), "Romanian ș and ț fold to s and t");
    check(a == b && a != c && a != 0, "a text is kept once");
    check(!wcscmp(store_fold(s, c), L"hello"), "the folded copy: lower-case, accents removed");
    check(store_intern(s, L"", 0) == 0 && store_len(s, 0) == 0, "string 0 is empty");
    store_free(s);

    printf("-- searches\n");
    s = sample();
    expect(s, L"", 7);
    expect(s, L"service", 4);                    // message, source (Service Control Manager), ...
    expect(s, L"SERVICE started", 1);
    expect(s, L"spooler", 1);
    expect(s, L"4625", 1);                       // a number is also an event ID
    expect(s, L"id:41", 1);
    expect(s, L"id:4624-4634", 1);
    expect(s, L"id:4634-4624", -1);                         // a reversed range is an error, not "nothing found"
    expect(s, L"date:2026-12-04..2026-12-02", -1);
    expect(s, L"id:41;6005;7000", 3);
    expect(s, L"id:>5000", 3);
    expect(s, L"level:error", 2);
    expect(s, L"level:critical;error", 3);
    expect(s, L"level:information", 3);          // LogAlways (0) counts as Information, as Event Viewer shows it
    expect(s, L"critical", 1);                   // a level's name as a word: that level (or the word in the text)
    expect(s, L"critical 41", 1);
    expect(s, L"warning", 1);
    expect(s, L"information", 3);
    expect(s, L"critical 7000", 0);
    expect(s, L"log:system", 3);
    expect(s, L"log:system level:error", 1);
    expect(s, L"source:kernel-power", 1);
    expect(s, L"user:ana", 1);
    expect(s, L"data:0xc000006d", 1);
    expect(s, L"msg:notepad", 1);
    expect(s, L"notepad | spooler", 2);
    expect(s, L"notepad OR spooler", 2);
    expect(s, L"notepad OR", 1);                 // an OR still being typed: not "or anything"
    expect(s, L"notepad |", 1);
    expect(s, L"(notepad OR)", 1);
    expect(s, L"(started OR)", 1);               // its one event has no "or" in it: "OR)" is the operator, not a word
    expect(s, L"<started OR>", 1);
    expect(s, L"started NOT", 1);                // a NOT still being typed: not "and nothing"
    expect(s, L"started !", 1);
    expect(s, L"(started NOT)", 1);
    expect(s, L"count:", -1);
    expect(s, L"started ||", 1);                 // an empty side of | is not "or anything"
    expect(s, L"| started", 1);
    expect(s, L"started || spooler", 2);
    expect(s, L"case:<Spooler service>", 1);     // a modifier holds for a whole group
    expect(s, L"case:<spooler>", 0);
    expect(s, L"case:(Spooler | NOTHERE)", 1);
    expect(s, L"regex:<Spool(er)>", 1);           // a ( inside a word keeps its ) and | in the word
    expect(s, L"regex:<Spool(er|xx)>", 1);
    expect(s, L"regex:<(Spool)+er>", 1);          // a pattern that starts with ( and goes on after its ): the pattern's
    expect(s, L"regex:(xx|Spool)er", 1);
    expect(s, L"regex:(?:Spooler)", 1);            // (? : always the regex's group
    expect(s, L"regex:<(Sp\\)?ool)+er>", 1);
    expect(s, L"regex:<(Spooler) service>", 1);   // a ( ) followed by a space is still a group of the search
    expect(s, L"<spool(er)>", 0);                 // not a regex: the word as written
    expect(s, L"count:3abc", -1);
    expect(s, L"OR spooler", 1);
    {   // regex groups nested 1000 deep: refused at once (they never ended); 40 deep: fine
        wchar_t deep[2200]; int k = 0;
        k += swprintf(deep + k, 20, L"regex:\"");
        for (int i = 0; i < 1000; i++) deep[k++] = '(';
        deep[k++] = 's';
        for (int i = 0; i < 1000; i++) deep[k++] = ')';
        deep[k++] = '"'; deep[k] = 0;
        ULONGLONG t0 = GetTickCount64();
        expect(s, deep, -1);
        check(GetTickCount64() - t0 < 2000, "regex groups nested 1000 deep are refused at once");
        k = swprintf(deep, 20, L"regex:\"");
        for (int i = 0; i < 40; i++) deep[k++] = '(';
        k += swprintf(deep + k, 20, L"Spooler");
        for (int i = 0; i < 40; i++) deep[k++] = ')';
        deep[k++] = '"'; deep[k] = 0;
        expect(s, deep, 1);
    }
    {   // a regex of 3000 alternatives on a long text: stopped (incomplete) quickly, never minutes
        WBuf b; wb_init(&b); wb_add(&b, L"regex:\"");
        for (int i = 0; i < 3000; i++) { wchar_t w[16]; swprintf(w, 16, i ? L"|q%dz" : L"q%dz", i); wb_add(&b, w); }
        wb_add(&b, L"\"");
        ULONGLONG t0 = GetTickCount64();
        count(s, b.s);
        check(GetTickCount64() - t0 < 5000, "a regex of 3000 alternatives ends within seconds");
        wb_free(&b);
    }
    {   // 500000 words: refused quickly (at most 4096), with little memory
        wchar_t *big = xmalloc(1000001 * sizeof(wchar_t));
        for (int i = 0; i < 1000000; i += 2) { big[i] = 'a'; big[i + 1] = ' '; }
        big[1000000] = 0;
        ULONGLONG t0 = GetTickCount64();
        expect(s, big, -1);
        check(GetTickCount64() - t0 < 2000, "a search of 500000 words is refused within 2 s");
        xfree(big);
    }
    expect(s, L"!log:system", 4);
    expect(s, L"NOT log:system", 4);
    expect(s, L"service !log:system", 2);
    expect(s, L"<notepad | spooler> level:error", 2);
    expect(s, L"(notepad | spooler) log:application", 1);
    expect(s, L"\"failed to start\"", 1);
    expect(s, L"\"failed start\"", 0);
    expect(s, L"fail*start", 1);
    expect(s, L"sters", 1);                      // diacritics ignored
    expect(s, L"diacritics:sters", 0);
    expect(s, L"case:spooler", 0);
    expect(s, L"case:Spooler", 1);
    expect(s, L"ww:log", 2);                     // "log on" and "Event log", not "EventLog"
    expect(s, L"regex:\"reboot(ed|ing)\"", 1);
    expect(s, L"date:2026-12-03", 2);
    expect(s, L"date:2026-12-02..2026-12-04", 4);
    expect(s, L"date:>2026-12-04", 2);
    expect(s, L"count:2", 2);
    expect(s, L"http://example", 0);             // an unknown field is plain text
    check(count(s, L"id:abc") < 0, "a bad number is an error");
    check(count(s, L"level:loud") < 0, "a bad level is an error");
    check(count(s, L"date:notadate") < 0, "a bad date is an error");
    check(count(s, L"date:2026-12-03T24") < 0 && count(s, L"date:2026-12-03T99") < 0 && count(s, L"date:2026-12-03T12:60") < 0,
          "an hour past 23 or a minute past 59 is a bad date (it went on into the next days)");
    check(count(s, L"date:2026-12-00") < 0 && count(s, L"date:2026-00") < 0 && count(s, L"date:2026-00-00") < 0, "a month or day 00 is a bad date");
    check(count(s, L"id:18446744073709551616") < 0 && count(s, L"level:18446744073709551617") < 0, "a number of 2^64 or more is bad, not wrapped");
    check(count(s, L"warning OR OR error") == count(s, L"warning | error") && count(s, L"warning | OR error") == count(s, L"warning | error")
          && count(s, L"warning OR OR OR error") == count(s, L"warning | error"), "a doubled OR is one OR");
    check(count(s, L"regex:<a{1,4294967296}>") < 0 && count(s, L"regex:<a{0,1000000}>") < 0 && count(s, L"regex:<a{1,2}{3}>") < 0
          && count(s, L"regex:<a+{2}>") < 0, "a repeat count above 100000, or a repeat of a repeat, is an error (not text that finds nothing)");
    check(count(s, L"count:18446744073709551616") < 0 && count(s, L"id:9223372036854775807") < 0 && count(s, L"date:pastdays") < 0,
          "count: of 2^64, id: of 2^63-1 and pastdays (no number) are bad");
    check(count(s, L"regex:\"(?:x?){2}Spooler\"") == count(s, L"regex:Spooler") && count(s, L"regex:\"(?:x{0}){3}Spooler\"") == count(s, L"regex:Spooler")
          && count(s, L"regex:\"(?:x|){2}Spooler\"") == count(s, L"regex:Spooler") && count(s, L"regex:Spooler") > 0,
          "a counted repeat of a group that can match nothing needs nothing");
    check(count(s, L"regex:<(?:\\b|S){2}pooler>") == count(s, L"regex:<(?:\\b|S)(?:\\b|S)pooler>") && count(s, L"regex:<(?:\\b|S){2}pooler>") > 0
          && count(s, L"regex:<(?:\\b|S){3}pooler>") == count(s, L"regex:<(?:\\b|S)(?:\\b|S)(?:\\b|S)pooler>"),
          "after an empty pass a missing pass may still consume ((?:\\b|e){2}rror)");
    expect(s, L"servic\x0065\x0301", 4);          // an accent as a mark of its own (e + U+0301) is ignored as é is
    expect(s, L"id:42..41", -1);                    // b before a: reversed
    {
        // a time the clock skips in spring (where this computer's time zone has one): a range of nothing, not reversed
        bool found = false, ok = true;
        for (int mo = 1; mo <= 12 && !found; mo++)
            for (int d = 1; d <= 28 && !found; d++)
                for (int h = 0; h < 23 && !found; h++)
                {
                    LocalTime a = { 2025, mo, d, h, 0, 0 }, b = { 2025, mo, d, h + 1, 0, 0 };
                    if (local_to_unix(a) != local_to_unix(b)) continue;
                    found = true;
                    wchar_t q1[80], q2[80];
                    swprintf(q1, 80, L"date:2025-%02d-%02dT%02d", mo, d, h);
                    swprintf(q2, 80, L"date:2025-%02d-%02dT%02d:59", mo, d, h);
                    ok = count(s, q1) == 0 && count(s, q2) == 0;
                }
        check(ok, "a time the clock skips is a range of nothing, not reversed");
    }
    {
        // the local clock of every hour of 2025 and back (the timeline's bars): the same moment, but for the second
        // pass of an hour the clock repeats in autumn, which goes back to the first
        const int64_t H = 3600LL * 10000000, y2025 = 1735689600LL * 10000000 + 116444736000000000LL;
        int odd = 0; bool fine = true;
        for (int k = 0; k < 8760; k++)
        {
            int64_t x = y2025 + k * H, back = ft_from_local(ft_local(x));
            if (back != x) { odd++; fine &= back == x - H; }
        }
        check(fine && odd <= 1, "a moment on the local clock and back is the same moment (summer and winter)");
    }
    check(count(s, L"date:past999999999days") == 7 && count(s, L"date:next999999999years") == 0, "a huge relative date is since 1601 (or until the end), not reversed");
    expect(s, L"source:\"Service Control Manager\";eventlog", 2);   // a list with a quoted value: each value
    expect(s, L"source:eventlog;\"Service Control Manager\"", 2);
    expect(s, L"source:\"Service Control Manager\";", 1);
    {   // a provider's own level (16) shows as Information: level:information finds it, and so does level:16
        Store *lv = store_new();
        add(lv, L"Application", 1, ft(2026, 12, 1, 8), 16, 8025, L"Microsoft-Windows-HelloForBusiness", L"A provider level.", L"", L"");
        add(lv, L"Application", 2, ft(2026, 12, 1, 9), 2, 1000, L"Application Error", L"An error.", L"", L"");
        expect(lv, L"level:information", 1);
        expect(lv, L"level:4", 1);
        expect(lv, L"level:16", 1);
        expect(lv, L"!level:information", 1);
        add(lv, L"Security", 3, ft(2026, 12, 1, 10), 0, 4624, L"Microsoft-Windows-Security-Auditing", L"Level 0.", L"", L"");
        expect(lv, L"level:<3", 1);                 // the error only: level 0 and 16 show as Information
        expect(lv, L"level:0", 1);
        expect(lv, L"level:>5", 1);
        expect(lv, L"level:information", 2);
        store_free(lv);
    }
    check(count(s, L"regex:\"(\"") < 0, "a bad regex is an error");
    {
        WBuf deep; wb_init(&deep);
        for (int i = 0; i < 500; i++) wb_add(&deep, L"<");
        check(count(s, deep.s) < 0, "nesting too deep is an error, not a crash");
        wb_free(&deep);
    }
    {
        wchar_t err[200]; SearchOptions o = { 0 };
        Query *q = query_parse(L"", o, err, 200);
        int n = 0; int *h = query_run(q, s, NULL, 0, INT64_MAX, &n);
        check(n == 7 && s->time[h[0]] >= s->time[h[1]] && s->time[h[5]] >= s->time[h[6]], "newest first");
        uint8_t only[8] = { 0 };
        only[store_find_channel(s, L"Application")] = 1;
        xfree(h); h = query_run(q, s, only, 0, INT64_MAX, &n);
        check(n == 3, "searched in one log");
        xfree(h); query_free(q);
    }

    printf("-- fast matching (1.6.2)\n");
    {
        Store *b = store_new();
        // 20,000 events: more than one chunk, so the search runs on several threads; every 7th says "needle", every
        // 13th has a long message with "Failed" at its very end (the last characters the 8-wide compare can reach)
        wchar_t msg[400];
        for (int i = 0; i < 20000; i++)
        {
            if (i % 13 == 0) { swprintf(msg, 400, L"%ls%d Failed", L"padding padding padding padding padding padding padding ", i); }
            else swprintf(msg, 400, L"event %d %ls", i, i % 7 == 0 ? L"needle here" : L"nothing");
            add(b, i % 2 ? L"System" : L"Application", (uint64_t)i + 1, ft(2026, 12, 1, 0) + (int64_t)i * 10000000, 4, 100, L"Prov", msg, L"", L"");
        }
        int need7 = 0, fail13 = 0, both = 0;
        for (int i = 0; i < 20000; i++) { bool n7 = i % 7 == 0 && i % 13 != 0, f13 = i % 13 == 0; need7 += n7; fail13 += f13; both += n7 || f13; }
        expect(b, L"needle", need7);
        expect(b, L"failed", fail13);
        expect(b, L"needle | failed", both);
        expect(b, L"!needle", 20000 - need7);
        expect(b, L"nee*le", need7);
        expect(b, L"n?edle", need7);
        expect(b, L"regex:\"FAIL(ed|ure)\"", fail13);               // ignoring case: the literal "fail" lowercased
        expect(b, L"case:regex:\"FAIL(ed|ure)\"", 0);
        expect(b, L"case:regex:\"Fail(ed|ure)\"", fail13);
        expect(b, L"regex:\"zz|needle\"", need7);                     // an alternation at the top: either word
        expect(b, L"regex:\"failed|needle\"", both);
        expect(b, L"regex:\"x|needle\"", need7);                      // a one-letter alternative: no prefilter
        expect(b, L"regex:\"ne+dle h\"", need7);
        expect(b, L"regex:\"\\p{L}\"", -1);                          // escapes it does not know are errors, not letters
        expect(b, L"regex:\"[[:alpha:]]\"", -1);
        expect(b, L"regex:\"\\x41\"", -1);
        expect(b, L"regex:\"needle\\s\\w\"", need7);                 // the known ones still work
        expect(b, L"ww:needl", 0);
        expect(b, L"ww:needle", need7);
        expect(b, L"d Failed", fail13);                               // short words (2 characters and 1)
        expect(b, L"\"g p\"", fail13);
        // the same search twice: the memos start again
        expect(b, L"needle", need7);
        // in order, newest first, after the threads put their chunks together
        wchar_t err[300]; SearchOptions o = { 0 };
        Query *q = query_parse(L"needle", o, err, 300);
        int n = 0; int *h = query_run(q, b, NULL, 0, INT64_MAX, &n);
        bool sorted = true; for (int i = 1; i < n; i++) sorted &= b->time[h[i - 1]] >= b->time[h[i]];
        check(n == need7 && sorted, "several threads: every hit once, newest first");
        xfree(h); query_free(q);
        // a pattern that spends each text's whole budget: the search's own budget ends it in seconds, and says so
        ULONGLONG t0 = GetTickCount64();
        q = query_parse(L"regex:\"(.*)*x\"", o, err, 300);
        h = query_run(q, b, NULL, 0, INT64_MAX, &n);
        ULONGLONG took = GetTickCount64() - t0;
        check(took < 15000 && query_incomplete(q), "a too costly regex stops early and is reported");
        xfree(h); query_free(q);
        q = query_parse(L"regex:\"fail(ed|ure)\"", o, err, 300);
        h = query_run(q, b, NULL, 0, INT64_MAX, &n);
        check(!query_incomplete(q) && n == fail13, "an ordinary regex is complete");
        xfree(h); query_free(q);
        // 1.8.3 stopped a short group of alternatives and an ordinary class as costly: both complete again
        q = query_parse(L"regex:\"(denied|timeout|failed)\"", o, err, 300);
        h = query_run(q, b, NULL, 0, INT64_MAX, &n);
        check(!query_incomplete(q) && n == fail13, "a short group of alternatives is complete");
        xfree(h); query_free(q);
        q = query_parse(L"regex:\"[a-z]+ed\\b\"", o, err, 300);
        h = query_run(q, b, NULL, 0, INT64_MAX, &n);
        check(!query_incomplete(q) && n >= fail13, "an ordinary class is complete");
        xfree(h); query_free(q);
        store_free(b);
    }

    printf("-- filters, macros, time, order\n");
    {
        wchar_t err[300]; SearchOptions o = { 0 };
        Macro m[] = { { L"crash", L"source:\"application error\" id:1000", { 0 } }, { L"loop", L"loop:", { 0 } }, { L"bad", L"id:", { 0 } } };
        int n = 0; int *h;
        Query *q = query_build(L"crash:", o, NULL, o, m, 3, err, 300);
        h = q ? query_run(q, s, NULL, 0, INT64_MAX, &n) : NULL; check(q && n == 1, "a macro inserts its search"); xfree(h); query_free(q);
        q = query_build(L"crash:notepad", o, NULL, o, m, 3, err, 300);
        h = q ? query_run(q, s, NULL, 0, INT64_MAX, &n) : NULL; check(q && n == 1, "macro:value adds the value"); xfree(h); query_free(q);
        q = query_build(L"crash:spooler", o, NULL, o, m, 3, err, 300);
        h = q ? query_run(q, s, NULL, 0, INT64_MAX, &n) : NULL; check(q && n == 0, "macro:value: both must match"); xfree(h); query_free(q);
        q = query_build(L"loop:", o, NULL, o, m, 3, err, 300);
        check(q == NULL, "a macro that uses itself is an error, not a hang"); query_free(q);
        q = query_build(L"service", o, L"log:system", o, m, 3, err, 300);
        h = q ? query_run(q, s, NULL, 0, INT64_MAX, &n) : NULL; check(q && n == 2, "the filter is ANDed with the search"); xfree(h); query_free(q);
        q = query_build(L"", o, L"id:", o, m, 3, err, 300);
        check(q == NULL && wcsstr(err, L"filter"), "a bad filter says so"); query_free(q);
        q = query_parse(L"", o, err, 300);
        h = query_run(q, s, NULL, ft(2026, 12, 3, 0), ft(2026, 12, 4, 0), &n);
        check(n == 2, "a time range: [lo, hi)"); xfree(h);
        h = query_run(q, s, NULL, 0, INT64_MAX, &n);
        results_sort(h, n, s, COL_ID, false);
        check(s->id[h[0]] == 41 && s->id[h[n - 1]] == 16384, "sorted by event ID");
        results_sort(h, n, s, COL_LEVEL, false);
        check(s->level[h[0]] == 1, "sorted by level: Critical first");
        results_sort(h, n, s, COL_TIME, false);
        check(s->time[h[0]] <= s->time[h[1]], "sorted by time, oldest first");
        results_sort(h, n, s, COL_SOURCE, true);
        check(CompareStringOrdinal(store_str(s, s->provider[h[0]]), -1, store_str(s, s->provider[h[1]]), -1, TRUE) >= CSTR_EQUAL, "sorted by source, descending");
        xfree(h); query_free(q);
    }

    printf("-- removal and compaction\n");
    int sys = store_find_channel(s, L"System");
    store_remove_channel(s, sys, 3);             // records 1 and 2 overwritten
    expect(s, L"log:system", 1);
    check(s->ch[sys].last_record == 3, "the newest record read stays");
    store_prune_before(s, ft(2026, 12, 4, 0));
    expect(s, L"", 3);
    int strings = s->nstr;
    store_compact(s);
    check(s->n == 3 && s->ndead == 0 && s->nstr < strings, "compaction drops the events and the texts no longer used");
    expect(s, L"service", 2);
    expect(s, L"4625", 1);
    store_remove_channel(s, sys, UINT64_MAX);
    check(s->ch[sys].last_record == 0, "a cleared log is read again from the start");

    printf("-- the file\n");
    wchar_t tmp[MAX_PATH], path[MAX_PATH], err[400];
    GetTempPathW(MAX_PATH, tmp);
    swprintf(path, MAX_PATH, L"%lsqes-test-%lu.qes", tmp, GetCurrentProcessId());
    store_free(s);
    s = sample();
    s->ch[store_channel(s, L"Saved: old.evtx")].saved = 1;
    check(store_save(s, path, err, 400) == 0, "saved");
    Store *t = store_load(path, err, 400);
    check(t && t->n == 7 && t->nch == s->nch && t->ch[store_find_channel(t, L"Security")].last_record == 10, "loaded back: events and logs");
    check(t && t->ch[store_find_channel(t, L"Saved: old.evtx")].saved, "a saved log stays marked as one");
    if (t)
    {
        expect(t, L"service", 4);
        expect(t, L"user:ana", 1);
        check(store_intern(t, L"EventLog", 8) == t->provider[0], "the loaded texts are found again (not added twice)");
        store_free(t);
    }
    // damaged files: an error, never a crash
    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    LARGE_INTEGER size; GetFileSizeEx(h, &size);
    char *buf = xmalloc((size_t)size.QuadPart); DWORD r;
    ReadFile(h, buf, (DWORD)size.QuadPart, &r, NULL);
    CloseHandle(h);
    int survived = 0, rejected = 0;
    for (int k = 0; k < 200; k++)
    {
        char *bad = xmalloc((size_t)size.QuadPart);
        memcpy(bad, buf, (size_t)size.QuadPart);
        DWORD len = (DWORD)size.QuadPart;
        if (k % 4 == 0) len = (DWORD)(k * 7919u % len);                      // cut short
        else for (int j = 0; j < 4; j++) bad[(k * 104729u + j * 7u) % len] ^= (char)(1 + k % 255);   // bytes changed
        h = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        DWORD w; WriteFile(h, bad, len, &w, NULL); CloseHandle(h);
        Store *x = store_load(path, err, 400);
        if (x) { count(x, L"service"); count(x, L"id:41"); store_free(x); }
        else rejected++;
        survived++;
        xfree(bad);
    }
    check(survived == 200 && rejected > 0, "200 damaged files: each rejected or searched, none crashed");
    xfree(buf);
    DeleteFileW(path);
    store_free(s);

    printf("-- ranges\n");
    int64_t lo, hi;
    check(range_number(L"4624-4634", 9, &lo, &hi) && lo == 4624 && hi == 4635, "a-b");
    check(range_date(L"today", 5, &lo, &hi) && hi - lo >= 23 * 3600 && hi - lo <= 25 * 3600, "today is a day");
    check(range_date(L"last2hours", 10, &lo, &hi) && hi - lo >= 7200 && hi - lo <= 7202, "last2hours");
    check(!range_date(L"2026-13-01", 10, &lo, &hi), "month 13 is not a date");

    // crash dumps: the kernel dump header (DUMP_HEADER64) and a user dump's signature
    {
        static uint8_t h[0x2000];
        memset(h, 0, sizeof(h));
        memcpy(h, "PAGEDU64", 8);
        uint32_t build = 19045, code = 0x3B, type = 4; uint64_t p[4] = { 0xC0000005, 0xFFFFF80374D3A057ULL, 0xFFFFDD015963E780ULL, 0 }; int64_t t = 134097375680000000LL;
        memcpy(h + 0x0C, &build, 4); memcpy(h + 0x38, &code, 4); memcpy(h + 0x40, p, 32); memcpy(h + 0xF98, &type, 4); memcpy(h + 0xFA8, &t, 8);
        CrashDumpInfo d;
        uint32_t nobuild = 0; memcpy(h + 0x0C, &nobuild, 4);
        check(!crash_dump_header(h, sizeof(h), &d), "PAGEDU64 with no Windows build is not a dump");
        memcpy(h + 0x0C, &build, 4);
        check(crash_dump_header(h, sizeof(h), &d) && d.kernel && d.bits == 64, "kernel dump header recognized");
        check(d.code == 0x3B && d.p[1] == 0xFFFFF80374D3A057ULL && d.build == 19045 && d.dump_type == 4 && d.time == t, "kernel dump header fields");
        memcpy(h, "MDMP", 4);
        check(!crash_dump_header(h, sizeof(h), &d), "a file that only starts with MDMP is not a dump");
        uint32_t ver = 0x0000A793, streams = 12, rva = 32;
        memcpy(h + 4, &ver, 4); memcpy(h + 8, &streams, 4); memcpy(h + 12, &rva, 4);
        uint32_t stamp = 1797926400;   // 2026-12-16 UTC
        memcpy(h + 20, &stamp, 4);
        check(crash_dump_header(h, sizeof(h), &d) && !d.kernel && d.time == unix_to_filetime(stamp), "user dump recognized, with its own time");
        memcpy(h, "ABCD", 4);
        check(!crash_dump_header(h, sizeof(h), &d), "not a dump");
        check(crash_bugcheck_name(0x3B) && !wcscmp(crash_bugcheck_name(0x3B), L"SYSTEM_SERVICE_EXCEPTION"), "stop code name");
        check(crash_bugcheck_name(0x124) && !wcscmp(crash_bugcheck_name(0x124), L"WHEA_UNCORRECTABLE_ERROR"), "stop code name 0x124");
        check(crash_bugcheck_name(0x12345) == NULL, "unknown stop code");
    }

    {
        // the error code glossary
        int hits[64];
        check(err_count() > 8000, "the glossary has the SDK's codes");
        int n = err_find(L"5", hits, 64);
        bool win = false, hr = false;
        for (int k = 0; k < n; k++) { const ErrCode *e = err_get(hits[k]); win |= e->kind == ERR_WIN32 && !strcmp(e->name, "ERROR_ACCESS_DENIED"); hr |= e->kind == ERR_HRESULT && !strcmp(e->name, "E_ACCESSDENIED"); }
        check(win && hr, "5 finds ERROR_ACCESS_DENIED and E_ACCESSDENIED");
        n = err_find(L"-2147024891", hits, 64);
        win = false; for (int k = 0; k < n; k++) win |= !strcmp(err_get(hits[k])->name, "ERROR_ACCESS_DENIED");
        check(win, "a negative HRESULT finds its system error code");
        n = err_find(L"0x80070005", hits, 64);
        check(n >= 2 && !strcmp(err_get(hits[0])->name, "E_ACCESSDENIED"), "the code equal to the number comes first, then the one it stands for");
        n = err_find(L"0xC0000005", hits, 64);
        bool av = false; for (int k = 0; k < n; k++) av |= !strcmp(err_get(hits[k])->name, "STATUS_ACCESS_VIOLATION");
        check(av, "0xC0000005 is STATUS_ACCESS_VIOLATION");
        n = err_find(L"0x124", hits, 64);
        bool bc = false; for (int k = 0; k < n; k++) bc |= err_get(hits[k])->kind == ERR_BUGCHECK && !strcmp(err_get(hits[k])->name, "WHEA_UNCORRECTABLE_ERROR");
        check(bc, "0x124 is the bug check WHEA_UNCORRECTABLE_ERROR");
        n = err_find(L"bad", hits, 64);
        bool badf = false; for (int k = 0; k < n; k++) badf |= !strcmp(err_get(hits[k])->name, "ERROR_BAD_FORMAT");
        check(n > 3 && badf, "a short word of the letters a-f (bad) is a word, not a hex number");
        n = err_find(L"C0000005", hits, 64);
        av = false; for (int k = 0; k < n; k++) av |= !strcmp(err_get(hits[k])->name, "STATUS_ACCESS_VIOLATION");
        check(av, "8 hex digits without 0x are still a number");
        n = err_find(L"access_denied", hits, 64);
        check(n > 3, "a name part finds codes");
        n = err_find(L"e_fail", hits, 64);
        check(n > 1 && !strcmp(err_get(hits[0])->name, "E_FAIL") && err_get(hits[0])->code == 0x80004005u, "a code's exact name comes first, its usual code first");
        n = err_find(L"s_ok", hits, 64);
        check(n >= 1 && !strcmp(err_get(hits[0])->name, "S_OK"), "S_OK is in the glossary");
        n = err_find(L"s_false", hits, 64);
        check(n >= 1 && !wcsstr(err_desc(hits[0]), L"Incorrect function"), "S_FALSE is not described as ERROR_INVALID_FUNCTION");
        int w = -1; n = err_find(L"0x5", hits, 64);
        for (int k = 0; k < n; k++) if (err_get(hits[k])->kind == ERR_WIN32) w = hits[k];
        check(w >= 0 && err_desc(w)[0], "Windows describes ERROR_ACCESS_DENIED");
        wchar_t q[200];
        check(err_codes_in(L"Faulting application x.exe, exception code 0xc0000005, version 1.2.3.4", q, 200) == 1 && !wcscmp(q, L"0xC0000005"), "the code in a crash event");
        check(err_codes_in(L"The service terminated with the following error: 1067. Build 19045.", q, 200) == 1 && !wcscmp(q, L"0x42B"), "a number after 'error'");
        check(err_codes_in(L"version 10.0.19041.1 at 0x7ff600001234 took 300 ms", q, 200) == 0, "no codes in versions and addresses");
    }

    printf("Engine tests: %d passed, %d failed\n", pass, fail);
    return fail ? 1 : 0;
}
