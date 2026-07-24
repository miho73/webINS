// kill-com-port — native C++ / Win32 port (no .NET runtime required).
//
// Finds and (optionally) terminates the process holding a COM port on Windows.
// Run with no argument: it lists every present COM port and lets you pick one.
//
// Why this is not a one-liner: unlike TCP ports, a serial (COMx) port has no built-in
// "who owns this?" query. We enumerate every open handle in the system
// (NtQuerySystemInformation), keep the File handles, resolve each handle's device name
// (NtQueryObject), and match it against the NT device path that COMx maps to
// (QueryDosDevice). This is the same technique Sysinternals' `handle.exe` uses.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <setupapi.h>
#include <shellapi.h>

#include <cstdio>
#include <cstdlib>
#include <cwctype>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

// GUID_DEVCLASS_PORTS (defined locally to avoid initguid/devguid header juggling).
static const GUID GUID_DEVCLASS_PORTS_LOCAL =
    {0x4D36E978, 0xE325, 0x11CE, {0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18}};

// ── NT types / constants (declared locally to avoid winternl.h conflicts) ──
typedef struct _UNICODE_STRING_T {
    USHORT Length;
    USHORT MaximumLength;
    PWSTR  Buffer;
} UNICODE_STRING_T;

// SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX (x64). Header is { ULONG_PTR NumberOfHandles; ULONG_PTR Reserved; }.
typedef struct _SYSTEM_HANDLE_ENTRY_EX {
    PVOID     Object;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR HandleValue;
    ULONG     GrantedAccess;
    USHORT    CreatorBackTraceIndex;
    USHORT    ObjectTypeIndex;
    ULONG     HandleAttributes;
    ULONG     Reserved;
} SYSTEM_HANDLE_ENTRY_EX;

typedef LONG (NTAPI *PFN_NtQuerySystemInformation)(ULONG, PVOID, ULONG, PULONG);
typedef LONG (NTAPI *PFN_NtQueryObject)(HANDLE, ULONG, PVOID, ULONG, PULONG);

static const ULONG SystemExtendedHandleInformation = 0x40;
static const ULONG ObjectNameInformation           = 1;
static const LONG  STATUS_INFO_LENGTH_MISMATCH      = static_cast<LONG>(0xC0000004);

// ── small helpers ─────────────────────────────────────────
static std::wstring Trim(const std::wstring& s) {
    const wchar_t* ws = L" \t\r\n";
    size_t a = s.find_first_not_of(ws);
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(ws);
    return s.substr(a, b - a + 1);
}

static bool IEquals(const std::wstring& a, const std::wstring& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (towupper(a[i]) != towupper(b[i])) return false;
    return true;
}

static bool IStartsWith(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    for (size_t i = 0; i < prefix.size(); ++i)
        if (towupper(s[i]) != towupper(prefix[i])) return false;
    return true;
}

static bool IsMatch(const std::wstring& handleName, const std::wstring& deviceTarget) {
    return IEquals(handleName, deviceTarget) || IStartsWith(handleName, deviceTarget + L"\\");
}

// ── elevation ─────────────────────────────────────────────
static bool IsElevated() {
    BOOL elevated = FALSE;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION te;
        DWORD size = sizeof(te);
        if (GetTokenInformation(token, TokenElevation, &te, sizeof(te), &size))
            elevated = te.TokenIsElevated;
        CloseHandle(token);
    }
    return elevated;
}

// Re-launch this exe elevated (verb "runas" → UAC prompt). Belt-and-suspenders: the
// embedded requireAdministrator manifest already forces elevation on launch, so this
// only matters for a manifest-less build.
static bool RelaunchElevated(int argc, wchar_t** argv) {
    wchar_t path[MAX_PATH];
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) return false;

    std::wstring params;
    for (int i = 1; i < argc; ++i) {
        if (!params.empty()) params += L" ";
        params += L"\"";
        params += argv[i];
        params += L"\"";
    }

    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = path;
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_NORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

// ── COM port enumeration (SetupAPI) ───────────────────────
struct ComPort {
    std::wstring name;      // "COM5"
    std::wstring friendly;  // "USB-SERIAL CH340 (COM5)"
};

static std::vector<ComPort> ListComPorts() {
    std::vector<ComPort> ports;
    HDEVINFO devs = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS_LOCAL, nullptr, nullptr, DIGCF_PRESENT);
    if (devs == INVALID_HANDLE_VALUE) return ports;

    SP_DEVINFO_DATA dev;
    dev.cbSize = sizeof(dev);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(devs, i, &dev); ++i) {
        // PortName ("COM5" / "LPT1") from the device's hardware registry key.
        wchar_t portName[32] = {0};
        HKEY key = SetupDiOpenDevRegKey(devs, &dev, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (key != INVALID_HANDLE_VALUE) {
            DWORD size = sizeof(portName), type = 0;
            RegQueryValueExW(key, L"PortName", nullptr, &type, reinterpret_cast<LPBYTE>(portName), &size);
            RegCloseKey(key);
        }
        if (_wcsnicmp(portName, L"COM", 3) != 0) continue;  // skip LPT and unnamed nodes

        wchar_t friendly[256] = {0};
        DWORD type = 0, size = 0;
        SetupDiGetDeviceRegistryPropertyW(devs, &dev, SPDRP_FRIENDLYNAME, &type,
                                          reinterpret_cast<PBYTE>(friendly), sizeof(friendly), &size);

        ComPort cp;
        cp.name = portName;
        cp.friendly = friendly[0] ? std::wstring(friendly) : std::wstring(portName);
        ports.push_back(cp);
    }
    SetupDiDestroyDeviceInfoList(devs);
    return ports;
}

// ── object name query (NtQueryObject) ─────────────────────
static bool QueryName(PFN_NtQueryObject NtQueryObject_, HANDLE handle, std::wstring& out) {
    ULONG len = 0x800;
    BYTE* buf = static_cast<BYTE*>(malloc(len));
    if (!buf) return false;

    ULONG ret = 0;
    LONG status = NtQueryObject_(handle, ObjectNameInformation, buf, len, &ret);
    if (status == STATUS_INFO_LENGTH_MISMATCH && ret > 0) {
        free(buf);
        len = ret;
        buf = static_cast<BYTE*>(malloc(len));
        if (!buf) return false;
        status = NtQueryObject_(handle, ObjectNameInformation, buf, len, &ret);
    }
    if (status != 0) { free(buf); return false; }

    UNICODE_STRING_T* us = reinterpret_cast<UNICODE_STRING_T*>(buf);
    if (us->Length == 0 || us->Buffer == nullptr) { free(buf); return false; }

    out.assign(us->Buffer, us->Length / sizeof(wchar_t));
    free(buf);
    return true;
}

// NtQueryObject(name) can block forever on a handle with pending synchronous I/O
// (e.g. a serial monitor mid-read), so run it on a throwaway thread with a deadline.
struct QueryNameCtx {
    PFN_NtQueryObject fn;
    HANDLE            handle;
    std::wstring      result;
    bool              ok;
};

static DWORD WINAPI QueryNameThreadProc(LPVOID param) {
    QueryNameCtx* ctx = static_cast<QueryNameCtx*>(param);
    ctx->ok = QueryName(ctx->fn, ctx->handle, ctx->result);
    return 0;
}

static bool QueryNameWithTimeout(PFN_NtQueryObject fn, HANDLE dup, DWORD timeoutMs, std::wstring& out) {
    QueryNameCtx* ctx = new QueryNameCtx{fn, dup, L"", false};
    HANDLE thread = CreateThread(nullptr, 0, QueryNameThreadProc, ctx, 0, nullptr);
    if (!thread) {
        bool ok = QueryName(fn, dup, out);
        CloseHandle(dup);
        delete ctx;
        return ok;
    }

    if (WaitForSingleObject(thread, timeoutMs) == WAIT_OBJECT_0) {
        bool ok = ctx->ok;
        out = ctx->result;
        CloseHandle(thread);
        CloseHandle(dup);
        delete ctx;
        return ok;
    }

    // Hung: leak this handle + thread + ctx rather than block the whole scan.
    return false;
}

// ── full-system handle enumeration ────────────────────────
static bool EnumerateHandles(PFN_NtQuerySystemInformation NtQuerySystemInformation_,
                             std::vector<SYSTEM_HANDLE_ENTRY_EX>& out) {
    ULONG len = 1u << 20;
    BYTE* buf = static_cast<BYTE*>(malloc(len));
    if (!buf) return false;

    ULONG ret = 0;
    LONG status;
    while ((status = NtQuerySystemInformation_(SystemExtendedHandleInformation, buf, len, &ret)) ==
           STATUS_INFO_LENGTH_MISMATCH) {
        free(buf);
        ULONG needed = ret + (1u << 16);
        ULONG doubled = len * 2;
        len = (needed > doubled) ? needed : doubled;
        buf = static_cast<BYTE*>(malloc(len));
        if (!buf) return false;
    }
    if (status != 0) { free(buf); return false; }

    ULONG_PTR count = *reinterpret_cast<ULONG_PTR*>(buf);  // header: NumberOfHandles, Reserved
    SYSTEM_HANDLE_ENTRY_EX* base =
        reinterpret_cast<SYSTEM_HANDLE_ENTRY_EX*>(buf + sizeof(ULONG_PTR) * 2);

    out.assign(base, base + count);
    free(buf);
    return true;
}

// ── core: who holds the device? ───────────────────────────
static std::set<DWORD> FindHolders(PFN_NtQuerySystemInformation qsi,
                                   PFN_NtQueryObject qo,
                                   const std::wstring& deviceTarget) {
    DWORD  me     = GetCurrentProcessId();
    HANDLE meProc = GetCurrentProcess();

    // Open a handle to a known file so we can learn the "File" object-type index
    // on this OS build (it is not a fixed constant), then only inspect File handles.
    wchar_t selfPath[MAX_PATH];
    DWORD n = GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
    const wchar_t* probePath = (n > 0 && n < MAX_PATH) ? selfPath : L"C:\\Windows\\System32\\ntdll.dll";
    HANDLE probe = CreateFileW(probePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, 0, nullptr);
    if (probe == INVALID_HANDLE_VALUE) probe = nullptr;

    std::vector<SYSTEM_HANDLE_ENTRY_EX> handles;
    if (!EnumerateHandles(qsi, handles)) {
        if (probe) CloseHandle(probe);
        throw std::runtime_error("NtQuerySystemInformation failed");
    }

    USHORT fileTypeIndex = 0;
    if (probe) {
        for (const auto& e : handles) {
            if (static_cast<DWORD>(e.UniqueProcessId) == me &&
                reinterpret_cast<HANDLE>(e.HandleValue) == probe) {
                fileTypeIndex = e.ObjectTypeIndex;
                break;
            }
        }
        CloseHandle(probe);
    }
    if (fileTypeIndex == 0)
        throw std::runtime_error("could not determine the File object-type index");

    std::set<DWORD>         holders;
    std::map<DWORD, HANDLE> procCache;
    for (const auto& e : handles) {
        if (e.ObjectTypeIndex != fileTypeIndex) continue;
        DWORD pid = static_cast<DWORD>(e.UniqueProcessId);
        if (pid == 0 || pid == 4 || pid == me) continue;
        if (holders.count(pid)) continue;  // one match per process is enough

        HANDLE proc;
        auto it = procCache.find(pid);
        if (it == procCache.end()) {
            proc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, pid);
            procCache[pid] = proc;
        } else {
            proc = it->second;
        }
        if (!proc) continue;

        HANDLE dup;
        if (!DuplicateHandle(proc, reinterpret_cast<HANDLE>(e.HandleValue), meProc, &dup, 0, FALSE,
                             DUPLICATE_SAME_ACCESS))
            continue;

        std::wstring name;
        if (QueryNameWithTimeout(qo, dup, 200, name) && IsMatch(name, deviceTarget))
            holders.insert(pid);
    }

    for (const auto& kv : procCache)
        if (kv.second) CloseHandle(kv.second);

    return holders;
}

// ── DOS device (COMx) → NT device path ────────────────────
static bool ResolveDosDevice(const std::wstring& port, std::wstring& out) {
    const DWORD chars = 4096;
    std::vector<wchar_t> buf(chars);
    DWORD r = QueryDosDeviceW(port.c_str(), buf.data(), chars);
    if (r == 0) return false;
    out = buf.data();  // first NUL-terminated target
    return true;
}

static std::wstring ProcessName(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return L"(unknown)";

    std::wstring name = L"(unknown)";
    wchar_t path[MAX_PATH];
    DWORD size = MAX_PATH;
    if (QueryFullProcessImageNameW(h, 0, path, &size)) {
        std::wstring full(path, size);
        size_t slash = full.find_last_of(L"\\/");
        name = (slash == std::wstring::npos) ? full : full.substr(slash + 1);
        if (name.size() > 4 && IEquals(name.substr(name.size() - 4), L".exe"))
            name = name.substr(0, name.size() - 4);
    }
    CloseHandle(h);
    return name;
}

static void EnableDebugPrivilege() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return;

    LUID luid;
    if (LookupPrivilegeValueW(nullptr, L"SeDebugPrivilege", &luid)) {
        TOKEN_PRIVILEGES tp;
        tp.PrivilegeCount = 1;
        tp.Privileges[0].Luid = luid;
        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
        AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    }
    CloseHandle(token);
}

static void Usage() {
    wprintf(L"kill-com-port [COMx] [-n|--dry-run] [-y|--yes]\n");
    wprintf(L"  Finds the process holding a serial port and terminates it (runs as Administrator).\n");
    wprintf(L"  With no COMx, lists every present COM port and lets you pick one.\n");
    wprintf(L"  -n  only report who holds the port, do not kill\n");
    wprintf(L"  -y  kill without the confirmation prompt\n");
    wprintf(L"  e.g.  kill-com-port            (pick from a list)\n");
    wprintf(L"        kill-com-port COM5 -n\n");
}

static void PressEnterToExit() {
    wprintf(L"\nPress Enter to exit . . . ");
    fflush(stdout);
    wchar_t tmp[8];
    (void)fgetws(tmp, 8, stdin);
}

// Interactive port picker. Returns 0 = selected (outPort set), 1 = no ports, 2 = cancelled.
static int SelectPort(std::wstring& outPort) {
    std::vector<ComPort> ports = ListComPorts();
    if (ports.empty()) {
        wprintf(L"No COM ports found. Plug in the device and try again.\n");
        return 1;
    }

    wprintf(L"Available COM ports:\n");
    for (size_t i = 0; i < ports.size(); ++i)
        wprintf(L"  [%u] %s\n", static_cast<unsigned>(i + 1), ports[i].friendly.c_str());

    for (;;) {
        wprintf(L"Select a port number (1-%u), or 'q' to quit: ", static_cast<unsigned>(ports.size()));
        fflush(stdout);
        wchar_t line[64] = {0};
        if (!fgetws(line, 64, stdin)) return 2;
        std::wstring sel = Trim(line);
        if (IEquals(sel, L"q")) return 2;
        if (!sel.empty()) {
            int idx = _wtoi(sel.c_str());
            if (idx >= 1 && static_cast<size_t>(idx) <= ports.size()) {
                outPort = ports[idx - 1].name;
                return 0;
            }
        }
        wprintf(L"  Invalid selection. Try again.\n");
    }
}

// Resolve → find holders → (list / dry-run / confirm / terminate). Returns process exit code.
static int RunCore(bool yes, bool dryRun, const std::wstring& port,
                   PFN_NtQuerySystemInformation qsi, PFN_NtQueryObject qo) {
    std::wstring target;
    if (!ResolveDosDevice(port, target)) {
        fwprintf(stderr, L"'%s' does not exist (QueryDosDevice failed). Is the device plugged in?\n",
                 port.c_str());
        return 1;
    }
    wprintf(L"%s -> %s\n", port.c_str(), target.c_str());

    std::set<DWORD> holders;
    try {
        holders = FindHolders(qsi, qo, target);
    } catch (const std::exception& ex) {
        fwprintf(stderr, L"Handle scan failed: %hs\n", ex.what());
        return 1;
    }

    if (holders.empty()) {
        wprintf(L"No user-space process is holding %s.\n", port.c_str());
        wprintf(L"It may already be free, or held only by a kernel driver (unplug/replug the device).\n");
        return 0;
    }

    wprintf(L"%s is held by:\n", port.c_str());
    for (DWORD pid : holders)
        wprintf(L"  PID %-6lu %s\n", pid, ProcessName(pid).c_str());

    if (dryRun) return 0;

    if (!yes) {
        wprintf(L"Terminate the process(es) above? [y/N] ");
        fflush(stdout);
        wchar_t line[64] = {0};
        if (!fgetws(line, 64, stdin)) { wprintf(L"Aborted.\n"); return 1; }
        if (!IEquals(Trim(line), L"y")) { wprintf(L"Aborted.\n"); return 1; }
    }

    int failed = 0;
    for (DWORD pid : holders) {
        HANDLE ph = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
        if (!ph) {
            wprintf(L"  PID %lu: cannot open (protected process)\n", pid);
            ++failed;
            continue;
        }
        BOOL ok = TerminateProcess(ph, 1);
        DWORD err = ok ? 0 : GetLastError();  // capture before CloseHandle overwrites it
        CloseHandle(ph);
        if (ok) {
            wprintf(L"  PID %lu: terminated\n", pid);
        } else {
            wprintf(L"  PID %lu: terminate failed (win32 %lu)\n", pid, err);
            ++failed;
        }
    }
    return failed == 0 ? 0 : 2;
}

// ── entry ─────────────────────────────────────────────────
int wmain(int argc, wchar_t** argv) {
    // Always run elevated. The embedded requireAdministrator manifest triggers UAC on
    // every launch; this is a fallback for a manifest-less build.
    if (!IsElevated()) {
        if (RelaunchElevated(argc, argv)) return 0;
        fwprintf(stderr, L"Administrator rights are required (UAC elevation was declined).\n");
        return 1;
    }

    std::vector<std::wstring> positional;
    bool yes = false, dryRun = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a == L"-y" || a == L"--yes") yes = true;
        else if (a == L"-n" || a == L"--dry-run") dryRun = true;
        else if (a == L"-h" || a == L"--help" || a == L"/?") { Usage(); return 0; }
        else positional.push_back(a);
    }
    if (positional.size() > 1) { Usage(); return 1; }

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    auto qsi = reinterpret_cast<PFN_NtQuerySystemInformation>(
        ntdll ? GetProcAddress(ntdll, "NtQuerySystemInformation") : nullptr);
    auto qo = reinterpret_cast<PFN_NtQueryObject>(
        ntdll ? GetProcAddress(ntdll, "NtQueryObject") : nullptr);
    if (!qsi || !qo) {
        fwprintf(stderr, L"Failed to resolve ntdll entry points.\n");
        return 1;
    }

    EnableDebugPrivilege();

    // No COMx argument → interactive picker over all present COM ports.
    bool interactive = positional.empty();
    std::wstring port;
    if (!interactive) {
        port = Trim(positional[0]);
        if (port.rfind(L"\\\\.\\", 0) == 0) port = port.substr(4);
        for (auto& c : port) c = static_cast<wchar_t>(towupper(c));
    } else {
        int sel = SelectPort(port);
        if (sel != 0) {
            PressEnterToExit();
            return sel == 1 ? 1 : 0;  // 1 = no ports, 2 = user cancelled
        }
    }

    int rc = RunCore(yes, dryRun, port, qsi, qo);

    if (interactive) PressEnterToExit();
    return rc;
}
