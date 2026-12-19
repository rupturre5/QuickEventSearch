# QuickEventSearch

Instant search in the Windows event logs for Windows 10 and 11, written in C (Win32). The window is laid out like
Event Viewer (the logs on the left, the events and the selected event in the middle, Actions on the right) with
QuickSearch's search box on top and a timeline of the events found, and two more tabs: CrashForensics (why the
computer or a program crashed) and Error codes (a glossary of Windows' error codes). The program needs no runtime: the
C runtime is linked in (`/MT`).

The build, the setup and the uninstaller come from [QuickSearch](https://github.com/rupturre5/quicksearch)
(QuickSearchN), and so do its search box, shortcuts, themes and dialogs.

## Status: 1.9.8

- **Window:** Event Viewer's layout with bars between the panes (tree, timeline, list, event pane, Actions) that are
  dragged to resize them; the sizes, the columns, the window's place and every choice are kept in
  `%LOCALAPPDATA%\QuickEventSearch\settings.json`. Themes System, Light, Dark, Gray and Black (menus, lists, tree,
  dialogs). The tray icon, close to the tray, start hidden, a hotkey (off by default), one copy at a time, File >
  Restart as administrator (for the Security log). Under the search row, the tabs Events | CrashForensics | Error
  codes (Ctrl+Shift+E / K / G) with each tab's buttons. The search row (arrows, search box with a larger font in a
  frame that takes the accent colour, filter, When) has one height and lines up with the tabs.
- **Searching:** next to the search box, the filter (Everything, Errors and critical, Warnings, Application crashes, Unexpected
  shutdowns, Start-up and shutdown, Sign-ins, Failed sign-ins, Services, Windows Update, Installs, PowerShell, Disks,
  Network, and your own) and **When**: All, Last hour, Last 4 hours, Last day, Last week, Last year. Each filter's
  macro works in a search (`crash:`, `bsod:`, `logon:`, `crash:notepad`). Search options Ctrl+I/B/M/R; searches run
  on a thread of their own, and the text on every core: an 8-wide (SSE2) compare, each text tested once per search,
  wildcards and regular expressions tested first for the fixed part they must contain (1.6.2). Filter Current Log (Ctrl+Shift+F) builds a search as Event Viewer's dialog does (levels,
  sources, IDs like `1,3,5-99,-76`, task, user, computer, words). Search history (Ctrl+H), Back and Forward
  (Alt+Left/Right), bookmarks (Ctrl+D, Ctrl+Shift+B), Search syntax (F1), Settings (Ctrl+P).
- **List:** sorted by any column (a click on its header, Ctrl+1..9, View > Sort by); optional columns User,
  Computer, Process ID, Record, Message; Enter or a double-click opens Event Properties (General, Details, Previous,
  Next, Copy); Ctrl+C copies the event, Ctrl+Shift+C its XML.
- **Timeline:** bars, lines, area or a heat map (day of the week by hour); the mouse wheel zooms, Shift+wheel or the
  middle button pans; a scroll bar under the axis (drag the thumb, click the track to page, double-click it to show
  everything; Left / Right, Page Up / Down, Home / End); dragging, or a double-click at the start and a click at the
  end, chooses a time range and the list shows only its events (Esc on the timeline cancels or clears it); a click on
  a bar selects its first event; the pointer shows a bar's counts.
- **Event Viewer's actions (M4):** Filter by this source, Filter by this event ID, Events around this one (every
  log, ±5 minutes, the event selected); for a log in the tree (right-click, Edit menu or Actions): Properties (type,
  path, maximum size, what happens when full, events, size, dates), Save All Events As (.evtx), Clear Log (saving it
  first if you want); Open Saved Log (.evtx: read into the index under Saved Logs, searchable like the others, kept
  whatever its age) and Remove Saved Log; the events found saved as CSV (UTF-8, opens in Excel) or XML.
- **CrashForensics (M7, M8):** a tab next to Events (Ctrl+Shift+K; Ctrl+Shift+A analyzes): a summary with the
  assumption, the suspects (modules ranked across crashes) and the crash dump settings with advice; the findings; the
  detail of each: the stop code's parameters explained, the module at fault (maker, version), the stack, the drivers
  not made by Microsoft loaded in the dump, every occurrence, and the errors and warnings of the index within 10
  minutes. Stop errors, unexpected shutdowns (power, freeze, power button), graphics driver recoveries, hardware (WHEA)
  and disk errors, program crashes and hangs grouped by program. Analyze this computer, one dump, or a folder of dumps.
  Function names on the stacks are optional and off by default (Microsoft's public symbol server, which receives the
  module names; needs Debugging Tools for Windows). Reports as PDF or CSV (file names only: no path, account or
  computer). Sources: the indexed events, Windows Error Reporting's Report.wer files, crash dumps (the kernel dump
  header; dbgeng.dll for modules and stacks) and Microsoft's bug check code reference. Built from public formats and
  documentation only. `qes crash <file.qes> [file.dmp | folder] [--symbols]` prints the analysis.
- **Error codes (M9):** a glossary tab (Ctrl+Shift+G) of Windows' system error codes, HRESULTs, NTSTATUS values
  and bug checks (over 10,000): search by number in any form (5, 0x80070005, -2147024891) or by words; Windows' own
  description, the parts of the number, the wrapped system error code, a stop code's meaning and parameters, a link to
  Microsoft's page. Look up the codes of an event (Ctrl+Shift+L) or of a crash. Names generated from the Windows SDK's
  headers by `tools\gen-errcodes.py` (`src\errcodes.h`); descriptions from FormatMessage at run time.
  `qes err <code or words>`.
- **Themes:** System, Light, Dark, Gray, Black and 28 more (View > Theme > More light / dark themes, or Settings):
  `src\themes.h`, the palettes of `themes.rs` (colour values of the gedit style schemes at
  https://github.com/mig/gedit-themes). An extra theme colours the window, menus bar, list (its selected row too),
  tree, timeline, panes and dialogs.
- **Panes:** the arrows at both ends of the search row hide or show the log tree and the Actions pane
  (View menu, Ctrl+Alt+Left / Right).
- **Timeline report (M6):** right-click the timeline (or View > Timeline, or Actions): a PDF (the chart, the busiest
  periods, the day × hour heat map, the top sources, event IDs and logs) or a CSV (every bin, the heat map, every source,
  ID and log) of the events found. Counts only: no message, account or computer name. The PDF is written by
  `src\pdf.c` (standard fonts, nothing embedded).
- **Live (M5):** the program subscribes to every log it reads; new events are in the index and the list within a
  second or two (the status bar shows how many logs it follows). Every 5 minutes it also looks for new logs; live
  changes are saved at most every 5 minutes and on exit.
- **Privacy:** the index stays in `%LOCALAPPDATA%` (your profile only); nothing is sent anywhere except, when you
  choose them, CrashForensics' Function names (module names and ids to Microsoft's public symbol server; off by
  default) and Error codes' Microsoft documentation (opens a page in the browser). Reports name files only.
- **User guide:** `docs\QuickEventSearch-User-Guide.pdf` (Help > User guide; installed by setup), made from
  `docs\guide.html` by `docs\build-guide.ps1` (Microsoft Edge prints it).
- **Index:** as in M1 (every log with events, kept up to date, saved in `%LOCALAPPDATA%`), plus Rebuild and the
  number of days kept in Settings (1–3650; Last year needs 365). The index file's format is now `QESI0002`: an older
  index is read again once.
- **Command line (`qes`):** `index <file.qes> [days] [threads]`, `search <file.qes> "<search>" [n]`,
  `batch <file.qes> tests\searches.txt`, `stats <file.qes>`, `props <log>`, `export <log> <file.evtx>`,
  `open <file.qes> <file.evtx>`, `channels [--all]`, `latest <log> [n]`, `message|xml <log> <record>`,
  `crash <file.qes> [file.dmp | folder] [--symbols]`, `err <code or words>`, `version`. Exit codes: 0 done, 1 an error
  (a bad search, a log that does not exist, an error code `qes err` does not know, an event the log no longer has, a missing file, a regular expression too
  costly to finish, with the reason on stderr), 2 wrong arguments (the usage is printed).
- **Since 1.6.3:** one copy per data folder (a second start shows that folder's window); a too costly regular expression
  stops within seconds with a red "results incomplete" status; CrashForensics buttons that do not fit are under **»**;
  `exit.log` in the data folder says why each run ended; Actions pane items run on a click, or on Enter / Space (never by moving over them with the arrow keys).
- **Since 1.6.5:** clearer command-line errors and exit codes (0 / 1 / 2); unsupported regex escapes and reversed ranges
  (`id:5-1`) are errors; filters and bookmarks are never dropped unseen (a name is asked for; macros are checked);
  crash reports carry no names; Event Properties steps with Ctrl+↑ / Ctrl+↓ and its "k of N" follows the list;
  a hidden start keeps the window maximized; the timeline's drag stops at the chart's edge; Enter works in the search
  box, the event list and the Actions pane.
- **Since 1.7.2:** a bookmark that does not keep the search can be saved (it crashed before) and leaves the search as
  it is; Tab reaches every pane and leaves multi-line texts; focus returns after a dialog; Enter / Down go from the
  Error codes and History search boxes to their lists.
- **Since 1.7.3:** the timeline report's bars, busiest periods and hours count only the events of its time range; the
  Actions pane shows where the keyboard is and its keys skip the headings; the focus comes back after Alt+Tab, a
  message box or the syntax window, and moves on when its pane is hidden; in CrashForensics or Error codes, Down in
  the search box goes to that view's list and Enter shows the events found; Back from "Events around this one"
  returns to the search it came from.
- **Since 1.7.4:** `qes latest <log> <n>` with a huge n reads the log instead of running out of memory, and a
  non-number is a usage error; the command line never shows a message box. An OR with nothing after it (still being typed)
  no longer finds every event; Back after emptying the search or after "Events around" goes to the last search kept,
  and Forward after "Events around" no longer jumps to an old one; the timeline report's bars follow the local clock,
  say "1 minute", and a range without events says so; Organize filters' red line follows the filter shown and only a
  built-in filter is called one; a dialog gets its focused control back when it is active again.
- **Since 1.7.5:** a NOT, `!` or empty side of `|` with nothing after it (still being typed) is left out rather
  than finding nothing or everything; `count:` alone says its value is missing; a search has at most 4096 words
  (a huge one used gigabytes); `qes err` takes words of any length (a very long one stopped it); starting the
  program again while a dialog is open brings that dialog forward.
- **Since 1.7.6:** the CrashForensics view hides the computer's name and the account in the events listed around a
  crash (User =, ClientMachine = and the like); the guide and the syntax window describe operators left out while
  typing, the 4096-word limit and count:, and quote their regex examples with |. An open Event Properties keeps
  following its event when the live index tidies itself. A settings.json that cannot be read is kept as settings.bad.json
  (its filters and bookmarks are not lost at the next save). Add to filters' warnings carry its own title.
- **Since 1.7.7:** a modifier holds for a whole group, as the guide says (`case:<Error Windows>`,
  `ww:(disk | error)`); `count:` takes only a whole number; an `OR` with nothing before it is left out; the
  CrashForensics view masks account SIDs (S-1-5-21-…) too; the Menu key or Shift+F10 opens the timeline's menu. Organize / Add to filters' refusal names the filter and its problem; Filter Current Log
  does not apply a search shown in red.
- **Since 1.7.8:** Error codes: a code's exact name (`e_fail`) comes first; a word with ( ) inside a group keeps
  its ) and | (`regex:<pipe(line|x)>` said "a ( has no )").
- **Since 1.8.0:** a level's name as a word also finds that level, as a number finds its event ID: `critical 41`
  finds the critical events with ID 41. The glossary has S_OK, S_FALSE and NO_ERROR; a name
  used twice (E_FAIL) lists its usual code (0x80004005) before the old 0x800000xx one. An unreadable settings.json is now also
  reported in the status bar at start.
- **Since 1.8.1:** the CrashForensics view masks profile folders written with doubled or forward slashes too
  (`C:\\Users\\…`); S_OK and S_FALSE have their own descriptions (S_FALSE read "Incorrect function."). The guide and the syntax
  window say that `critical 41` also finds texts with both words, and that `level:critical id:41` finds only those
  events.
- **Since 1.8.2:** the timeline report's PDF says how many logs its Logs table leaves out ("…and N more logs"); a
  regular expression nests groups at most 50 deep (1000 never ended); `qes crash <folder>` does not print the folder's
  name (a profile folder's is an account's); the escape error lists every escape supported; the guide on exit codes
  and `[[:alpha:]]` matches the program. The syntax window shows its longest descriptions whole (with a scroll bar).
- **Since 1.8.3:** a regular expression with a very long alternation or a class of thousands of
  characters is stopped like any costly pattern (it ran for minutes): the status bar says the results are incomplete;
  `qes err` with an unknown code says so on the error output. The timeline report's busiest periods no longer list one
  period twice.
- **Since 1.8.4:** an ordinary group of alternatives (`(denied|timeout|refused)`) and an ordinary class complete
  again (1.8.3 stopped them as costly after half a second); only lists of more than 16 alternatives and classes of
  more than 64 ranges are counted as extra work, a long text may take longer before it is given up on, and the
  characters a scan looks at count toward the search's budget (`[\w.-]+@[\w.-]+` no longer runs past it).
- **Since 1.8.5:** the uninstaller's "delete your index and settings" deletes the real data folder
  (`%LOCALAPPDATA%\QuickEventSearch`; it deleted an empty `data` folder in the install folder), and setup no longer
  makes that folder; with regex on, a pattern that starts with `(` and goes on after its `)` (`regex:<(ab)+>`) is a
  pattern, not a group of the search; the window's place and column widths are saved when Windows ends the session;
  Organize filters refuses two filters of one name; crash reports give a module's version at the time of the crash
  (the event's or the dump's, not the file's now), and a cut-short program dump or a file that only starts with
  `MDMP` no longer makes up a crash; `qes` reports a bad number (n, days 1–3650, threads 0–64, a record) as wrong
  arguments; each build makes the guide again (1.8.4 shipped the 1.8.3 guide); a list with a quoted value
  (`source:"Service Control Manager";disk`, as Filter Current Log writes it) finds each value (it found nothing);
  `level:information` finds the events of a provider's own level (above 5) shown as Information; `date:` with an
  hour past 23 or a minute past 59 is a bad date (it went on into the next days); a huge relative date (`date:past999999999days`) is "since 1601" (it said the range was reversed);
  the guide says which levels `level:` finds (0 and a provider's own numbers above 5 are Information).
- **Since 1.8.6:** `level:<3` (a range of shown levels) no longer finds the events shown as Information (level 0 or
  a provider's own level above 5; `level:0` and `level:16` still find them); with regex on, `(?:…)` is the pattern's
  group; Esc that closes a menu no longer also clears the search. Crash reports: a cut-short program dump whose list of
  modules is gone, or a "PAGEDU64" file with no Windows build, makes no crash; a module's version is only the event's or
  the dump's (none when neither has it, never the file's now); a program's finding shows the stack of a crash in the
  module it names (python.exe showed one crash's module with another's stack); Settings refuses a number of days that is not a whole number
  (`1.5` was read as 1 and the index dropped its older events); a copied program dump is dated by the time it holds,
  not by the copy.
- **Since 1.8.7:** the actions on an event (Event Properties, Copy, Filter by this source or ID, Events around, Save
  as CSV/XML) are greyed out in the menus and only show a note in CrashForensics and Error codes (they acted on a hidden, unrelated event
  of the Events list); two crashes of one program a minute apart each keep their own dump in the computer-wide
  analysis (one was lost when the events of that time were not indexed); a dump is matched to its own event by the
  process ID. Filter names are trimmed, so `Network` and `Network ` are refused as one name; Restore defaults in Organize
  filters asks first and the guide says it removes your own filters too. A number of 2^64 or more is a bad number (it
  wrapped round to 0); a month or day 00 is a bad date; a doubled OR (`OR OR`, `| OR`) is one OR; the guide says an
  update drops the events a log overwrote.
- **Since 1.8.8:** Save the events found as CSV/XML is greyed in CrashForensics and Error codes too; with regex on, a
  repeat count above 100000 (`a{1,1000000}`) or a repeat of a repeat (`a{1,2}{3}`, `a+{2}`) is an error (it was read as
  text and found nothing); a number of 2^63-1 or more is bad in `id:`, `pid:`, `record:`, `level:` and `date:`, and 2^63 or more in `count:` (`id:9223372036854775807` said
  the range is reversed); `date:pastdays` with no number is a bad date; `qes latest <log> <n>` with n of 2^63 or more
  is a usage error, as `message` and `xml`; renaming or moving the chosen filter in Organize filters keeps it chosen
  (it switched to Everything).
- **Since 1.9.0:** `qes err` and `qes message` no longer end their lines with a doubled carriage return; `qes export`
  refuses a file that already exists (it replaced any file of that name); `qes open` with a log it can read no event
  from is an error and leaves the index as it was; a search stopped early says so on its own result line too;
  `qes crash` with a file that is not a dump finds no dump; `id:>9223372036854775806` is a bad number (it said the
  range is reversed); with regex on, a counted repeat of a group that can match nothing (`(?:a?){2}b`) found too little
  (each pass had to match something); the guide gives the nesting limits and says that a `!` right after a modifier
  is text. The timeline report's Save dialog writes a CSV when CSV report is chosen (it wrote a PDF unless .csv was
  typed); Timeline report is greyed in CrashForensics and Error codes; qes.exe has the window's manifest, so a module is
  described the same way by both, and a description of a file on disk of another version than the one that crashed is
  not shown; `qes crash` with two dumps or folders is a usage error; the guide gives the short button names.
  A hotkey taken by another program is said in the status bar for a few seconds (the search that followed hid it at
  once); Organize bookmarks shows a bookmark's filter that was renamed or deleted as "no longer a filter" and keeps it
  (it was changed to the first filter); Previous and Next in Event Properties are greyed at the ends of the results.
- **Since 1.9.1:** with regex on, a pass that is still missing may consume after an empty one (`(?:\b|e){2}rror`
  found only "eerror"); a second start with the data folder written another way (`home\`, a relative or short name)
  finds the copy running on it (two copies shared one index); `qes crash` with a folder counts only the dumps it can
  read and names the others (a text file named .dmp counted as a dump); `qes batch` skips lines of spaces and indented
  `#` lines too.
- **Since 1.9.2:** Add to bookmarks asks before it replaces a bookmark of the same name (it replaced it unasked);
  `qes err` reads a short word of the letters a-f (`bad`, `cafe`) as a word, not a hex number (only 8 hex digits
  without `0x` are a number); `qes export` of a log that does not exist says so as `props` does; `qes index ""` is a
  usage error at once; the guide says a regular expression ignores case but not accents, and that `*` and `?` are
  wildcards inside quotes too.
- **Since 1.9.3:** a time the clock skips when it goes forward in spring (`date:2025-03-30T03` here) is a range of
  nothing, not "the range is reversed", and a range ending in it ends where the skip ends; an accent typed as a mark of
  its own after the letter (e + U+0301, as text pasted from a Mac has it) is ignored as é is.
- **Since 1.9.4:** the timeline's bars, axis and heat map and the timeline report use each moment's own offset
  (summer or winter time), as the event list does: in a winter every summer event sat an hour early, and bars of an
  hour or more now follow the local clock across a change (a day is midnight to midnight, 23 or 25 hours); in
  CrashForensics and Error codes the note that an action needs an event of the Events list stays a few seconds, and
  Look up codes in Error codes says what it does; in Events with no event chosen, the Actions pane's event actions say
  so; a WER BEX report's exception code is read from its own field (it took the offset).
- **Since 1.9.5:** a second start with the data folder written as `\\?\C:\...` finds the copy running on it; the
  Search menu (200 filters) and the Bookmarks menu (400 bookmarks) say how many more there are and where to find them.
- **Since 1.9.6:** `qes` commands given more arguments than they take, or an option they do not know
  (`qes channels --x`, `qes version extra`), are usage errors (they were ignored; `search`, `batch` and `err` take
  words as before); a log name Windows refuses (`""`, `a\b`, a file's path) says "There is no log named …" and the
  Security log says it needs administrator rights, not "error 15000" or "error 5"; output that cannot be written (a
  full disk, a closed output) ends with exit code 1; the guide says `qes index` with fewer days drops older events and
  `qes crash` with a folder looks in its subfolders too.
- **Since 1.9.7:** more days in Settings (Keep events of the last N days) read the index again once, so the older
  events are found (an update reads only the events after the newest the index has: 365 days kept the 90 it had); the
  guide says `qes index` with more days needs a new index, how to find a `"`, that a phrase does not run across a line
  break, that every field takes a `;` list, and that an event without a task category has the category None.
- **Since 1.9.8:** Save All Events As (and Clear Log's copy) over a file that exists saves under a name of its own
  first and replaces the old file only once the new one is whole (a save that failed, such as Security without
  administrator rights, had deleted the old file); the hour the clock skips in spring is no row in the timeline report
  and no dip to 0 in the line and area charts; the report's bars are of the timeline's round sizes (doubling gave
  5 min 20 s); pointing at a bar of a day or more shows the end's date too.
- **Tests:** `build-native.cmd test`: 193 engine tests (the index, the search language, macros, filters, time ranges, sorting, crash dumps, the error
  code glossary) and 33 setup tests (run them with no copy of the program open).

## Plan

| Milestone | What |
|---|---|
| M0 | Skeleton, build, setup and uninstaller, the Event Viewer layout (0.1.0) |
| M1 | The engine: an index of the events (read in the background, kept up to date, saved), the search language, `qes` index / search / batch, tests (0.2.0) |
| M2 | QuickSearch's window: themes (System, Light, Dark, Gray, Black), shortcuts, filters, bookmarks, history, settings, resize bars, When (done) |
| M3 | The timeline: zoom, choosing a time range as a filter, bars / lines / area / heat map (0.4.0, done) |
| M4 | Event Viewer's actions: Event Properties, filter by source / ID, events around this one, log properties, clear, save as .evtx, open saved logs, CSV / XML (0.5.0, done) |
| M5 | Live updates, the user guide, release 1.0 (1.0.0, done) |
| M6 | Timeline report on demand (PDF, CSV) (1.1.0, done) |
| M7 | Crash analysis on demand: Windows crash dumps, WER reports and crash events, a probable cause, a report (PDF, CSV) (1.2.0, done) |
| M8 | The CrashForensics tab: suspects, parameters, stacks, drivers, events around a crash, dump settings, folders of dumps, optional symbols (1.4.0, done) |
| M9 | The error code glossary: Win32, HRESULT, NTSTATUS, bug checks; look up an event's codes (1.5.0, done) |

## Building

Needs Visual Studio Build Tools with the C++ workload and a Windows SDK (found with `vswhere`).

    build-native.cmd          builds bin\ and the release files in dist\, each with the version at the end:
                              QuickEventSearch-<v>.exe, QuickEventSearch-Setup-<v>.exe,
                              QuickEventSearch-Uninstall-<v>.exe, qes-<v>.exe,
                              QuickEventSearch-User-Guide-<v>.pdf (when docs\QuickEventSearch-User-Guide.pdf exists)
    build-native.cmd test     also runs the engine tests and the setup tests (install, update, uninstall in a test folder)

The version is in `src\version.h`. Setup installs the program under its plain name (`QuickEventSearch.exe`), so
shortcuts and updates keep working from one version to the next. The icons are drawn by `src\make-icons.ps1`.
