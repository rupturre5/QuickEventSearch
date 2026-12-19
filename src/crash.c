// Crash analysis (M7): what went wrong on this computer and a probable cause, from public sources only:
//  - the events in the index: stop errors (Kernel-Power 41, BugCheck 1001, Windows Error Reporting BlueScreen),
//    stops without a stop code, graphics driver recoveries (LiveKernelEvent, Display 4101), hardware errors
//    (WHEA-Logger), disk errors, application crashes (Application Error 1000, .NET Runtime 1026) and hangs (1002);
//  - Windows Error Reporting's report files (Report.wer);
//  - crash dumps: the kernel dump header (its documented layout) for the stop code, and Microsoft's debugger engine
//    (dbgeng.dll, part of Windows) for the module list and the stack, without symbols and without any network access;
//  - Microsoft's published bug check code reference, summarized below.
// The dumps are only read, locally. The findings name files (drivers, programs), never paths, accounts or computers.
#define INITGUID
#include "qes.h"
#include <DbgEng.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

// ------------------------------------------------------------------ the codes

typedef struct { uint32_t code; const wchar_t *name, *meaning, *cause; int addr_param; int kind; } BugCheck;
enum { BC_DRIVER, BC_HARDWARE, BC_DISK, BC_GRAPHICS, BC_SYSTEM, BC_MANUAL };

// addr_param: which parameter (1-4) holds the address of the code that failed, 0 if none.
static const BugCheck BugChecks[] = {
    { 0x0A, L"IRQL_NOT_LESS_OR_EQUAL", L"Kernel code touched memory it may not touch at that moment (a high IRQL).", L"Usually a faulty driver; sometimes faulty memory.", 4, BC_DRIVER },
    { 0x19, L"BAD_POOL_HEADER", L"A block of kernel memory (the pool) was found damaged.", L"Usually a driver that wrote past its memory; sometimes faulty memory.", 0, BC_DRIVER },
    { 0x1A, L"MEMORY_MANAGEMENT", L"The memory manager found its data damaged.", L"Often faulty memory (RAM); also drivers or disk problems.", 0, BC_HARDWARE },
    { 0x1E, L"KMODE_EXCEPTION_NOT_HANDLED", L"Kernel code raised an error that nothing handled.", L"Usually a faulty driver.", 2, BC_DRIVER },
    { 0x24, L"NTFS_FILE_SYSTEM", L"The NTFS file system failed.", L"Disk errors, a damaged file system or file system filter drivers (antivirus, backup).", 0, BC_DISK },
    { 0x3B, L"SYSTEM_SERVICE_EXCEPTION", L"An error happened while Windows ran a request of a program (a system call).", L"Usually a driver: graphics, antivirus and other third-party drivers most often.", 2, BC_DRIVER },
    { 0x3D, L"INTERRUPT_EXCEPTION_NOT_HANDLED", L"An error happened while handling an interrupt.", L"A driver or the hardware it serves.", 0, BC_DRIVER },
    { 0x4E, L"PFN_LIST_CORRUPT", L"The list of memory pages was found damaged.", L"A driver or faulty memory.", 0, BC_HARDWARE },
    { 0x50, L"PAGE_FAULT_IN_NONPAGED_AREA", L"Kernel code referred to memory that does not exist.", L"A driver (often antivirus or a filter driver), faulty memory or a damaged disk.", 3, BC_DRIVER },
    { 0x77, L"KERNEL_STACK_INPAGE_ERROR", L"Kernel data could not be read back from the paging file.", L"The disk, its cable or controller, or faulty memory.", 0, BC_DISK },
    { 0x7A, L"KERNEL_DATA_INPAGE_ERROR", L"Kernel data could not be read back from the paging file.", L"The disk, its cable or controller, or faulty memory.", 0, BC_DISK },
    { 0x7B, L"INACCESSIBLE_BOOT_DEVICE", L"Windows lost access to its own disk while starting.", L"A storage driver, a changed disk controller mode (BIOS), or the disk.", 0, BC_DISK },
    { 0x7C, L"BUGCODE_NDIS_DRIVER", L"A network driver failed.", L"The network adapter's driver.", 0, BC_DRIVER },
    { 0x7E, L"SYSTEM_THREAD_EXCEPTION_NOT_HANDLED", L"A system thread raised an error that nothing handled.", L"Usually a faulty driver.", 2, BC_DRIVER },
    { 0x7F, L"UNEXPECTED_KERNEL_MODE_TRAP", L"The processor raised a trap the kernel could not handle.", L"Hardware (overclocking, heat, memory) or a kernel stack overflow by a driver.", 0, BC_HARDWARE },
    { 0x8E, L"KERNEL_MODE_EXCEPTION_NOT_HANDLED", L"Kernel code raised an error that nothing handled.", L"Usually a faulty driver; sometimes faulty memory.", 2, BC_DRIVER },
    { 0x9C, L"MACHINE_CHECK_EXCEPTION", L"The processor reported a fatal hardware error.", L"Hardware: processor, memory, overclocking, heat or power.", 0, BC_HARDWARE },
    { 0x9F, L"DRIVER_POWER_STATE_FAILURE", L"A driver did not finish a power change (sleep, wake, shutdown) in time.", L"A driver, often network, USB, Bluetooth or graphics; update them, or check sleep settings.", 0, BC_DRIVER },
    { 0xA0, L"INTERNAL_POWER_ERROR", L"The power manager met a fatal error.", L"Drivers or firmware (BIOS) power support.", 0, BC_DRIVER },
    { 0xBE, L"ATTEMPTED_WRITE_TO_READONLY_MEMORY", L"A driver wrote to read-only memory.", L"A faulty driver.", 0, BC_DRIVER },
    { 0xC1, L"SPECIAL_POOL_DETECTED_MEMORY_CORRUPTION", L"A driver wrote outside its memory (found by Driver Verifier).", L"A faulty driver.", 0, BC_DRIVER },
    { 0xC2, L"BAD_POOL_CALLER", L"Kernel code made a wrong memory request.", L"A faulty driver.", 0, BC_DRIVER },
    { 0xC4, L"DRIVER_VERIFIER_DETECTED_VIOLATION", L"Driver Verifier caught a driver doing something wrong.", L"The driver Driver Verifier names; turn Verifier off when done (verifier /reset).", 0, BC_DRIVER },
    { 0xC5, L"DRIVER_CORRUPTED_EXPOOL", L"Kernel memory was damaged, found at a high IRQL.", L"A faulty driver.", 0, BC_DRIVER },
    { 0xC7, L"TIMER_OR_DPC_INVALID", L"A kernel timer or DPC was left in freed memory.", L"A faulty driver.", 0, BC_DRIVER },
    { 0xCE, L"DRIVER_UNLOADED_WITHOUT_CANCELLING_PENDING_OPERATIONS", L"A driver was unloaded with work still pending.", L"A faulty driver.", 0, BC_DRIVER },
    { 0xD1, L"DRIVER_IRQL_NOT_LESS_OR_EQUAL", L"A driver touched memory it may not touch at that moment.", L"A faulty driver, very often network, storage or antivirus drivers.", 4, BC_DRIVER },
    { 0xD5, L"DRIVER_PAGE_FAULT_IN_FREED_SPECIAL_POOL", L"A driver used memory it had freed.", L"A faulty driver.", 3, BC_DRIVER },
    { 0xD6, L"DRIVER_PAGE_FAULT_BEYOND_END_OF_ALLOCATION", L"A driver read past the end of its memory.", L"A faulty driver.", 3, BC_DRIVER },
    { 0xE2, L"MANUALLY_INITIATED_CRASH", L"Someone made the computer stop on purpose (keyboard or debugger).", L"Not a fault.", 0, BC_MANUAL },
    { 0xEA, L"THREAD_STUCK_IN_DEVICE_DRIVER", L"A thread stayed in a device driver (usually graphics) too long.", L"The graphics driver or graphics card (heat, power).", 0, BC_GRAPHICS },
    { 0xEF, L"CRITICAL_PROCESS_DIED", L"A process Windows cannot run without stopped.", L"Damaged system files (run sfc /scannow and DISM), the disk, malware or a driver.", 0, BC_SYSTEM },
    { 0xF4, L"CRITICAL_OBJECT_TERMINATION", L"A process or thread Windows cannot run without ended.", L"Often the disk (it could not be read), or damaged system files.", 0, BC_DISK },
    { 0xF7, L"DRIVER_OVERRAN_STACK_BUFFER", L"A driver overran a buffer on its stack.", L"A faulty driver.", 0, BC_DRIVER },
    { 0xFC, L"ATTEMPTED_EXECUTE_OF_NOEXECUTE_MEMORY", L"Code tried to run from memory that may not run code.", L"A faulty driver, or faulty memory.", 0, BC_DRIVER },
    { 0x101, L"CLOCK_WATCHDOG_TIMEOUT", L"A processor stopped responding.", L"Hardware: processor, overclocking, BIOS, heat or power supply.", 0, BC_HARDWARE },
    { 0x109, L"CRITICAL_STRUCTURE_CORRUPTION", L"Kernel code or data was modified (found by PatchGuard).", L"A driver that patches the kernel, or faulty memory.", 0, BC_DRIVER },
    { 0x116, L"VIDEO_TDR_FAILURE", L"The graphics driver stopped responding and could not be restarted.", L"The graphics driver, or the graphics card (heat, power, overclocking).", 0, BC_GRAPHICS },
    { 0x117, L"VIDEO_TDR_TIMEOUT_DETECTED", L"The graphics driver stopped responding and was restarted.", L"The graphics driver, or the graphics card.", 0, BC_GRAPHICS },
    { 0x119, L"VIDEO_SCHEDULER_INTERNAL_ERROR", L"The graphics scheduler met a fatal error.", L"The graphics driver.", 0, BC_GRAPHICS },
    { 0x124, L"WHEA_UNCORRECTABLE_ERROR", L"The hardware reported an error it could not correct.", L"Hardware: processor, memory, overclocking, heat, power supply; sometimes the BIOS.", 0, BC_HARDWARE },
    { 0x127, L"PAGE_NOT_ZERO", L"A page of memory that should be empty was not.", L"Faulty memory (RAM).", 0, BC_HARDWARE },
    { 0x12B, L"FAULTY_HARDWARE_CORRUPTED_PAGE", L"Memory was damaged by the hardware.", L"Faulty memory (RAM).", 0, BC_HARDWARE },
    { 0x133, L"DPC_WATCHDOG_VIOLATION", L"A driver kept a processor busy too long at a high priority.", L"A driver, often storage (SSD firmware, SATA/NVMe drivers) or network; update them.", 0, BC_DRIVER },
    { 0x139, L"KERNEL_SECURITY_CHECK_FAILURE", L"The kernel found one of its structures damaged.", L"A faulty driver, or faulty memory.", 0, BC_DRIVER },
    { 0x13A, L"KERNEL_MODE_HEAP_CORRUPTION", L"The kernel's memory heap was damaged.", L"A faulty driver.", 0, BC_DRIVER },
    { 0x141, L"VIDEO_ENGINE_TIMEOUT_DETECTED", L"A graphics engine stopped responding and was restarted.", L"The graphics driver, or the graphics card.", 0, BC_GRAPHICS },
    { 0x144, L"BUGCODE_USB3_DRIVER", L"The USB 3 driver met a fatal error.", L"A USB device, hub or the USB controller driver.", 0, BC_DRIVER },
    { 0x154, L"UNEXPECTED_STORE_EXCEPTION", L"The memory compression store met an error.", L"Usually the disk (or its driver); sometimes memory.", 0, BC_DISK },
    { 0x15F, L"CONNECTED_STANDBY_WATCHDOG_TIMEOUT_LIVEDUMP", L"A device did not enter or leave standby in time.", L"A driver's power handling.", 0, BC_DRIVER },
    { 0x1C8, L"MANUALLY_INITIATED_POWER_BUTTON_HOLD", L"The power button was held down.", L"Someone held the power button (often because the computer did not respond).", 0, BC_MANUAL },
    { 0xC000021A, L"STATUS_SYSTEM_PROCESS_TERMINATED", L"A process Windows cannot run without stopped.", L"Damaged system files, a failed update, or a driver.", 0, BC_SYSTEM },
    { 0xDEADDEAD, L"MANUALLY_INITIATED_CRASH1", L"Someone made the computer stop on purpose.", L"Not a fault.", 0, BC_MANUAL },
};

// What the four parameters of common stop codes mean (Microsoft's Bug Check Code Reference, summarized).
typedef struct Exc { uint32_t code; const wchar_t *name, *meaning; } Exc;
static const Exc *exception(uint32_t code);
typedef struct { uint32_t code; const wchar_t *p[4]; } BugCheckParams;
static const BugCheckParams Params[] = {
    { 0x0A, { L"memory referenced", L"IRQL at the time", L"0 read, 1 write, 8 execute", L"address of the instruction" } },
    { 0xD1, { L"memory referenced", L"IRQL at the time", L"0 read, 1 write, 2 execute, 8 execute", L"address of the instruction (in the driver)" } },
    { 0x1E, { L"exception code", L"address of the exception", L"exception parameter 0", L"exception parameter 1" } },
    { 0x3B, { L"exception code", L"address of the instruction", L"address of the context record", L"0" } },
    { 0x7E, { L"exception code", L"address of the exception", L"exception record", L"context record" } },
    { 0x8E, { L"exception code", L"address of the exception", L"trap frame", L"reserved" } },
    { 0x50, { L"memory referenced", L"type of access (0 read, 1 write, 2 execute)", L"address of the instruction", L"reserved" } },
    { 0x1A, { L"subtype of memory management error", L"", L"", L"" } },
    { 0x9F, { L"subtype (3: a device object held a power request too long, 4: a power transition timed out)", L"device object (or time-out)", L"", L"the IRP that was held" } },
    { 0xEF, { L"the process object that died", L"0: a process, 1: a thread", L"", L"" } },
    { 0x116, { L"video context", L"address of the function that failed (in the graphics driver)", L"error code", L"reason" } },
    { 0x124, { L"error source (0: machine check, 1: corrected machine check, 3: NMI, 4: PCI Express, 6: generic)", L"address of the WHEA error record", L"", L"" } },
    { 0x133, { L"0: one DPC ran too long, 1: DPCs ran too long together", L"time count", L"time allotted", L"" } },
    { 0x139, { L"type of corruption (3: a list entry was damaged)", L"trap frame", L"exception record", L"reserved" } },
    { 0x7A, { L"lock type or page table entry", L"error status", L"", L"address in the paging file" } },
    { 0xC2, { L"type of the bad pool request", L"", L"", L"" } },
};

// The parameters explained, one per line ("" when the code is not in the table).
static void explain_params(uint32_t code, const uint64_t p[4], wchar_t *out, int cap)
{
    out[0] = 0;
    for (size_t i = 0; i < sizeof(Params) / sizeof(*Params); i++)
    {
        if (Params[i].code != code) continue;
        for (int k = 0; k < 4; k++)
        {
            size_t len = wcslen(out);
            if (!Params[i].p[k][0]) { swprintf(out + len, cap - len, L"%d: 0x%llX\r\n", k + 1, (unsigned long long)p[k]); continue; }
            const Exc *e = NULL;
            if (!wcsncmp(Params[i].p[k], L"exception code", 14)) e = exception((uint32_t)p[k]);
            swprintf(out + len, cap - len, L"%d: 0x%llX  %ls%ls%ls%ls\r\n", k + 1, (unsigned long long)p[k], Params[i].p[k], e ? L" (" : L"", e ? e->name : L"", e ? L")" : L"");
        }
        return;
    }
}

const wchar_t *crash_bugcheck_name(uint32_t code)
{
    for (size_t i = 0; i < sizeof(BugChecks) / sizeof(*BugChecks); i++) if (BugChecks[i].code == code) return BugChecks[i].name;
    return NULL;
}

// The glossary's text for a bug check: what it means, its usual cause, its parameters ("" parts when not known).
void crash_bugcheck_text(uint32_t code, WBuf *b)
{
    for (size_t i = 0; i < sizeof(BugChecks) / sizeof(*BugChecks); i++)
    {
        if (BugChecks[i].code != code) continue;
        wb_add(b, BugChecks[i].meaning); wb_add(b, L"\r\n\r\nUsual cause: "); wb_add(b, BugChecks[i].cause); wb_add(b, L"\r\n");
        break;
    }
    for (size_t i = 0; i < sizeof(Params) / sizeof(*Params); i++)
    {
        if (Params[i].code != code) continue;
        wb_add(b, L"\r\nParameters:\r\n");
        for (int k = 0; k < 4; k++)
        {
            wchar_t t[300]; swprintf(t, 300, L"%d: %ls\r\n", k + 1, Params[i].p[k][0] ? Params[i].p[k] : L"(see Microsoft's reference)");
            wb_add(b, t);
        }
    }
}

const wchar_t *crash_exception_name(uint32_t code)
{
    const Exc *e = exception(code);
    return e ? e->meaning : NULL;
}

static const BugCheck *bugcheck(uint32_t code)
{
    for (size_t i = 0; i < sizeof(BugChecks) / sizeof(*BugChecks); i++) if (BugChecks[i].code == code) return &BugChecks[i];
    return NULL;
}

static const Exc Exceptions[] = {
    { 0xC0000005, L"access violation", L"the program read or wrote memory that is not its own" },
    { 0xC0000006, L"in-page error", L"a page of the program could not be read (disk or network drive)" },
    { 0xC000001D, L"illegal instruction", L"the processor met an instruction it cannot run" },
    { 0xC0000094, L"integer divide by zero", L"the program divided by zero" },
    { 0xC0000096, L"privileged instruction", L"the program ran an instruction only Windows may run" },
    { 0xC00000FD, L"stack overflow", L"the program used up its stack, usually endless recursion" },
    { 0xC0000142, L"DLL initialization failed", L"a DLL could not start, often when Windows is shutting down" },
    { 0xC0000194, L"possible deadlock", L"the program waited too long for a lock" },
    { 0xC0000374, L"heap corruption", L"the program damaged its memory heap; the module named is where it was found, rarely its cause" },
    { 0xC0000409, L"fail fast (stack buffer overrun)", L"the program stopped itself on purpose after finding a problem" },
    { 0xC0000417, L"invalid C runtime parameter", L"the program passed a wrong value to the C runtime" },
    { 0xC000041D, L"unhandled exception in a callback", L"an error inside a window or system callback" },
    { 0xC0000420, L"assertion failure", L"an internal check of the program failed" },
    { 0xC06D007E, L"module not found", L"a DLL the program needs is missing" },
    { 0xE0434352, L".NET exception", L"a .NET program met an error it did not handle (see .NET Runtime events)" },
    { 0xE06D7363, L"C++ exception", L"a C++ program met an error it did not handle" },
    { 0x80000003, L"breakpoint", L"the program stopped at a breakpoint or a failed assertion" },
};

static const Exc *exception(uint32_t code)
{
    for (size_t i = 0; i < sizeof(Exceptions) / sizeof(*Exceptions); i++) if (Exceptions[i].code == code) return &Exceptions[i];
    return NULL;
}

// Modules that are where a crash ends rather than where it starts: naming them would say nothing.
static bool core_module(const wchar_t *m)
{
    static const wchar_t *const Core[] = { L"ntoskrnl.exe", L"ntkrnlmp.exe", L"ntkrnlpa.exe", L"ntkrpamp.exe", L"ntkrla57.exe", L"nt", L"hal.dll",
        L"ntdll.dll", L"kernelbase.dll", L"kernel32.dll", L"ucrtbase.dll", L"msvcrt.dll", L"vcruntime140.dll", L"vcruntime140_1.dll", L"msvcp140.dll",
        L"combase.dll", L"rpcrt4.dll", L"user32.dll", L"win32u.dll", L"gdi32.dll", L"gdi32full.dll", L"clr.dll", L"coreclr.dll", L"clrjit.dll",
        L"mscorwks.dll", L"unknown", L"" };
    for (size_t i = 0; i < sizeof(Core) / sizeof(*Core); i++) if (!_wcsicmp(m, Core[i])) return true;
    return false;
}

// ------------------------------------------------------------------ incidents

enum { IN_BSOD, IN_STOP, IN_GPU, IN_HW, IN_DISK, IN_APP, IN_HANG, IN_DUMPFAIL, IN_OTHER };

typedef struct {
    int kind;
    int64_t time;
    uint32_t code; uint64_t p[4]; bool has_p;
    wchar_t app[96], module[96], module_path[MAX_PATH], app_path[MAX_PATH], detail[160];
    wchar_t module_version[48];   // the module's version when it crashed (the event's or the dump's), not the file's now
    uint32_t pid;                 // the crashed process (event 1000's, the dump's): matches a dump to its own event
    wchar_t source[96];       // where it was seen
    bool power_button, merged, from_dump;
    int addr_hit;             // the culprit came from a parameter that is an address (1) or the stack (0)
    wchar_t dump[80];         // the dump's file name
    wchar_t *stack, *drivers; // from the dump: the stack, the drivers not made by Microsoft (heap; moved to the finding)
} Incident;

typedef struct { Incident *v; int n, cap; } Incidents;

static Incident *add_incident(Incidents *l, int kind, int64_t time, const wchar_t *source)
{
    if (l->n == l->cap) { l->cap = l->cap ? l->cap * 2 : 64; l->v = xrealloc(l->v, (size_t)l->cap * sizeof(Incident)); }
    Incident *in = &l->v[l->n++];
    memset(in, 0, sizeof(*in));
    in->kind = kind; in->time = time;
    wcsncpy_s(in->source, 96, source, _TRUNCATE);
    return in;
}

static void copy(wchar_t *dst, int cap, const wchar_t *src, int n)
{
    if (n < 0) n = (int)wcslen(src);
    if (n >= cap) n = cap - 1;
    wmemcpy(dst, src, (size_t)n); dst[n] = 0;
}

// The file name of a path.
static const wchar_t *file_part(const wchar_t *p)
{
    const wchar_t *a = wcsrchr(p, '\\'), *b = wcsrchr(p, '/');
    if (b > a) a = b;
    return a ? a + 1 : p;
}

// The k-th value of an event's data ("a | b | c").
static bool data_value(const wchar_t *d, int k, wchar_t *out, int cap)
{
    out[0] = 0;
    for (int i = 0; d && *d; i++)
    {
        const wchar_t *e = wcsstr(d, L" | ");
        int n = e ? (int)(e - d) : (int)wcslen(d);
        if (i == k) { copy(out, cap, d, n); return true; }
        if (!e) break;
        d = e + 3;
    }
    return false;
}

static uint64_t number(const wchar_t *s) { while (*s == ' ') s++; return wcstoull(s, NULL, (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) ? 16 : 10); }
static uint64_t hex(const wchar_t *s) { while (*s == ' ') s++; return wcstoull(s, NULL, 16); }

// "0x0000003b (0x00000000c0000005, 0xfffff80374d3a057, 0xffffdd015963e780, 0x0000000000000000)"
static bool parse_bugcheck_text(const wchar_t *s, uint32_t *code, uint64_t p[4])
{
    const wchar_t *x = wcsstr(s, L"0x");
    if (!x) return false;
    *code = (uint32_t)wcstoull(x, NULL, 16);
    const wchar_t *o = wcschr(x, '(');
    for (int i = 0; i < 4; i++) p[i] = 0;
    if (!o) return true;
    o++;
    for (int i = 0; i < 4 && o; i++) { p[i] = wcstoull(o, NULL, 16); o = wcschr(o, ','); if (o) o++; }
    return true;
}

// The value of <Data Name='name'> in an event's XML.
static bool xml_value(const wchar_t *xml, const wchar_t *name, wchar_t *out, int cap)
{
    out[0] = 0;
    wchar_t a[80], b[80];
    swprintf(a, 80, L"Name='%ls'>", name); swprintf(b, 80, L"Name=\"%ls\">", name);
    const wchar_t *p = wcsstr(xml, a);
    if (!p) { p = wcsstr(xml, b); if (!p) return false; p += wcslen(b); } else p += wcslen(a);
    const wchar_t *e = wcschr(p, '<');
    copy(out, cap, p, e ? (int)(e - p) : (int)wcslen(p));
    return true;
}

// A line of a message that starts with the prefix ("Component: Memory").
static bool message_line(const wchar_t *m, const wchar_t *prefix, wchar_t *out, int cap)
{
    out[0] = 0;
    const wchar_t *p = wcsstr(m, prefix);
    if (!p) return false;
    p += wcslen(prefix);
    while (*p == ' ') p++;
    int n = 0; while (p[n] && p[n] != '\r' && p[n] != '\n') n++;
    while (n && p[n - 1] == ' ') n--;
    copy(out, cap, p, n);
    return n > 0;
}

static bool is(const wchar_t *a, const wchar_t *b) { return !_wcsicmp(a, b); }

// The events of the index.
static void from_events(Store *s, SRWLOCK *lock, Incidents *l, int64_t *oldest)
{
    AcquireSRWLockShared(lock);
    *oldest = 0;
    // the providers' string ids, once
    for (int e = 0; e < s->n; e++)
    {
        if (s->dead && s->dead[e]) continue;
        if (!*oldest || s->time[e] < *oldest) *oldest = s->time[e];
        const wchar_t *prov = store_str(s, s->provider[e]);
        int id = s->id[e];
        const wchar_t *data = store_str(s, s->data[e]), *msg = store_str(s, s->message[e]);
        wchar_t v[300];
        int64_t t = s->time[e];
        if (id == 41 && is(prov, L"Microsoft-Windows-Kernel-Power"))
        {
            data_value(data, 0, v, 300);
            uint32_t code = (uint32_t)number(v);
            Incident *in = add_incident(l, code ? IN_BSOD : IN_STOP, t, L"Kernel-Power 41");
            in->code = code;
            if (code) { for (int i = 0; i < 4; i++) { data_value(data, 1 + i, v, 300); in->p[i] = number(v); } in->has_p = true; }
            // the power button: the named values (the event is read again: the data's positions vary by version)
            wchar_t *xml = evt_xml(store_str(s, s->ch[s->channel[e]].name), s->record[e]);
            if (xml)
            {
                if (xml_value(xml, L"PowerButtonTimestamp", v, 300) && number(v)) in->power_button = true;
                if (xml_value(xml, L"LongPowerButtonPressDetected", v, 300) && is(v, L"true")) in->power_button = true;
                xfree(xml);
            }
        }
        else if (id == 1001 && (is(prov, L"Microsoft-Windows-WER-SystemErrorReporting") || is(prov, L"BugCheck")))
        {
            data_value(data, 0, v, 300);
            Incident *in = add_incident(l, IN_BSOD, t, L"BugCheck 1001");
            in->has_p = parse_bugcheck_text(v, &in->code, in->p);
            if (data_value(data, 1, v, 300) && v[0]) swprintf(in->detail, 160, L"dump: %ls", file_part(v));
        }
        else if (id == 1001 && is(prov, L"Windows Error Reporting"))
        {
            wchar_t ev[64]; data_value(data, 2, ev, 64);
            if (is(ev, L"BlueScreen") || is(ev, L"LiveKernelEvent"))
            {
                bool live = is(ev, L"LiveKernelEvent");
                Incident *in = add_incident(l, live ? IN_GPU : IN_BSOD, t, live ? L"WER LiveKernelEvent" : L"WER BlueScreen");
                data_value(data, 5, v, 300); in->code = (uint32_t)hex(v);
                for (int i = 0; i < 4; i++) { data_value(data, 6 + i, v, 300); in->p[i] = hex(v); }
                in->has_p = !live;
                if (live && in->code != 0x141 && in->code != 0x117 && in->code != 0x116 && in->code != 0x119) in->kind = IN_OTHER;   // other live dumps (USB, network...): not crashes
            }
        }
        else if (id == 6008 && is(prov, L"EventLog"))
            add_incident(l, IN_STOP, t, L"EventLog 6008");
        else if (id == 4101 && is(prov, L"Display"))
        {
            Incident *in = add_incident(l, IN_GPU, t, L"Display 4101");
            data_value(data, 0, v, 300); swprintf(in->module, 96, L"%ls", v);
            in->code = 0x117;
        }
        else if (is(prov, L"Microsoft-Windows-WHEA-Logger"))
        {
            Incident *in = add_incident(l, IN_HW, t, L"WHEA-Logger");
            in->code = (uint32_t)id;
            if (!message_line(msg, L"Component:", in->detail, 160)) message_line(msg, L"Error Source:", in->detail, 160);
            in->has_p = s->level[e] == 1 || s->level[e] == 2;   // has_p here: a fatal (uncorrected) error
        }
        else if ((is(prov, L"disk") && (id == 7 || id == 11 || id == 51 || id == 153)) || (id == 55 && (is(prov, L"Ntfs") || is(prov, L"Microsoft-Windows-Ntfs"))))
        {
            Incident *in = add_incident(l, IN_DISK, t, is(prov, L"disk") ? L"disk" : L"Ntfs");
            in->code = (uint32_t)id;
        }
        else if ((id == 161 || id == 46 || id == 49) && is(prov, L"volmgr"))
        {
            Incident *in = add_incident(l, IN_DUMPFAIL, t, L"volmgr");
            in->code = (uint32_t)id;
        }
        else if (id == 1000 && is(prov, L"Application Error"))
        {
            Incident *in = add_incident(l, IN_APP, t, L"Application Error 1000");
            data_value(data, 0, in->app, 96);
            data_value(data, 3, in->module, 96);
            data_value(data, 4, in->module_version, 48);
            data_value(data, 6, v, 300); in->code = (uint32_t)hex(v);
            data_value(data, 10, in->app_path, MAX_PATH);
            data_value(data, 8, v, 300); in->pid = (uint32_t)hex(v);
            data_value(data, 11, in->module_path, MAX_PATH);
        }
        else if (id == 1026 && is(prov, L".NET Runtime"))
        {
            Incident *in = add_incident(l, IN_APP, t, L".NET Runtime 1026");
            message_line(msg, L"Application:", in->app, 96);
            message_line(msg, L"Exception Info:", in->detail, 160);
            wchar_t *colon = wcschr(in->detail, ':'); if (colon) *colon = 0;   // the type, not its message
            in->code = 0xE0434352;
            swprintf(in->module, 96, L"%ls", L".NET");
        }
        else if (id == 1002 && is(prov, L"Application Hang"))
        {
            Incident *in = add_incident(l, IN_HANG, t, L"Application Hang 1002");
            data_value(data, 0, in->app, 96);
            data_value(data, 1, in->detail, 160);
        }
    }
    ReleaseSRWLockShared(lock);
}

// ------------------------------------------------------------------ Windows Error Reporting's report files

static wchar_t *read_utf16(const wchar_t *path)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size; GetFileSizeEx(f, &size);
    if (size.QuadPart > 4 << 20 || size.QuadPart < 2) { CloseHandle(f); return NULL; }
    wchar_t *b = xmalloc((size_t)size.QuadPart + 2);
    DWORD r = 0; ReadFile(f, b, (DWORD)size.QuadPart, &r, NULL); CloseHandle(f);
    b[r / 2] = 0;
    if (b[0] != 0xFEFF) { xfree(b); return NULL; }   // Report.wer is UTF-16 with a BOM
    return b;
}

static bool wer_value(const wchar_t *text, const wchar_t *key, wchar_t *out, int cap)
{
    out[0] = 0;
    size_t kl = wcslen(key);
    for (const wchar_t *p = text; p && *p; )
    {
        if (!wcsncmp(p, key, kl) && p[kl] == '=')
        {
            p += kl + 1;
            int n = 0; while (p[n] && p[n] != '\r' && p[n] != '\n') n++;
            copy(out, cap, p, n);
            return true;
        }
        p = wcschr(p, '\n'); if (p) p++;
    }
    return false;
}

static void from_wer_folder(const wchar_t *root, Incidents *l)
{
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\*", root);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\%ls\\Report.wer", root, fd.cFileName);
        wchar_t *t = read_utf16(f);
        if (!t) continue;
        wchar_t type[64], v[300];
        wer_value(t, L"EventType", type, 64);
        wer_value(t, L"EventTime", v, 300);
        int64_t when = (int64_t)number(v);
        if (is(type, L"BlueScreen"))
        {
            Incident *in = add_incident(l, IN_BSOD, when, L"WER report");
            wer_value(t, L"Sig[0].Value", v, 300); in->code = (uint32_t)hex(v);
            for (int i = 0; i < 4; i++) { wchar_t k[32]; swprintf(k, 32, L"Sig[%d].Value", i + 1); wer_value(t, k, v, 300); in->p[i] = hex(v); }
            in->has_p = true;
        }
        else if (is(type, L"APPCRASH") || is(type, L"BEX") || is(type, L"BEX64"))
        {
            Incident *in = add_incident(l, IN_APP, when, L"WER report");
            wer_value(t, L"Sig[0].Value", in->app, 96);
            wer_value(t, L"Sig[3].Value", in->module, 96);
            wer_value(t, L"Sig[6].Value", v, 300); in->code = (uint32_t)hex(v);
            if (is(type, L"BEX") || is(type, L"BEX64")) { wer_value(t, L"Sig[7].Value", v, 300);   // BEX: Sig[6] is the offset, Sig[7] the code
                                                      in->code = (uint32_t)hex(v); if (!in->code) in->code = 0xC0000409; }
        }
        xfree(t);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// ------------------------------------------------------------------ crash dumps

// The kernel dump header (DUMP_HEADER64, 0x2000 bytes): signature "PAGEDU64", the stop code at 0x38, its four
// parameters at 0x40, the dump type at 0xF98 and the time of the crash at 0xFA8. 32-bit dumps ("PAGEDUMP"): the code
// at 0x28 and its four 32-bit parameters at 0x2C.
bool crash_dump_header(const uint8_t *h, size_t n, CrashDumpInfo *d)
{
    memset(d, 0, sizeof(*d));
    if (n >= 0x1000 && !memcmp(h, "PAGEDU64", 8))
    {
        d->kernel = true; d->bits = 64;
        memcpy(&d->code, h + 0x38, 4);
        memcpy(d->p, h + 0x40, 32);
        memcpy(&d->build, h + 0x0C, 4);
        memcpy(&d->dump_type, h + 0xF98, 4);
        memcpy(&d->time, h + 0xFA8, 8);
        return d->build != 0;   // a real dump names the Windows build: "PAGEDU64" and zeros is not one
    }
    if (n >= 0x1000 && !memcmp(h, "PAGEDUMP", 8))
    {
        d->kernel = true; d->bits = 32;
        memcpy(&d->code, h + 0x28, 4);
        for (int i = 0; i < 4; i++) { uint32_t v; memcpy(&v, h + 0x2C + 4 * i, 4); d->p[i] = v; }
        memcpy(&d->build, h + 0x0C, 4);
        return d->build != 0;
    }
    // a minidump (MINIDUMP_HEADER, 32 bytes): "MDMP", the version's low word 0xA793, then its streams and where their
    // list is: a file that only starts with "MDMP" is not one
    if (n >= 32 && !memcmp(h, "MDMP", 4))
    {
        uint32_t ver, streams, rva;
        memcpy(&ver, h + 4, 4); memcpy(&streams, h + 8, 4); memcpy(&rva, h + 12, 4);
        if ((ver & 0xFFFF) != 0xA793 || streams == 0 || streams > 4096 || rva < 32) return false;
        uint32_t stamp; memcpy(&stamp, h + 20, 4);   // when the dump was written: a copy keeps it (not the copy's file time)
        d->kernel = false; d->time = stamp ? unix_to_filetime(stamp) : 0; return true;
    }
    return false;
}

typedef HRESULT (STDAPICALLTYPE *DebugCreateFn)(REFIID, PVOID *);

typedef struct { IDebugClient4 *client; IDebugControl4 *control; IDebugSymbols3 *symbols; } Engine;

// Debugging Tools for Windows (part of the Windows SDK): its engine can fetch symbols (symsrv.dll); Windows' own cannot.
static bool kit_dir(wchar_t *dir, int cap)
{
    wchar_t pf[MAX_PATH];
    if (!GetEnvironmentVariableW(L"ProgramFiles(x86)", pf, MAX_PATH)) return false;
    swprintf(dir, cap, L"%ls\\Windows Kits\\10\\Debuggers\\x64", pf);
    wchar_t a[MAX_PATH], b[MAX_PATH];
    swprintf(a, MAX_PATH, L"%ls\\dbgeng.dll", dir); swprintf(b, MAX_PATH, L"%ls\\symsrv.dll", dir);
    return GetFileAttributesW(a) != INVALID_FILE_ATTRIBUTES && GetFileAttributesW(b) != INVALID_FILE_ATTRIBUTES;
}

bool crash_symbols_available(void) { wchar_t d[MAX_PATH]; return kit_dir(d, MAX_PATH); }

static bool engine_open(Engine *g, const wchar_t *path, bool symbols, wchar_t *err, int errcap)
{
    memset(g, 0, sizeof(*g));
    static DebugCreateFn create_sys, create_kit;
    wchar_t kit[MAX_PATH];
    if (symbols && !kit_dir(kit, MAX_PATH)) symbols = false;
    DebugCreateFn *slot = symbols ? &create_kit : &create_sys;
    if (!*slot)
    {
        HMODULE m;
        if (symbols)
        {
            wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\dbgeng.dll", kit);
            m = LoadLibraryExW(f, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);   // its dbghelp and symsrv beside it
        }
        else m = LoadLibraryExW(L"dbgeng.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (m) *slot = (DebugCreateFn)(void *)GetProcAddress(m, "DebugCreate");
        if (!*slot) { swprintf(err, errcap, L"The debugger engine (dbgeng.dll) could not be loaded."); return false; }
    }
    DebugCreateFn create = *slot;
    if (FAILED(create(&IID_IDebugClient4, (void **)&g->client))) { swprintf(err, errcap, L"The debugger engine did not start."); return false; }
    g->client->lpVtbl->QueryInterface(g->client, &IID_IDebugControl4, (void **)&g->control);
    g->client->lpVtbl->QueryInterface(g->client, &IID_IDebugSymbols3, (void **)&g->symbols);
    if (!g->control || !g->symbols) { swprintf(err, errcap, L"The debugger engine is too old."); return false; }
    // no symbols, and so no symbol server, unless asked: then Microsoft's public symbol server (the module names and
    // their ids are sent to it), cached in the data folder. The images (for unwinding) from Windows' folders.
    if (symbols)
    {
        wchar_t sp[2 * MAX_PATH];
        swprintf(sp, 2 * MAX_PATH, L"srv*%ls\\symbols*https://msdl.microsoft.com/download/symbols", data_dir());
        g->symbols->lpVtbl->SetSymbolPathWide(g->symbols, sp);
    }
    else g->symbols->lpVtbl->SetSymbolPathWide(g->symbols, L"");
    wchar_t sys[MAX_PATH], img[3 * MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    swprintf(img, 3 * MAX_PATH, L"%ls\\drivers;%ls", sys, sys);
    g->symbols->lpVtbl->SetImagePathWide(g->symbols, img);
    HRESULT hr = g->client->lpVtbl->OpenDumpFileWide(g->client, path, 0);
    if (SUCCEEDED(hr)) hr = g->control->lpVtbl->WaitForEvent(g->control, 0, 120000);
    if (FAILED(hr)) { swprintf(err, errcap, L"The dump could not be opened (0x%08lx).", (unsigned long)hr); return false; }
    return true;
}

static void engine_close(Engine *g)
{
    if (g->client) g->client->lpVtbl->EndSession(g->client, DEBUG_END_PASSIVE);
    if (g->symbols) g->symbols->lpVtbl->Release(g->symbols);
    if (g->control) g->control->lpVtbl->Release(g->control);
    if (g->client) g->client->lpVtbl->Release(g->client);
    memset(g, 0, sizeof(*g));
}

// The module an address is in: its file name, and its path where the engine knows one.
static bool module_at(Engine *g, uint64_t addr, wchar_t *name, int cap, wchar_t *path, int pcap)
{
    ULONG index; ULONG64 base;
    if (!addr || FAILED(g->symbols->lpVtbl->GetModuleByOffset(g->symbols, addr, 0, &index, &base))) return false;
    wchar_t img[MAX_PATH] = L"";
    g->symbols->lpVtbl->GetModuleNameStringWide(g->symbols, DEBUG_MODNAME_IMAGE, index, 0, img, MAX_PATH, NULL);
    if (!img[0]) g->symbols->lpVtbl->GetModuleNameStringWide(g->symbols, DEBUG_MODNAME_MODULE, index, 0, img, MAX_PATH, NULL);
    copy(name, cap, file_part(img), -1);
    if (path) copy(path, pcap, img, -1);
    return name[0] != 0;
}

// The version of a module as the dump recorded it (the file on disk may have been updated since).
static void dump_module_version(Engine *g, const wchar_t *name, wchar_t *ver, int cap)
{
    ver[0] = 0;
    if (!name[0]) return;
    ULONG n = 0, un = 0;
    if (FAILED(g->symbols->lpVtbl->GetNumberModules(g->symbols, &n, &un))) return;
    for (ULONG i = 0; i < n; i++)
    {
        wchar_t img[MAX_PATH] = L"";
        g->symbols->lpVtbl->GetModuleNameStringWide(g->symbols, DEBUG_MODNAME_IMAGE, i, 0, img, MAX_PATH, NULL);
        if (!img[0]) g->symbols->lpVtbl->GetModuleNameStringWide(g->symbols, DEBUG_MODNAME_MODULE, i, 0, img, MAX_PATH, NULL);
        if (_wcsicmp(file_part(img), name)) continue;
        ULONG64 base; VS_FIXEDFILEINFO fi;
        if (SUCCEEDED(g->symbols->lpVtbl->GetModuleByIndex(g->symbols, i, &base)) &&
            SUCCEEDED(g->symbols->lpVtbl->GetModuleVersionInformationWide(g->symbols, i, base, L"\\", &fi, sizeof(fi), NULL)) && fi.dwSignature == 0xFEEF04BD)
            swprintf(ver, cap, L"%u.%u.%u.%u", HIWORD(fi.dwFileVersionMS), LOWORD(fi.dwFileVersionMS), HIWORD(fi.dwFileVersionLS), LOWORD(fi.dwFileVersionLS));
        return;
    }
}

static void append(wchar_t **s, const wchar_t *line)
{
    size_t a = *s ? wcslen(*s) : 0, b = wcslen(line);
    *s = xrealloc(*s, (a + b + 3) * sizeof(wchar_t));
    wmemcpy(*s + a, line, b); (*s)[a + b] = '\r'; (*s)[a + b + 1] = '\n'; (*s)[a + b + 2] = 0;
}

// The stack as text: "module!function+0x12" with symbols, "module+0x1234" without.
static wchar_t *stack_text(Engine *g, DEBUG_STACK_FRAME *f, ULONG n)
{
    wchar_t *t = NULL;
    for (ULONG i = 0; i < n && i < 40; i++)
    {
        wchar_t name[300] = L"", line[400]; ULONG64 disp = 0;
        // without symbols the name is the nearest exported function: past a few KB it says nothing, so the module and offset
        if (SUCCEEDED(g->symbols->lpVtbl->GetNameByOffsetWide(g->symbols, f[i].InstructionOffset, name, 300, NULL, &disp)) && name[0] && disp < 0x2000)
            swprintf(line, 400, L"%2lu  %ls+0x%llx", i, name, (unsigned long long)disp);
        else
        {
            ULONG idx; ULONG64 base; wchar_t m[96] = L"?";
            if (SUCCEEDED(g->symbols->lpVtbl->GetModuleByOffset(g->symbols, f[i].InstructionOffset, 0, &idx, &base)))
            { g->symbols->lpVtbl->GetModuleNameStringWide(g->symbols, DEBUG_MODNAME_MODULE, idx, 0, m, 96, NULL); }
            else base = 0;
            swprintf(line, 400, L"%2lu  %ls+0x%llx", i, m, (unsigned long long)(f[i].InstructionOffset - base));
        }
        append(&t, line);
    }
    return t;
}

static void file_company(const wchar_t *name, const wchar_t *path, wchar_t *company, int ccap, wchar_t *desc, int dcap, wchar_t *ver, int vcap);
static bool microsoft(const wchar_t *company);

// The drivers of a kernel dump not made by Microsoft: name, maker, version, build date.
static wchar_t *driver_text(Engine *g)
{
    ULONG n = 0, un = 0;
    if (FAILED(g->symbols->lpVtbl->GetNumberModules(g->symbols, &n, &un))) return NULL;
    wchar_t *t = NULL; int shown = 0;
    for (ULONG i = 0; i < n && shown < 80; i++)
    {
        wchar_t img[MAX_PATH] = L"";
        g->symbols->lpVtbl->GetModuleNameStringWide(g->symbols, DEBUG_MODNAME_IMAGE, i, 0, img, MAX_PATH, NULL);
        if (!img[0]) continue;
        const wchar_t *name = file_part(img);
        if (core_module(name)) continue;
        wchar_t co[96], de[128], ve[48];
        file_company(name, img, co, 96, de, 128, ve, 48);
        if (co[0] && microsoft(co)) continue;
        DEBUG_MODULE_PARAMETERS mp; ULONG64 base; wchar_t date[32] = L"";
        if (SUCCEEDED(g->symbols->lpVtbl->GetModuleByIndex(g->symbols, i, &base)) && SUCCEEDED(g->symbols->lpVtbl->GetModuleParameters(g->symbols, 1, &base, 0, &mp)) && mp.TimeDateStamp)
        {
            int64_t ft = unix_to_filetime((int64_t)mp.TimeDateStamp);
            evt_format_time(ft, date, 32); date[10] = 0;
        }
        wchar_t line[400];
        swprintf(line, 400, L"%-28ls %-30ls %-16ls %ls%ls%ls", name, co[0] ? co : L"(maker unknown)", ve, date[0] ? L"built " : L"", date, de[0] ? L"" : L"");
        append(&t, line);
        shown++;
    }
    return t;
}

// The first module on the stack that is not one of Windows' core ones (or the first one when they all are).
static void stack_culprit(Engine *g, DEBUG_STACK_FRAME *f, ULONG n, Incident *in)
{
    wchar_t first[96] = L"", first_path[MAX_PATH] = L"";
    for (ULONG i = 0; i < n; i++)
    {
        wchar_t m[96], p[MAX_PATH];
        if (!module_at(g, f[i].InstructionOffset, m, 96, p, MAX_PATH)) continue;
        if (!first[0]) { copy(first, 96, m, -1); copy(first_path, MAX_PATH, p, -1); }
        if (!core_module(m)) { copy(in->module, 96, m, -1); copy(in->module_path, MAX_PATH, p, -1); return; }
    }
    if (!in->module[0]) { copy(in->module, 96, first, -1); copy(in->module_path, MAX_PATH, first_path, -1); }
}

static void analyze_dump(const wchar_t *path, Incidents *l, wchar_t *notes, int ncap, bool symbols)
{
    uint8_t h[0x2000]; DWORD r = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    ReadFile(f, h, sizeof(h), &r, NULL);
    FILETIME wt; GetFileTime(f, NULL, NULL, &wt);
    CloseHandle(f);
    CrashDumpInfo d;
    if (!crash_dump_header(h, r, &d)) return;
    wchar_t label[96]; swprintf(label, 96, L"dump %ls", file_part(path));
    int64_t ft = (int64_t)wt.dwHighDateTime << 32 | wt.dwLowDateTime;
    Incident *in = add_incident(l, d.kernel ? IN_BSOD : IN_APP, d.time ? d.time : ft, label);
    in->from_dump = true;
    copy(in->dump, 80, file_part(path), -1);
    if (d.kernel)
    {
        in->code = d.code; memcpy(in->p, d.p, sizeof(d.p)); in->has_p = true;
        if (d.code == 0x117 || d.code == 0x141 || d.code == 0x116 || d.code == 0x119) in->kind = d.dump_type ? IN_GPU : IN_BSOD;
    }
    Engine g; wchar_t err[200];
    int idx = (int)(in - l->v);
    if (!engine_open(&g, path, symbols, err, 200))
    {
        size_t len = wcslen(notes);
        swprintf(notes + len, ncap - len, L"%ls: %ls\n", file_part(path), err);
        engine_close(&g);
        // a user dump the engine cannot open (cut short, damaged) holds nothing to report: no made-up crash from it
        // (a kernel dump's header alone still gives the stop code and its parameters)
        if (!d.kernel || !d.code) { xfree(l->v[idx].stack); xfree(l->v[idx].drivers); l->n--; }   // stop code 0: no stop error
        return;
    }
    in = &l->v[idx];
    DEBUG_STACK_FRAME frames[64]; ULONG nf = 0;
    if (d.kernel)
    {
        ULONG code; ULONG64 a[4];
        if (!in->code && SUCCEEDED(g.control->lpVtbl->ReadBugCheckData(g.control, &code, &a[0], &a[1], &a[2], &a[3])))
        { in->code = code; for (int i = 0; i < 4; i++) in->p[i] = a[i]; }
        // the parameter that is the address of the failing code, then any address among the parameters
        const BugCheck *b = bugcheck(in->code);
        for (int k = -1; k < 4 && !in->addr_hit; k++)
        {
            int i = k < 0 ? (b && b->addr_param ? b->addr_param - 1 : -1) : k;
            if (i < 0 || in->p[i] >> 47 != 0x1FFFF) continue;   // kernel addresses only
            wchar_t m[96], path2[MAX_PATH];
            if (module_at(&g, in->p[i], m, 96, path2, MAX_PATH) && !core_module(m)) { copy(in->module, 96, m, -1); copy(in->module_path, MAX_PATH, path2, -1); in->addr_hit = 1; }
        }
        if (SUCCEEDED(g.control->lpVtbl->GetStackTrace(g.control, 0, 0, 0, frames, 64, &nf)))
        {
            if (!in->addr_hit) stack_culprit(&g, frames, nf, in);
            in->stack = stack_text(&g, frames, nf);
        }
        in->drivers = driver_text(&g);
    }
    else
    {
        ULONG type = 0, pid, tid, used = 0, extra_used = 0;
        static __declspec(align(16)) uint8_t ctx[4096];
        DEBUG_LAST_EVENT_INFO_EXCEPTION ex; memset(&ex, 0, sizeof(ex));
        bool stored = SUCCEEDED(g.control->lpVtbl->GetStoredEventInformation(g.control, &type, &pid, &tid, ctx, sizeof(ctx), &used, &ex, sizeof(ex), &extra_used))
                      && type == DEBUG_EVENT_EXCEPTION;
        if (!stored)
        {
            char desc[8];
            if (FAILED(g.control->lpVtbl->GetLastEventInformation(g.control, &type, &pid, &tid, &ex, sizeof(ex), &extra_used, desc, sizeof(desc), NULL)) || type != DEBUG_EVENT_EXCEPTION)
                memset(&ex, 0, sizeof(ex));
        }
        in->code = ex.ExceptionRecord.ExceptionCode;
        // the program: the process's executable (else the first .exe among the modules)
        wchar_t img[MAX_PATH] = L"";
        IDebugSystemObjects4 *so = NULL;
        g.client->lpVtbl->QueryInterface(g.client, &IID_IDebugSystemObjects4, (void **)&so);
        if (so)
        {
            ULONG spid = 0;
            so->lpVtbl->GetCurrentProcessExecutableNameWide(so, img, MAX_PATH, NULL);
            if (SUCCEEDED(so->lpVtbl->GetCurrentProcessSystemId(so, &spid))) in->pid = spid;
            so->lpVtbl->Release(so);
        }
        ULONG nmod = 0, nunl = 0;
        if (!img[0] && SUCCEEDED(g.symbols->lpVtbl->GetNumberModules(g.symbols, &nmod, &nunl)))
            for (ULONG i = 0; i < nmod && !img[0]; i++)
            {
                wchar_t m[MAX_PATH] = L"";
                g.symbols->lpVtbl->GetModuleNameStringWide(g.symbols, DEBUG_MODNAME_IMAGE, i, 0, m, MAX_PATH, NULL);
                size_t ml = wcslen(m);
                if (ml > 4 && !_wcsicmp(m + ml - 4, L".exe")) copy(img, MAX_PATH, m, -1);
            }
        if (!img[0] || img[0] == '?')
        {   // cut short: the list of modules is gone (the program shows as ?NoImage?), so no crash can be told from it
            size_t len = wcslen(notes);
            swprintf(notes + len, ncap - len, L"%ls: the dump is cut short (its list of modules is missing).\n", file_part(path));
            engine_close(&g);
            xfree(l->v[idx].stack); xfree(l->v[idx].drivers); l->n--;
            return;
        }
        copy(in->app, 96, file_part(img), -1); copy(in->app_path, MAX_PATH, img, -1);
        if (!in->code) swprintf(in->detail, 160, L"no error recorded: the dump was taken while the program ran");
        else
        {
            module_at(&g, ex.ExceptionRecord.ExceptionAddress, in->module, 96, in->module_path, MAX_PATH);
            bool got = stored && SUCCEEDED(g.control->lpVtbl->GetContextStackTrace(g.control, ctx, used, frames, 64, NULL, 0, 0, &nf));
            if (got) in->stack = stack_text(&g, frames, nf);
            if (core_module(in->module) && got)
            {
                wchar_t fault[96]; copy(fault, 96, in->module, -1);
                in->module[0] = 0; stack_culprit(&g, frames, nf, in);
                if (!in->module[0] || core_module(in->module)) copy(in->module, 96, fault, -1);
                else swprintf(in->detail, 160, L"failed in %ls, called from %ls", fault, in->module);
            }
        }
    }
    dump_module_version(&g, in->module, in->module_version, 48);
    engine_close(&g);
}

static void dumps_in(const wchar_t *folder, const wchar_t *pattern, bool recurse, Incidents *l, int *found, wchar_t *notes, int ncap, bool *denied, bool symbols)
{
    wchar_t pat[MAX_PATH]; swprintf(pat, MAX_PATH, L"%ls\\%ls", folder, pattern);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { if (GetLastError() == ERROR_ACCESS_DENIED) *denied = true; }
    else
    {
        do
        {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            wchar_t f[MAX_PATH]; swprintf(f, MAX_PATH, L"%ls\\%ls", folder, fd.cFileName);
            int before = l->n; size_t said = wcslen(notes);
            analyze_dump(f, l, notes, ncap, symbols);
            if (l->n > before) (*found)++;   // a dump it could read: a text file named .dmp is none (as for one file)
            else if (wcslen(notes) == said && said + 80 < (size_t)ncap)
                swprintf(notes + said, ncap - said, L"%ls is not a crash dump this program can read.\n", fd.cFileName);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (!recurse) return;
    swprintf(pat, MAX_PATH, L"%ls\\*", folder);
    h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) { if (GetLastError() == ERROR_ACCESS_DENIED) *denied = true; return; }
    do
    {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        wchar_t sub[MAX_PATH]; swprintf(sub, MAX_PATH, L"%ls\\%ls", folder, fd.cFileName);
        dumps_in(sub, pattern, true, l, found, notes, ncap, denied, symbols);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// ------------------------------------------------------------------ who made a file

// The file found on disk is the one that crashed when its major.minor version is the crash's (or the crash's is
// unknown). comctl32 5.82 in System32 is not the 6.10 that crashed, and a program with a manifest is handed 6.10
// when it reads System32's: the window and qes crash described one module two ways.
static void keep_desc_if_same(wchar_t *desc, const wchar_t *file_ver, const wchar_t *crash_ver)
{
    if (!crash_ver[0] || !file_ver[0]) return;
    unsigned a1 = 0, a2 = 0, b1 = 0, b2 = 0;
    if (swscanf_s(file_ver, L"%u.%u", &a1, &a2) == 2 && swscanf_s(crash_ver, L"%u.%u", &b1, &b2) == 2 && (a1 != b1 || a2 != b2)) desc[0] = 0;
}

static void file_company(const wchar_t *name, const wchar_t *path, wchar_t *company, int ccap, wchar_t *desc, int dcap, wchar_t *ver, int vcap)
{
    company[0] = desc[0] = ver[0] = 0;
    wchar_t f[MAX_PATH] = L"", sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    const wchar_t *tries[4] = { path, NULL, NULL, NULL };
    wchar_t t1[MAX_PATH], t2[MAX_PATH], t3[MAX_PATH];
    swprintf(t1, MAX_PATH, L"%ls\\drivers\\%ls", sys, name); swprintf(t2, MAX_PATH, L"%ls\\%ls", sys, name);
    // \SystemRoot\System32\drivers\x.sys
    t3[0] = 0;
    if (path && !_wcsnicmp(path, L"\\SystemRoot\\", 12)) { wchar_t win[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH); swprintf(t3, MAX_PATH, L"%ls\\%ls", win, path + 12); }
    tries[1] = t3; tries[2] = t1; tries[3] = t2;
    for (int i = 0; i < 4; i++) if (tries[i] && tries[i][0] && GetFileAttributesW(tries[i]) != INVALID_FILE_ATTRIBUTES) { copy(f, MAX_PATH, tries[i], -1); break; }
    if (!f[0]) return;
    DWORD dummy, size = GetFileVersionInfoSizeW(f, &dummy);
    if (!size) return;
    void *buf = xmalloc(size);
    if (GetFileVersionInfoW(f, 0, size, buf))
    {
        struct { WORD lang, cp; } *tr; UINT n;
        wchar_t key[80]; wchar_t *v; UINT vl;
        if (VerQueryValueW(buf, L"\\VarFileInfo\\Translation", (void **)&tr, &n) && n >= 4)
        {
            swprintf(key, 80, L"\\StringFileInfo\\%04x%04x\\CompanyName", tr->lang, tr->cp);
            if (VerQueryValueW(buf, key, (void **)&v, &vl) && vl) copy(company, ccap, v, -1);
            swprintf(key, 80, L"\\StringFileInfo\\%04x%04x\\FileDescription", tr->lang, tr->cp);
            if (VerQueryValueW(buf, key, (void **)&v, &vl) && vl) copy(desc, dcap, v, -1);
            swprintf(key, 80, L"\\StringFileInfo\\%04x%04x\\FileVersion", tr->lang, tr->cp);
            if (VerQueryValueW(buf, key, (void **)&v, &vl) && vl) { copy(ver, vcap, v, -1); wchar_t *sp = wcschr(ver, ' '); if (sp) *sp = 0; }
        }
    }
    xfree(buf);
}

static bool microsoft(const wchar_t *company) { return wcsstr(company, L"Microsoft") != NULL; }

// ------------------------------------------------------------------ the findings

static int by_time(const void *a, const void *b)
{
    const Incident *x = a, *y = b;
    return x->time < y->time ? -1 : x->time > y->time;
}

static bool same_params(const Incident *a, const Incident *b)
{
    if (!a->has_p || !b->has_p) return false;
    for (int i = 0; i < 4; i++) if (a->p[i] != b->p[i]) return false;
    return true;
}

#define MINUTE (60LL * 10000000)

// Joins the reports of the same stop error (an event, a WER report, a dump): same code and parameters, or same code
// within minutes. The dump's culprit and time win.
static void merge_bsods(Incidents *l)
{
    for (int i = 0; i < l->n; i++)
    {
        Incident *a = &l->v[i];
        if (a->merged || a->kind != IN_BSOD) continue;
        for (int j = 0; j < l->n; j++)
        {
            Incident *b = &l->v[j];
            if (i == j || b->merged || b->kind != IN_BSOD || b->code != a->code) continue;
            int64_t dt = a->time > b->time ? a->time - b->time : b->time - a->time;
            bool same = same_params(a, b) || (dt < 15 * MINUTE && !(a->from_dump && b->from_dump));
            if (!same) continue;
            // keep the one with a dump (it knows the module), with the earlier time (the crash, not the restart)
            Incident *keep = b->from_dump && !a->from_dump ? b : a, *drop = keep == a ? b : a;
            if (drop->time < keep->time && !keep->from_dump) keep->time = drop->time;
            if (!keep->module[0] && drop->module[0]) { copy(keep->module, 96, drop->module, -1); copy(keep->module_path, MAX_PATH, drop->module_path, -1); copy(keep->module_version, 48, drop->module_version, -1); keep->addr_hit = drop->addr_hit; }
            if (!keep->detail[0]) copy(keep->detail, 160, drop->detail, -1);
            if (!keep->stack) { keep->stack = drop->stack; drop->stack = NULL; }
            if (!keep->drivers) { keep->drivers = drop->drivers; drop->drivers = NULL; }
            if (!keep->dump[0]) copy(keep->dump, 80, drop->dump, -1);
            if (!wcsstr(keep->source, drop->source) && wcslen(keep->source) + wcslen(drop->source) + 3 < 96) { wcscat_s(keep->source, 96, L", "); wcscat_s(keep->source, 96, drop->source); }
            drop->merged = true;
            if (drop == a) break;
        }
    }
    // an unexpected stop (6008, Kernel-Power 41 without a code) right after a stop error is the same event
    for (int i = 0; i < l->n; i++)
    {
        Incident *s = &l->v[i];
        if (s->merged || s->kind != IN_STOP) continue;
        for (int j = 0; j < l->n; j++)
        {
            Incident *b = &l->v[j];
            if (b->merged || b->kind != IN_BSOD) continue;
            int64_t dt = s->time - b->time;
            if (dt > -15 * MINUTE && dt < 15 * MINUTE) { s->merged = true; break; }
        }
    }
    // 6008 and Kernel-Power 41 (no code) of the same restart: one
    for (int i = 0; i < l->n; i++)
    {
        Incident *a = &l->v[i];
        if (a->merged || a->kind != IN_STOP) continue;
        for (int j = i + 1; j < l->n; j++)
        {
            Incident *b = &l->v[j];
            if (b->merged || b->kind != IN_STOP) continue;
            int64_t dt = b->time - a->time;
            if (dt > -5 * MINUTE && dt < 5 * MINUTE) { b->merged = true; a->power_button |= b->power_button; }
        }
    }
    // a program's crash seen as an event and in its dump: one, with the dump's module (it looked at the stack)
    for (int i = 0; i < l->n; i++)
    {
        Incident *d = &l->v[i];
        if (d->merged || d->kind != IN_APP || !d->from_dump) continue;
        // its own event: the same process when both know it, else the nearest in time (two crashes of one program
        // a minute apart each keep their own dump; the first match took the other's)
        int best = -1; int64_t best_dt = 5 * MINUTE;
        for (int j = 0; j < l->n; j++)
        {
            Incident *e = &l->v[j];
            if (i == j || e->merged || e->kind != IN_APP || e->from_dump) continue;
            int64_t dt = d->time > e->time ? d->time - e->time : e->time - d->time;
            if (dt >= 5 * MINUTE || !is(d->app, e->app) || (d->code && e->code && d->code != e->code)) continue;
            if (d->pid && e->pid && d->pid != e->pid) continue;
            if (d->pid && e->pid == d->pid) { best = j; break; }
            if (dt < best_dt) { best_dt = dt; best = j; }
        }
        for (int j = best; j >= 0; j = -1)
        {
            Incident *e = &l->v[j];
            if (d->module[0] && !core_module(d->module)) { copy(e->module, 96, d->module, -1); copy(e->module_path, MAX_PATH, d->module_path, -1); copy(e->module_version, 48, d->module_version, -1); }
            if (d->detail[0]) copy(e->detail, 160, d->detail, -1);
            e->from_dump = true;
            e->stack = d->stack; d->stack = NULL;
            copy(e->dump, 80, d->dump, -1);
            d->merged = true;
            break;
        }
    }
    // app crashes seen as an event and as a WER report
    for (int i = 0; i < l->n; i++)
    {
        Incident *a = &l->v[i];
        if (a->merged || a->kind != IN_APP || wcscmp(a->source, L"WER report")) continue;
        for (int j = 0; j < l->n; j++)
        {
            Incident *b = &l->v[j];
            if (i == j || b->merged || b->kind != IN_APP || !wcscmp(b->source, L"WER report")) continue;
            if (a->from_dump && b->from_dump) continue;   // two dumps are two crashes (one was lost with its report)
            if (a->pid && b->pid && a->pid != b->pid) continue;
            int64_t dt = a->time > b->time ? a->time - b->time : b->time - a->time;
            if (dt < 5 * MINUTE && is(a->app, b->app)) { a->merged = true; break; }
        }
    }
}

typedef struct { CrashFinding *v; int n, cap; } Findings;

static CrashFinding *add_finding(Findings *f)
{
    if (f->n == f->cap) { f->cap = f->cap ? f->cap * 2 : 32; f->v = xrealloc(f->v, (size_t)f->cap * sizeof(CrashFinding)); }
    CrashFinding *x = &f->v[f->n++];
    memset(x, 0, sizeof(*x));
    return x;
}

static void seen(CrashFinding *x, const Incident *in)
{
    x->count++;
    if (!x->first || in->time < x->first) x->first = in->time;
    if (in->time > x->last) x->last = in->time;
    if (in->from_dump && x->kind != CF_BSOD) x->dumps++;
    if (!wcsncmp(in->source, L"dump ", 5)) return;   // dumps: counted (x->dumps), not listed
    if (!wcsstr(x->evidence, in->source) && wcslen(x->evidence) + wcslen(in->source) + 3 < 300)
    {
        if (x->evidence[0]) wcscat_s(x->evidence, 300, L", ");
        wcscat_s(x->evidence, 300, in->source);
    }
}

static void describe_module(CrashFinding *x, const Incident *in)
{
    copy(x->module, 96, in->module, -1);
    file_company(in->module, in->module_path[0] ? in->module_path : NULL, x->company, 96, x->desc, 128, x->version, 48);
    keep_desc_if_same(x->desc, x->version, in->module_version);
    copy(x->version, 48, in->module_version, -1);   // the crash's version (the event's or the dump's), never the file's now: none when unknown
}

static int severity(const CrashFinding *x) { return x->kind == CF_BSOD ? 0 : x->kind == CF_STOP ? 1 : x->kind == CF_HARDWARE ? 2 : x->kind == CF_GPU ? 3 : x->kind == CF_DISK ? 4 : x->kind == CF_DUMPFAIL ? 5 : x->kind == CF_APP ? 6 : 7; }

static int by_severity(const void *a, const void *b)
{
    const CrashFinding *x = a, *y = b;
    int s = severity(x) - severity(y);
    if (s) return s;
    if (x->count != y->count) return y->count - x->count;
    return x->last < y->last ? 1 : x->last > y->last ? -1 : 0;
}

static void build_findings(Incidents *l, Findings *out, int *n_hw_fatal, int *n_hw_corr)
{
    *n_hw_fatal = *n_hw_corr = 0;
    for (int i = 0; i < l->n; i++)
    {
        Incident *in = &l->v[i];
        if (in->merged) continue;
        CrashFinding *x = NULL;
        switch (in->kind)
        {
        case IN_BSOD:
            // grouped by the culprit when there is one, else by the stop code
            for (int k = 0; k < out->n && !x; k++)
                if (out->v[k].kind == CF_BSOD && (in->module[0] && !core_module(in->module) ? is(out->v[k].module, in->module) : (!out->v[k].module[0] || core_module(out->v[k].module)) && out->v[k].code == in->code))
                    x = &out->v[k];
            if (!x)
            {
                x = add_finding(out); x->kind = CF_BSOD; x->code = in->code; memcpy(x->p, in->p, sizeof(in->p));
                if (in->module[0]) describe_module(x, in);
                x->addr_hit = in->addr_hit;
            }
            else if (x->code != in->code) x->codes_differ = true;
            if (in->from_dump) x->dumps++;
            if (in->from_dump && !wcsstr(x->evidence, in->source) && wcslen(x->evidence) + wcslen(in->source) + 3 < 300)
            { if (x->evidence[0]) wcscat_s(x->evidence, 300, L", "); wcscat_s(x->evidence, 300, in->source); }   // a stop error's dump is named
            break;
        case IN_STOP:
            for (int k = 0; k < out->n && !x; k++) if (out->v[k].kind == CF_STOP) x = &out->v[k];
            if (!x) { x = add_finding(out); x->kind = CF_STOP; }
            if (in->power_button) x->power_button++;
            break;
        case IN_GPU:
            for (int k = 0; k < out->n && !x; k++) if (out->v[k].kind == CF_GPU) x = &out->v[k];
            if (!x) { x = add_finding(out); x->kind = CF_GPU; x->code = in->code; }
            if (in->module[0] && !x->module[0]) describe_module(x, in);
            break;
        case IN_HW:
            if (in->has_p) (*n_hw_fatal)++; else (*n_hw_corr)++;
            for (int k = 0; k < out->n && !x; k++) if (out->v[k].kind == CF_HARDWARE && !wcscmp(out->v[k].detail, in->detail) && out->v[k].fatal == in->has_p) x = &out->v[k];
            if (!x) { x = add_finding(out); x->kind = CF_HARDWARE; x->code = in->code; x->fatal = in->has_p; copy(x->detail, 160, in->detail, -1); }
            break;
        case IN_DISK:
            for (int k = 0; k < out->n && !x; k++) if (out->v[k].kind == CF_DISK) x = &out->v[k];
            if (!x) { x = add_finding(out); x->kind = CF_DISK; }
            break;
        case IN_DUMPFAIL:
            for (int k = 0; k < out->n && !x; k++) if (out->v[k].kind == CF_DUMPFAIL) x = &out->v[k];
            if (!x) { x = add_finding(out); x->kind = CF_DUMPFAIL; x->code = in->code; }
            break;
        case IN_APP: case IN_HANG:
        {
            int kind = in->kind == IN_APP ? CF_APP : CF_HANG;
            const wchar_t *app = in->app[0] ? in->app : L"(unknown program)";
            for (int k = 0; k < out->n && !x; k++) if (out->v[k].kind == kind && is(out->v[k].app, app)) x = &out->v[k];
            if (!x)
            {
                x = add_finding(out); x->kind = kind; copy(x->app, 96, app, -1);
                if (in->app_path[0]) { wchar_t d[128], v[48]; file_company(app, in->app_path, x->app_company, 96, d, 128, v, 48); }
            }
            // the most frequent module and error code of the program
            if (kind == CF_APP)
            {
                int m;
                for (m = 0; m < x->nmods; m++) if (is(x->mods[m].name, in->module) && x->mods[m].code == in->code) break;
                if (m == x->nmods && m < 8) { copy(x->mods[m].name, 96, in->module, -1); copy(x->mods[m].path, MAX_PATH, in->module_path, -1); copy(x->mods[m].version, 48, in->module_version, -1); x->mods[m].code = in->code; x->nmods++; }
                if (m < 8)
                {
                    x->mods[m].count++;
                    if (!x->mods[m].version[0]) copy(x->mods[m].version, 48, in->module_version, -1);
                    // the stack goes with its module: a finding never shows one crash's module with another's stack
                    if (!x->mods[m].stack && in->stack) { x->mods[m].stack = in->stack; in->stack = NULL; }
                }
                if (in->detail[0] && !x->detail[0]) copy(x->detail, 160, in->detail, -1);
            }
            break;
        }
        default: continue;
        }
        seen(x, in);
        if (x->kind != CF_APP && !x->stack && in->stack) { x->stack = in->stack; in->stack = NULL; }
        if (!x->drivers && in->drivers) { x->drivers = in->drivers; in->drivers = NULL; }
        if (x->nocc < 200)
        {
            wchar_t when[32], line[300]; evt_format_time(in->time, when, 32);
            swprintf(line, 300, L"%ls  %ls%ls%ls", when, in->source, in->dump[0] && !wcsstr(in->source, in->dump) ? L", dump " : L"", in->dump[0] && !wcsstr(in->source, in->dump) ? in->dump : L"");
            append(&x->occ, line); x->nocc++;
        }
    }
}

// The probable cause of each finding, in words.
static void explain(CrashFinding *x, int n_bsod_groups, int hw_fatal, int hw_corr, const CrashReport *r)
{
    wchar_t *m = x->meaning, *c = x->cause;
    const int MC = 400, CC = 700;
    switch (x->kind)
    {
    case CF_BSOD:
    {
        const BugCheck *b = bugcheck(x->code);
        swprintf(x->title, 160, L"Stop error 0x%08X %ls", x->code, b ? b->name : L"");
        explain_params(x->code, x->p, x->params, 600);
        swprintf(m, MC, L"%ls", b ? b->meaning : L"A stop error (blue screen) whose code is not in the table: look it up in Microsoft's Bug Check Code Reference.");
        bool third = x->module[0] && !core_module(x->module) && x->company[0] && !microsoft(x->company);
        bool unknown_maker = x->module[0] && !core_module(x->module) && !x->company[0];
        if (third || unknown_maker)
        {
            swprintf(c, CC, L"Probably the driver %ls%ls%ls%ls%ls%ls. %ls Update it from its maker's site, or remove the program or device it belongs to; if it keeps happening, roll back to the version that worked.",
                     x->module, x->desc[0] ? L" (" : L"", x->desc, L"", L"", x->desc[0] ? L")" : L"",
                     x->addr_hit ? L"The stop code names an address in it." : L"It is the first driver that is not Windows' own on the stack of the crash.");
            x->confidence = x->addr_hit || x->count > 1 ? 2 : 1;
        }
        else if (x->module[0] && !core_module(x->module))
        {
            swprintf(c, CC, L"The crash happened in %ls%ls%ls%ls, a Windows driver. Windows' own drivers seldom fail alone: usually the device it serves, or another driver below it, is at fault. Update the drivers of that kind of device (storage, network, graphics, USB), then %ls",
                     x->module, x->desc[0] ? L" (" : L"", x->desc, x->desc[0] ? L")" : L"", b ? b->cause : L"check the hardware.");
            x->confidence = 1;
        }
        else if (b && (b->kind == BC_HARDWARE || hw_fatal))
        {
            swprintf(c, CC, L"Probably hardware. %ls%ls Test the memory (Windows Memory Diagnostic, or MemTest86 for longer), undo any overclocking (XMP profile included), check temperatures and the power supply, and update the BIOS.",
                     b ? b->cause : L"", hw_fatal ? L" Windows also logged hardware errors it could not correct (WHEA)." : L"");
            x->confidence = hw_fatal ? 2 : 1;
        }
        else if (b && b->kind == BC_MANUAL)
        {
            swprintf(c, CC, L"%ls", b->cause); x->confidence = 2;
        }
        else
        {
            swprintf(c, CC, L"%ls%ls", b ? b->cause : L"The cause cannot be named from the stop code alone.",
                     x->dumps ? L" The dump does not name a driver other than Windows' own: memory damaged by another driver or by faulty RAM is likely; test the memory and update the drivers."
                              : L" No crash dump was found for it, so the driver at fault cannot be named. Let Windows keep a small memory dump (System Properties › Advanced › Startup and Recovery › Write debugging information: Small memory dump) and analyze again after the next crash.");
            x->confidence = 0;
        }
        if (x->codes_differ) wcscat_s(c, CC, L" It stopped with different stop codes.");
        if (n_bsod_groups >= 3 && x->confidence < 2 && !third) wcscat_s(c, CC, L" Several different stop errors without a common driver often mean hardware, most of all the memory.");
        break;
    }
    case CF_STOP:
        swprintf(x->title, 160, L"Unexpected shutdown without a stop code");
        swprintf(m, MC, L"Windows did not shut down cleanly and recorded no stop error: it lost power, froze completely, or was switched off.");
        if (x->power_button)
            swprintf(c, CC, L"The power button was held down %d time(s): the computer probably froze (stopped responding) and was switched off. A freeze without a stop error points to hardware, power or a graphics or storage driver. %ls",
                     x->power_button, x->count > x->power_button ? L"The other times it lost power or froze hard." : L"");
        else
            swprintf(c, CC, L"Probably power: a power cut, an unplugged cable, an empty battery, or a power supply that cannot keep up (often under load, e.g. games). A hard freeze, overheating or faulty hardware can do the same. If it happens under load, check the power supply and temperatures.");
        x->confidence = x->power_button ? 1 : 0;
        break;
    case CF_GPU:
        swprintf(x->title, 160, L"The graphics driver stopped responding and was restarted");
        swprintf(m, MC, L"Windows restarted the graphics driver (%ls) instead of stopping. The screen goes black for a moment; programs using the graphics card may close.", x->module[0] ? x->module : L"a timeout detection and recovery");
        swprintf(c, CC, L"Probably the graphics driver%ls%ls%ls. Install the newest driver from the card maker (a clean install), and check the card's temperature, power connectors and any overclocking.",
                 x->module[0] ? L" (" : L"", x->module, x->module[0] ? L")" : L"");
        x->confidence = 1;
        break;
    case CF_HARDWARE:
        swprintf(x->title, 160, L"%ls hardware error%ls%ls", x->fatal ? L"Uncorrected" : L"Corrected", x->detail[0] ? L": " : L"", x->detail);
        swprintf(m, MC, x->fatal ? L"The hardware reported an error it could not correct (WHEA). These usually stop Windows."
                                 : L"The hardware found and corrected an error (WHEA). Harmless alone; many of them warn of a failing part.");
        swprintf(c, CC, L"The component named (%ls) is the first suspect. For the processor: overclocking, heat, voltage or the BIOS; for memory: a faulty module; for PCI Express: the device or its slot (a PCIe power-saving setting can also cause corrected errors).",
                 x->detail[0] ? x->detail : L"see the WHEA-Logger events");
        x->confidence = x->fatal ? 2 : 1;
        break;
    case CF_DISK:
        swprintf(x->title, 160, L"Disk errors");
        swprintf(m, MC, L"The disk driver or NTFS reported errors (bad blocks, controller errors, paging errors, retried requests, a damaged file system).");
        swprintf(c, CC, L"A failing disk, cable or controller. Back up first, then check the disk's health (SMART, the maker's tool) and run chkdsk. Disk errors also explain stop errors such as 0x7A, 0x77, 0xF4 and 0x24.");
        x->confidence = 1;
        break;
    case CF_DUMPFAIL:
        swprintf(x->title, 160, L"Windows could not write a crash dump");
        swprintf(m, MC, L"The volume manager (volmgr) reported that the crash dump could not be set up or written.");
        swprintf(c, CC, L"Without a dump the driver at fault cannot be named. Check that the page file is on the system disk and large enough, and that there is free space.");
        x->confidence = 1;
        break;
    case CF_APP:
    {
        // the most frequent module of its crashes
        int best = 0;
        for (int k = 1; k < x->nmods; k++)   // a tie: the one a dump shows
            if (x->mods[k].count > x->mods[best].count || (x->mods[k].count == x->mods[best].count && x->mods[k].stack && !x->mods[best].stack)) best = k;
        if (x->nmods && !x->stack) { x->stack = x->mods[best].stack; x->mods[best].stack = NULL; }
        for (int k = 0; k < x->nmods; k++) { xfree(x->mods[k].stack); x->mods[k].stack = NULL; }
        const wchar_t *mod = x->nmods ? x->mods[best].name : L"";
        uint32_t code = x->nmods ? x->mods[best].code : 0;
        x->code = code; copy(x->module, 96, mod, -1);
        if (x->nmods) file_company(mod, x->mods[best].path[0] ? x->mods[best].path : NULL, x->company, 96, x->desc, 128, x->version, 48);
        if (x->nmods) { keep_desc_if_same(x->desc, x->version, x->mods[best].version); copy(x->version, 48, x->mods[best].version, -1); }   // the crash's version; none when unknown (never the file's now)
        const Exc *e = exception(code);
        swprintf(x->title, 160, L"%ls stopped working", x->app);
        if (e) swprintf(m, MC, L"Error 0x%08X, %ls: %ls.", code, e->name, e->meaning);
        else if (code) swprintf(m, MC, L"Error 0x%08X.", code);
        else swprintf(m, MC, L"The program ended with an error.");
        bool own = is(mod, x->app);
        bool core = core_module(mod) || !mod[0];
        bool windows = !core && !own && microsoft(x->company);
        bool other_maker = !core && !own && !windows && x->company[0] && x->app_company[0] && wcscmp(x->company, x->app_company);
        if (code == 0xE0434352 || is(mod, L".NET"))
        {
            swprintf(c, CC, L"A .NET error the program did not handle%ls%ls. Update or repair the program; the .NET Runtime event names the error.", x->detail[0] ? L": " : L"", x->detail);
            x->confidence = 1;
        }
        else if (own)
        {
            swprintf(c, CC, L"Probably a fault in the program itself (the crash is in %ls). Update it, or reinstall it.", mod);
            x->confidence = x->count >= 3 ? 2 : 1;
        }
        else if (other_maker)
        {
            swprintf(c, CC, L"Probably %ls%ls%ls%ls, a module from another maker loaded into the program (an add-in, overlay, antivirus or driver component). Update or remove the software it belongs to.",
                     mod, x->desc[0] ? L" (" : L"", x->desc, x->desc[0] ? L")" : L"");
            x->confidence = x->count >= 3 ? 2 : 1;
        }
        else if (windows)
        {
            swprintf(c, CC, L"The crash is in %ls%ls%ls%ls, a part of Windows the program uses; usually the program gave it bad data or used it wrongly. Update or reinstall the program; if many programs crash in it, repair Windows (sfc /scannow).",
                     mod, x->desc[0] ? L" (" : L"", x->desc, x->desc[0] ? L")" : L"");
            x->confidence = 0;
        }
        else if (!core)
        {
            swprintf(c, CC, L"Probably %ls%ls%ls%ls, part of the program or of software it loads. Update the program.", mod, x->desc[0] ? L" (" : L"", x->desc, x->desc[0] ? L")" : L"");
            x->confidence = 1;
        }
        else
        {
            if (code == 0xC0000374)
                swprintf(c, CC, L"The program damaged its own memory (heap corruption); %ls only found it. Update or reinstall the program; an add-in or an injected module can also cause it.", mod);
            else if (code == 0xC0000409)
                swprintf(c, CC, L"The program stopped itself on purpose after finding a problem (fail fast). Update or reinstall it.");
            else if (code == 0xC00000FD)
                swprintf(c, CC, L"The program ran out of stack, almost always its own fault (endless recursion). Update it.");
            else
                swprintf(c, CC, L"The crash surfaced in %ls, one of Windows' core modules, which usually only reports an error made elsewhere in the program. Update or reinstall the program.", mod[0] ? mod : L"Windows' code");
            x->confidence = 0;
        }
        break;
    }
    case CF_HANG:
        swprintf(x->title, 160, L"%ls stopped responding", x->app);
        swprintf(m, MC, L"The program stopped responding and was closed.");
        swprintf(c, CC, L"The program waited too long (for a disk, the network, another program or itself). Update it; if many programs hang, look at the disk and at antivirus software.");
        x->confidence = 0;
        break;
    }
    (void)hw_corr; (void)r;
}

static void add_dumps(CrashFinding *x)
{
    if (!x->dumps || x->kind == CF_BSOD) return;
    wchar_t t[48]; swprintf(t, 48, L"%ls%d dump%ls", x->evidence[0] ? L", " : L"", x->dumps, x->dumps > 1 ? L"s" : L"");
    if (wcslen(x->evidence) + wcslen(t) < 300) wcscat_s(x->evidence, 300, t);
}

static const wchar_t *const Confidence[3] = { L"low", L"medium", L"high" };
const wchar_t *crash_confidence(int c) { return Confidence[c < 0 ? 0 : c > 2 ? 2 : c]; }

static void crash_dump_setting(wchar_t *out, int cap)
{
    DWORD v = 0, size = sizeof(v);
    out[0] = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\CrashControl", L"CrashDumpEnabled", RRF_RT_REG_DWORD, NULL, &v, &size)) return;
    const wchar_t *k = v == 0 ? L"none" : v == 1 ? L"complete memory dump" : v == 2 ? L"kernel memory dump" : v == 3 ? L"small memory dump (256 KB)" : v == 7 ? L"automatic memory dump" : L"other";
    swprintf(out, cap, L"%ls", k);
}

// How Windows is set to write crash dumps (CrashControl, documented by Microsoft), and what to change.
static wchar_t *dump_config(void)
{
    wchar_t *t = NULL, line[600];
    HKEY k;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\CrashControl", 0, KEY_READ, &k)) return wdup(L"The crash dump settings could not be read.\r\n");
    DWORD type = 0, size = sizeof(type), keep = 0, overwrite = 1, reboot = 1;
    RegQueryValueExW(k, L"CrashDumpEnabled", NULL, NULL, (BYTE *)&type, &size);
    size = sizeof(keep); RegQueryValueExW(k, L"AlwaysKeepMemoryDump", NULL, NULL, (BYTE *)&keep, &size);
    size = sizeof(overwrite); RegQueryValueExW(k, L"Overwrite", NULL, NULL, (BYTE *)&overwrite, &size);
    size = sizeof(reboot); RegQueryValueExW(k, L"AutoReboot", NULL, NULL, (BYTE *)&reboot, &size);
    wchar_t raw[MAX_PATH] = L"", file[MAX_PATH] = L"", mini[MAX_PATH] = L"";
    size = sizeof(raw); if (!RegQueryValueExW(k, L"DumpFile", NULL, NULL, (BYTE *)raw, &size)) ExpandEnvironmentStringsW(raw, file, MAX_PATH);
    size = sizeof(raw); raw[0] = 0; if (!RegQueryValueExW(k, L"MinidumpDir", NULL, NULL, (BYTE *)raw, &size)) ExpandEnvironmentStringsW(raw, mini, MAX_PATH);
    RegCloseKey(k);
    const wchar_t *kind = type == 0 ? L"none" : type == 1 ? L"complete memory dump" : type == 2 ? L"kernel memory dump" : type == 3 ? L"small memory dump (256 KB)" : type == 7 ? L"automatic memory dump" : L"other";
    swprintf(line, 600, L"Windows writes: %ls.", kind); append(&t, line);
    if (type == 3) { swprintf(line, 600, L"Small dumps go to %ls (one per crash, kept).", mini); append(&t, line); }
    else if (type) { swprintf(line, 600, L"The dump goes to %ls%ls; small dumps, when written, to %ls.", file, overwrite ? L" (each crash overwrites the last)" : L"", mini); append(&t, line); }
    if (reboot) append(&t, L"After a stop error Windows restarts by itself.");
    if (type == 0) append(&t, L"Advice: with no dump the driver at fault can never be named. Choose Small memory dump (System Properties › Advanced › Startup and Recovery › Settings).");
    else if (type != 3)
    {
        if (!keep) append(&t, L"Note: when the disk is low on space Windows may delete this dump (AlwaysKeepMemoryDump is not set), and Disk Cleanup or Storage Sense may remove it.");
        append(&t, L"Advice: Small memory dump keeps a 256 KB dump of every crash, enough to name the driver; System Properties › Advanced › Startup and Recovery › Settings.");
    }
    wchar_t pf[600] = L""; size = sizeof(pf);
    if (!RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", L"PagingFiles", RRF_RT_REG_MULTI_SZ, NULL, pf, &size))
    {
        if (!pf[0]) append(&t, L"Warning: there is no paging file; Windows needs one on the system disk to write a crash dump.");
        else if (pf[0] == '?') append(&t, L"Paging file: managed by Windows (its size and drive chosen by Windows).");
        else { swprintf(line, 600, L"Paging file: %ls", pf); append(&t, line); }
    }
    return t;
}

static int by_weight(const void *a, const void *b)
{
    const CrashSuspect *x = a, *y = b;
    int wx = x->crashes * (1 + x->confidence), wy = y->crashes * (1 + y->confidence);
    return wy - wx;
}

// The modules named by the findings, ranked: how many crashes, how sure.
static void rank_suspects(CrashReport *r)
{
    r->sus = xcalloc((size_t)(r->n ? r->n : 1), sizeof(CrashSuspect));
    for (int i = 0; i < r->n; i++)
    {
        const CrashFinding *x = &r->f[i];
        if (!x->module[0] || core_module(x->module) || (x->kind != CF_BSOD && x->kind != CF_GPU && x->kind != CF_APP)) continue;
        if (x->kind == CF_APP && x->confidence == 0) continue;   // only where the module is a lead
        int k;
        for (k = 0; k < r->nsus; k++) if (is(r->sus[k].module, x->module)) break;
        if (k == r->nsus) { CrashSuspect *s = &r->sus[r->nsus++]; copy(s->module, 96, x->module, -1); copy(s->company, 96, x->company, -1); copy(s->desc, 128, x->desc, -1); }
        CrashSuspect *s = &r->sus[k];
        s->crashes += x->count;
        if (x->confidence > s->confidence) s->confidence = x->confidence;
        s->system |= x->kind != CF_APP;
    }
    qsort(r->sus, (size_t)r->nsus, sizeof(CrashSuspect), by_weight);
}

CrashReport *crash_analyze(Store *s, SRWLOCK *lock, const wchar_t *path, int flags)
{
    CrashReport *r = xcalloc(1, sizeof(CrashReport));
    Incidents l = { 0 };
    wchar_t notes[2000] = L"";
    bool symbols = (flags & CRASH_SYMBOLS) != 0;
    r->symbols = symbols && crash_symbols_available();
    if (symbols && !r->symbols) swprintf(notes, 2000, L"Function names need Debugging Tools for Windows (in the Windows SDK); without them the stack shows modules and offsets.\n");
    if (path && (flags & CRASH_FOLDER))
    {
        bool denied = false;
        dumps_in(path, L"*.dmp", true, &l, &r->dumps_found, notes, 2000, &denied, r->symbols);
        dumps_in(path, L"*.mdmp", true, &l, &r->dumps_found, notes, 2000, &denied, r->symbols);
        // the folder is not named: a profile folder's name is an account's (no names in a crash report)
        if (!r->dumps_found) swprintf(notes + wcslen(notes), 2000 - wcslen(notes), L"No crash dump (.dmp, .mdmp) this program can read was found in the folder chosen.\n");
        if (denied) swprintf(notes + wcslen(notes), 2000 - wcslen(notes), L"Some folders need administrator rights to be read.\n");
        swprintf(r->scope, 200, L"The dumps in the folder chosen.");
    }
    else if (path)
    {
        analyze_dump(path, &l, notes, 2000, r->symbols);
        r->dumps_found = l.n ? 1 : 0;   // a text file is no dump found
        if (!l.n) swprintf(notes + wcslen(notes), 2000 - wcslen(notes), L"%ls is not a crash dump this program can read.\n", file_part(path));
        swprintf(r->scope, 200, L"The dump %ls.", file_part(path));
    }
    else
    {
        from_events(s, lock, &l, &r->since);
        wchar_t pd[MAX_PATH], la[MAX_PATH], f[MAX_PATH];
        if (GetEnvironmentVariableW(L"ProgramData", pd, MAX_PATH))
        {
            swprintf(f, MAX_PATH, L"%ls\\Microsoft\\Windows\\WER\\ReportArchive", pd); from_wer_folder(f, &l);
            swprintf(f, MAX_PATH, L"%ls\\Microsoft\\Windows\\WER\\ReportQueue", pd); from_wer_folder(f, &l);
        }
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", la, MAX_PATH))
        {
            swprintf(f, MAX_PATH, L"%ls\\Microsoft\\Windows\\WER\\ReportArchive", la); from_wer_folder(f, &l);
            swprintf(f, MAX_PATH, L"%ls\\Microsoft\\Windows\\WER\\ReportQueue", la); from_wer_folder(f, &l);
        }
        // the dumps: kernel (Minidump, MEMORY.DMP, LiveKernelReports) and user (CrashDumps)
        wchar_t win[MAX_PATH]; GetWindowsDirectoryW(win, MAX_PATH);
        bool denied = false;
        swprintf(f, MAX_PATH, L"%ls\\Minidump", win); dumps_in(f, L"*.dmp", false, &l, &r->dumps_found, notes, 2000, &denied, r->symbols);
        dumps_in(win, L"MEMORY.DMP", false, &l, &r->dumps_found, notes, 2000, &denied, r->symbols);
        swprintf(f, MAX_PATH, L"%ls\\LiveKernelReports", win); dumps_in(f, L"*.dmp", true, &l, &r->dumps_found, notes, 2000, &denied, r->symbols);
        if (la[0]) { swprintf(f, MAX_PATH, L"%ls\\CrashDumps", la); dumps_in(f, L"*.dmp", false, &l, &r->dumps_found, notes, 2000, &denied, r->symbols); }
        if (denied) swprintf(notes + wcslen(notes), 2000 - wcslen(notes), L"Some dump folders need administrator rights (File › Restart as administrator) to be read.\n");
        wchar_t set[80]; crash_dump_setting(set, 80);
        if (set[0]) swprintf(r->dump_setting, 80, L"%ls", set);
        if (!wcscmp(set, L"none")) swprintf(notes + wcslen(notes), 2000 - wcslen(notes), L"Windows is set to write no crash dump: stop errors cannot be traced to a driver.\n");
        wchar_t since[32]; evt_format_time(r->since, since, 32);
        swprintf(r->scope, 200, L"The events indexed (since %ls), Windows Error Reporting's reports and the crash dumps found.", since[0] ? since : L"-");
    }
    qsort(l.v, (size_t)l.n, sizeof(Incident), by_time);
    merge_bsods(&l);
    Findings f = { 0 };
    int hw_fatal, hw_corr;
    build_findings(&l, &f, &hw_fatal, &hw_corr);
    int groups = 0;
    for (int i = 0; i < f.n; i++) if (f.v[i].kind == CF_BSOD) groups++;
    for (int i = 0; i < f.n; i++) { explain(&f.v[i], groups, hw_fatal, hw_corr, r); add_dumps(&f.v[i]); }
    qsort(f.v, (size_t)f.n, sizeof(CrashFinding), by_severity);
    r->f = f.v; r->n = f.n;
    r->notes = wdup(notes);
    if (!path) r->config = dump_config();   // this computer's settings say nothing about dumps from elsewhere
    rank_suspects(r);
    for (int i = 0; i < l.n; i++) { xfree(l.v[i].stack); xfree(l.v[i].drivers); }
    // the summary: the most serious findings first
    WBuf b; wb_init(&b);
    int nb = 0, ns = 0, na = 0, ng = 0;
    for (int i = 0; i < f.n; i++)
    {
        if (f.v[i].kind == CF_BSOD) nb += f.v[i].count;
        else if (f.v[i].kind == CF_STOP) ns += f.v[i].count;
        else if (f.v[i].kind == CF_APP) na += f.v[i].count;
        else if (f.v[i].kind == CF_GPU) ng += f.v[i].count;
    }
    wchar_t t[1200];
    if (!f.n) wb_add(&b, L"No crash was found: no stop error, unexpected shutdown, hardware error or program crash.");
    else
    {
        // only the kinds found ("1 stop error and 3 program crashes were found.")
        wchar_t part[4][80]; int np = 0;
        if (nb) swprintf(part[np++], 80, L"%d stop error%ls (blue screen%ls)", nb, nb == 1 ? L"" : L"s", nb == 1 ? L"" : L"s");
        if (ns) swprintf(part[np++], 80, L"%d unexpected shutdown%ls without a stop code", ns, ns == 1 ? L"" : L"s");
        if (ng) swprintf(part[np++], 80, L"%d graphics driver recover%ls", ng, ng == 1 ? L"y" : L"ies");
        if (na) swprintf(part[np++], 80, L"%d program crash%ls", na, na == 1 ? L"" : L"es");
        t[0] = 0;
        for (int k = 0; k < np; k++)
            swprintf(t + wcslen(t), 1200 - wcslen(t), L"%ls%ls", k == 0 ? L"" : k == np - 1 ? L" and " : L", ", part[k]);
        if (np) { swprintf(t + wcslen(t), 1200 - wcslen(t), L" %ls found.", nb + ns + ng + na == 1 ? L"was" : L"were"); wb_add(&b, t); }
        else wb_add(&b, L"No stop error, unexpected shutdown or program crash was found; see the findings.");
        int shown = 0;
        for (int i = 0; i < f.n && shown < 3; i++)
        {
            CrashFinding *x = &f.v[i];
            if (x->kind == CF_APP && x->count < 2 && shown) continue;
            swprintf(t, 1200, L"\n\n%ls (%d×; %ls confidence): %ls", x->title, x->count, crash_confidence(x->confidence), x->cause);
            wb_add(&b, t);
            shown++;
        }
    }
    r->summary = wdup(b.s ? b.s : L"");
    wb_free(&b);
    xfree(l.v);
    return r;
}

void crash_free(CrashReport *r)
{
    if (!r) return;
    for (int i = 0; i < r->n; i++) { xfree(r->f[i].stack); xfree(r->f[i].drivers); xfree(r->f[i].occ); }
    xfree(r->f); xfree(r->summary); xfree(r->notes); xfree(r->config); xfree(r->sus); xfree(r);
}

const wchar_t *crash_kind_name(int kind)
{
    static const wchar_t *const K[] = { L"Stop error", L"Unexpected shutdown", L"Graphics driver", L"Hardware error", L"Disk errors", L"Crash dump", L"Program crash", L"Program hang" };
    return kind >= 0 && kind < 8 ? K[kind] : L"";
}

// A finding's parameters, stack, drivers and occurrences, as text.
void crash_finding_extra(const CrashFinding *x, WBuf *b)
{
    if (x->params[0]) { wb_add(b, L"\r\nParameters:\r\n"); wb_add(b, x->params); }
    if (x->stack) { wb_add(b, L"\r\nStack (from the dump, top first; names are the modules' exported functions unless Function names is on):\r\n"); wb_add(b, x->stack); }
    if (x->drivers) { wb_add(b, L"\r\nDrivers in the dump not made by Microsoft:\r\n"); wb_add(b, x->drivers); }
    if (x->occ) { wb_add(b, L"\r\nOccurrences:\r\n"); wb_add(b, x->occ); }
}

// The whole analysis as text (the window, the CLI).
wchar_t *crash_text(const CrashReport *r)
{
    WBuf b; wb_init(&b);
    wchar_t t[2000];
    wb_add(&b, L"ASSUMPTION\r\n\r\n"); wb_add(&b, r->summary);
    swprintf(t, 2000, L"\r\n\r\nWhat was read: %ls\r\nCrash dumps found: %d.%ls%ls\r\n", r->scope, r->dumps_found,
             r->dump_setting[0] ? L" Windows writes: " : L"", r->dump_setting);
    wb_add(&b, t);
    if (r->notes && r->notes[0]) { wb_add(&b, L"\r\n"); wb_add(&b, r->notes); }
    if (r->nsus)
    {
        wb_add(&b, L"\r\nSUSPECTS\r\n");
        for (int i = 0; i < r->nsus; i++)
        {
            swprintf(t, 2000, L"%d. %ls%ls%ls%ls: %d crash(es), %ls confidence\r\n", i + 1, r->sus[i].module, r->sus[i].desc[0] ? L" (" : L"", r->sus[i].desc, r->sus[i].desc[0] ? L")" : L"",
                     r->sus[i].crashes, crash_confidence(r->sus[i].confidence));
            wb_add(&b, t);
        }
    }
    if (r->config) { wb_add(&b, L"\r\nCRASH DUMP SETTINGS\r\n"); wb_add(&b, r->config); }
    for (int i = 0; i < r->n; i++)
    {
        const CrashFinding *x = &r->f[i];
        wchar_t a[32], z[32]; evt_format_time(x->first, a, 32); evt_format_time(x->last, z, 32);
        swprintf(t, 2000, L"\r\n────────────────────────────────────────\r\n%ls\r\n%d time(s)", x->title, x->count);
        wb_add(&b, t);
        if (x->count > 1) swprintf(t, 2000, L", %ls to %ls\r\n", a, z); else swprintf(t, 2000, L", %ls\r\n", a);
        wb_add(&b, t);
        if (x->kind == CF_BSOD && (x->p[0] || x->p[1] || x->p[2] || x->p[3]))
        { swprintf(t, 2000, L"Parameters: 0x%llX, 0x%llX, 0x%llX, 0x%llX\r\n", (unsigned long long)x->p[0], (unsigned long long)x->p[1], (unsigned long long)x->p[2], (unsigned long long)x->p[3]); wb_add(&b, t); }
        if (x->module[0])
        {
            swprintf(t, 2000, L"Module: %ls%ls%ls%ls%ls\r\n", x->module, x->version[0] ? L" " : L"", x->version,
                     x->desc[0] ? L", " : L"", x->desc);   // no maker: a company may be a person's name
            wb_add(&b, t);
        }
        swprintf(t, 2000, L"What it means: %ls\r\nProbable cause (%ls confidence): %ls\r\nSeen in: %ls\r\n", x->meaning, crash_confidence(x->confidence), x->cause, x->evidence);
        wb_add(&b, t);
        crash_finding_extra(x, &b);
    }
    wb_add(&b, L"\r\nThis is an assumption drawn from the logs and dumps, not a certainty: check it before acting on it.\r\n");
    wchar_t *s = wdup(b.s);
    wb_free(&b);
    return s;
}
