# QuickEventSearch

Instant search in the Windows event logs for Windows 10 and 11, written in C (Win32). The window is laid out like
Event Viewer (the logs on the left, the events and the selected event in the middle, Actions on the right) with
QuickSearch's search box on top and a timeline of the events found. The program needs no runtime: the C runtime is
linked in (`/MT`).

The build, the setup and the uninstaller come from [QuickSearch](https://github.com/rupturre5/quicksearch)
(QuickSearchN), as will its search box, shortcuts, themes and dialogs.

## Status: M1 (0.2.0)

- **Index:** every log with events is read in the background (several threads; the first time, the last 90 days)
  into an index in memory: each event's level, time, source, ID, task, log, user, computer, process, record, its
  message (as Event Viewer's General tab shows it) and its data. Every text is kept once. The index is saved in
  `%LOCALAPPDATA%\QuickEventSearch\index.qes` (the user's own profile: it holds what the logs hold) and loaded at
  start, so it is searchable at once; then only the new events are read (every minute, and F5), the events a log
  lost (cleared, overwritten) and those older than 90 days are dropped. `QUICKEVENTSEARCH_HOME` puts it elsewhere.
  On a test machine: 84,000 events of 118 logs read in 4 s, updated in 1.5 s, loaded in 0.4 s.
- **Search language:** words (AND), `|` / `OR`, `!` / `NOT`, `< >` and `( )`, `"phrases"`, `*` `?`, fields `id:`
  `level:` `source:` `log:` `msg:` `data:` `task:` `user:` `computer:` `pid:` `record:` `date:` (lists with `;`,
  ranges `4624-4634`, `>4000`, dates `today`, `last2hours`, `thisweek`, `2026-12-01..2026-12-16`), modifiers
  `case:` `ww:` `regex:` `diacritics:`, `count:`. Accents are ignored unless asked (Romanian ș and ț too). A text is
  tested once per search, however many events share it: 1–5 ms for fields, about 50 ms for words over 84,000 events.
- **Window:** the search box searches every log, or the log or folder chosen in the tree; the timeline and the list
  (with a Log column) show what it found; General shows the stored message; Search menu: Match case Ctrl+I, whole
  word Ctrl+B, diacritics Ctrl+M, regex Ctrl+R; F1 the syntax; F5 updates the index.
- **Command line:** `qes index <file.qes> [days] [threads]`, `qes search <file.qes> "<search>"`,
  `qes batch <file.qes> tests\searches.txt`, `qes stats <file.qes>`, and M0's `channels`, `latest`, `message`, `xml`.
- **Tests:** `build-native.cmd test`: 67 engine tests (search language, removal, compaction, the file, 200 damaged
  files) and 33 setup tests; setup's self-test now indexes System, searches it, saves and loads the index.
- The Security log needs administrator rights (Restart as administrator comes in M2).
- To watch: the index keeps every message whole; logs with long messages (PowerShell: up to 28,000 characters an
  event) make it large (71 MB here). Keeping messages as their template plus the event's data is the way to shrink it
  if a machine with millions of events needs it.

## Plan

| Milestone | What |
|---|---|
| M0 | Skeleton, build, setup and uninstaller, the Event Viewer layout (0.1.0) |
| M1 | The engine: an index of the events (read in the background, kept up to date, saved), the search language, `qes` index / search / batch, tests (0.2.0) |
| M2 | QuickSearch's window: themes (System, Light, Dark, Gray, Black), shortcuts, filters, bookmarks, history, settings |
| M3 | The timeline: zoom, choosing a time range as a filter |
| M4 | Event Viewer's actions: Event Properties, filter by source / ID, events around this one, save as .evtx / CSV / XML |
| M5 | Live updates, the user guide, release 1.0 |

## Building

Needs Visual Studio Build Tools with the C++ workload and a Windows SDK (found with `vswhere`).

    build-native.cmd          builds bin\ and the release files in dist\, each with the version at the end:
                              QuickEventSearch-<v>.exe, QuickEventSearch-Setup-<v>.exe,
                              QuickEventSearch-Uninstall-<v>.exe, qes-<v>.exe
    build-native.cmd test     also runs the engine tests and the setup tests (install, update, uninstall in a test folder)

The version is in `src\version.h`. Setup installs the program under its plain name (`QuickEventSearch.exe`), so
shortcuts and updates keep working from one version to the next. The icons are drawn by `src\make-icons.ps1`.
