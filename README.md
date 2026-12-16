# QuickEventSearch

Instant search in the Windows event logs for Windows 10 and 11, written in C (Win32). The window is laid out like
Event Viewer (the logs on the left, the events and the selected event in the middle, Actions on the right) with
QuickSearch's search box on top and a timeline of the events found. The program needs no runtime: the C runtime is
linked in (`/MT`).

The build, the setup and the uninstaller come from [QuickSearch](https://github.com/rupturre5/quicksearch)
(QuickSearchN), as will its search box, shortcuts, themes and dialogs.

## Status: M0 (0.1.0)

- **Window:** the logs as Event Viewer shows them (Windows Logs; Applications and Services Logs grouped by
  publisher, without the analytic and debug logs), the newest 2000 events of the chosen log (Level, Date and Time,
  Source, Event ID, Task Category), the selected event (General: summary and message; Details: XML), the Actions
  pane, a timeline of the events shown (stacked by level; a click selects the events of that time) and a search box
  that filters the events shown by source, event ID, level and task. F5 refresh, Ctrl+F search box, Ctrl+C copy.
- **Command line:** `bin\qes.exe channels [--all]`, `latest <log> [n]`, `message <log> <record>`, `xml <log> <record>`.
- **Setup and uninstaller:** `QuickEventSearch-Setup.exe` installs for all users into `Program Files\QuickEventSearch`
  with its own Apps entry, shortcuts and start entry, and runs the program's self-test (it lists the logs and reads
  System).
- The Security log needs administrator rights; without them it shows "Access is denied".

## Plan

| Milestone | What |
|---|---|
| M0 | Skeleton, build, setup and uninstaller, the Event Viewer layout (this version) |
| M1 | The engine: an index of the events (read in the background, kept up to date, saved), the search language, `qes` scan / search / bench, tests |
| M2 | QuickSearch's window: themes (System, Light, Dark, Gray, Black), shortcuts, filters, bookmarks, history, settings |
| M3 | The timeline: zoom, choosing a time range as a filter |
| M4 | Event Viewer's actions: Event Properties, filter by source / ID, events around this one, save as .evtx / CSV / XML |
| M5 | Live updates, the user guide, release 1.0 |

## Building

Needs Visual Studio Build Tools with the C++ workload and a Windows SDK (found with `vswhere`).

    build-native.cmd          builds bin\ and the release files in dist\, each with the version at the end:
                              QuickEventSearch-<v>.exe, QuickEventSearch-Setup-<v>.exe,
                              QuickEventSearch-Uninstall-<v>.exe, qes-<v>.exe
    build-native.cmd test     also runs the setup tests (install, update, uninstall in a test folder)

The version is in `src\version.h`. Setup installs the program under its plain name (`QuickEventSearch.exe`), so
shortcuts and updates keep working from one version to the next. The icons are drawn by `src\make-icons.ps1`.
