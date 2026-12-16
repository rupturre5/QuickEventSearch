// qes.exe: QuickEventSearch from the command line (tests and measurements). M0: the event log reader.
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
#include <fcntl.h>
#include <io.h>

static int usage(void)
{
    fwprintf(stderr, L"usage: qes channels [--all] | latest <log> [n] | message <log> <record> | xml <log> <record> | version\n");
    return 2;
}

int wmain(int argc, wchar_t **argv)
{
    _setmode(_fileno(stdout), _O_U8TEXT);
    _setmode(_fileno(stderr), _O_U8TEXT);
    if (argc < 2) return usage();
    const wchar_t *cmd = argv[1];
    if (!wcscmp(cmd, L"version")) { wprintf(L"QuickEventSearch %ls\n", QES_VERSION_SHORT); return 0; }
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
        int max = argc > 3 ? _wtoi(argv[3]) : 20, n = 0;
        if (max <= 0) return usage();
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
        uint64_t rec = _wcstoui64(argv[3], NULL, 10);
        wchar_t *s = !wcscmp(cmd, L"xml") ? evt_xml(argv[2], rec) : evt_message(argv[2], rec);
        wprintf(L"%ls\n", s);
        xfree(s);
        return 0;
    }
    return usage();
}
