using System.Diagnostics;
using System.Runtime.InteropServices;

namespace KillComPort;

// Finds and (optionally) terminates the process holding a given COM port on Windows.
//
// Why this is not a one-liner: unlike TCP ports, a serial (COMx) port has no built-in
// "who owns this?" query. We must enumerate every open handle in the system, keep the
// File handles, resolve each handle's device name, and match it against the NT device
// path that COMx maps to. This is the same technique Sysinternals' `handle.exe` uses.
internal static class Program
{
    // ---------- native ----------
    [DllImport("ntdll.dll")]
    private static extern int NtQuerySystemInformation(int infoClass, IntPtr info, int infoLength, out int returnLength);

    [DllImport("ntdll.dll")]
    private static extern int NtQueryObject(IntPtr handle, int infoClass, IntPtr info, int infoLength, out int returnLength);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern int QueryDosDevice(string deviceName, IntPtr targetPath, int max);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DuplicateHandle(IntPtr srcProc, IntPtr srcHandle, IntPtr dstProc, out IntPtr dstHandle, uint access, bool inherit, uint options);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool CloseHandle(IntPtr handle);

    [DllImport("kernel32.dll")]
    private static extern IntPtr GetCurrentProcess();

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool TerminateProcess(IntPtr proc, uint exitCode);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateFile(string name, uint access, uint share, IntPtr sa, uint disposition, uint flags, IntPtr template);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool OpenProcessToken(IntPtr proc, uint access, out IntPtr token);

    [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool LookupPrivilegeValue(string? system, string name, out LUID luid);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool AdjustTokenPrivileges(IntPtr token, bool disableAll, ref TOKEN_PRIVILEGES state, int len, IntPtr prev, IntPtr retLen);

    [StructLayout(LayoutKind.Sequential)]
    private struct LUID { public uint Low; public int High; }

    [StructLayout(LayoutKind.Sequential)]
    private struct LUID_AND_ATTRIBUTES { public LUID Luid; public uint Attributes; }

    [StructLayout(LayoutKind.Sequential)]
    private struct TOKEN_PRIVILEGES { public uint Count; public LUID_AND_ATTRIBUTES Privilege; }

    // SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX (x64)
    [StructLayout(LayoutKind.Sequential)]
    private struct HandleEntry
    {
        public IntPtr Object;
        public IntPtr ProcessId;
        public IntPtr Handle;
        public uint GrantedAccess;
        public ushort CreatorBackTraceIndex;
        public ushort ObjectTypeIndex;
        public uint HandleAttributes;
        public uint Reserved;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct UNICODE_STRING { public ushort Length; public ushort MaximumLength; public IntPtr Buffer; }

    private const int SystemExtendedHandleInformation = 0x40;
    private const int ObjectNameInformation = 1;
    private const int STATUS_INFO_LENGTH_MISMATCH = unchecked((int)0xC0000004);
    private const uint PROCESS_DUP_HANDLE = 0x0040;
    private const uint PROCESS_TERMINATE = 0x0001;
    private const uint DUPLICATE_SAME_ACCESS = 0x0002;
    private const uint GENERIC_READ = 0x80000000;
    private const uint FILE_SHARE_READ = 0x1, FILE_SHARE_WRITE = 0x2;
    private const uint OPEN_EXISTING = 3;
    private const uint SE_PRIVILEGE_ENABLED = 0x2;
    private const uint TOKEN_ADJUST_PRIVILEGES = 0x20, TOKEN_QUERY = 0x8;
    private static readonly IntPtr INVALID_HANDLE_VALUE = new(-1);

    // ---------- entry ----------
    private static int Main(string[] args)
    {
        var positional = new List<string>();
        bool yes = false, dryRun = false;
        foreach (var a in args)
        {
            if (a is "-y" or "--yes") yes = true;
            else if (a is "-n" or "--dry-run") dryRun = true;
            else if (a is "-h" or "--help" or "/?") { Usage(); return 0; }
            else positional.Add(a);
        }

        if (positional.Count != 1) { Usage(); return 1; }

        // Accept COM5, com5, \\.\COM5
        string port = positional[0].Trim();
        if (port.StartsWith(@"\\.\", StringComparison.Ordinal)) port = port[4..];
        port = port.ToUpperInvariant();

        EnableDebugPrivilege();

        string? target = ResolveDosDevice(port);
        if (target is null)
        {
            Console.Error.WriteLine($"'{port}' does not exist (QueryDosDevice failed). Is the device plugged in?");
            return 1;
        }
        Console.WriteLine($"{port} -> {target}");

        HashSet<int> holders;
        try { holders = FindHolders(target); }
        catch (Exception ex) { Console.Error.WriteLine($"Handle scan failed: {ex.Message}"); return 1; }

        if (holders.Count == 0)
        {
            Console.WriteLine($"No user-space process is holding {port}.");
            Console.WriteLine("It may already be free, or held only by a kernel driver (unplug/replug the device).");
            return 0;
        }

        Console.WriteLine($"{port} is held by:");
        foreach (int pid in holders)
            Console.WriteLine($"  PID {pid,-6} {ProcessName(pid)}");

        if (dryRun) return 0;

        if (!yes)
        {
            Console.Write("Terminate the process(es) above? [y/N] ");
            string? answer = Console.ReadLine();
            if (!string.Equals(answer?.Trim(), "y", StringComparison.OrdinalIgnoreCase))
            {
                Console.WriteLine("Aborted.");
                return 1;
            }
        }

        int failed = 0;
        foreach (int pid in holders)
        {
            IntPtr ph = OpenProcess(PROCESS_TERMINATE, false, pid);
            if (ph == IntPtr.Zero)
            {
                Console.WriteLine($"  PID {pid}: cannot open (run elevated / protected process)");
                failed++;
                continue;
            }
            bool ok = TerminateProcess(ph, 1);
            int err = ok ? 0 : Marshal.GetLastWin32Error(); // capture before CloseHandle overwrites it
            CloseHandle(ph);
            Console.WriteLine($"  PID {pid}: {(ok ? "terminated" : $"terminate failed (win32 {err})")}");
            if (!ok) failed++;
        }
        return failed == 0 ? 0 : 2;
    }

    private static void Usage()
    {
        Console.WriteLine("kill-com-port <COMx> [-n|--dry-run] [-y|--yes]");
        Console.WriteLine("  Finds the process holding a serial port and terminates it (must run as Administrator).");
        Console.WriteLine("  -n  only report who holds the port, do not kill");
        Console.WriteLine("  -y  kill without the confirmation prompt");
        Console.WriteLine("  e.g.  kill-com-port COM5 -n");
    }

    // ---------- core ----------
    private static HashSet<int> FindHolders(string deviceTarget)
    {
        int me = Environment.ProcessId;
        IntPtr meProc = GetCurrentProcess();

        // Open a handle to a known file so we can learn the "File" object-type index
        // on this OS build (it is not a fixed constant), then only inspect File handles.
        IntPtr probe = CreateFile(Environment.ProcessPath ?? "C:\\Windows\\System32\\ntdll.dll",
            GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, IntPtr.Zero, OPEN_EXISTING, 0, IntPtr.Zero);
        if (probe == INVALID_HANDLE_VALUE) probe = IntPtr.Zero;

        List<HandleEntry> handles = EnumerateHandles();

        ushort fileTypeIndex = 0;
        if (probe != IntPtr.Zero)
        {
            foreach (var e in handles)
                if ((int)e.ProcessId == me && e.Handle == probe) { fileTypeIndex = e.ObjectTypeIndex; break; }
            CloseHandle(probe);
        }
        if (fileTypeIndex == 0)
            throw new InvalidOperationException("could not determine the File object-type index");

        var holders = new HashSet<int>();
        var procCache = new Dictionary<int, IntPtr>();
        try
        {
            foreach (var e in handles)
            {
                if (e.ObjectTypeIndex != fileTypeIndex) continue;
                int pid = (int)e.ProcessId;
                if (pid is 0 or 4 || pid == me) continue;
                if (holders.Contains(pid)) continue; // one match per process is enough

                if (!procCache.TryGetValue(pid, out IntPtr proc))
                {
                    proc = OpenProcess(PROCESS_DUP_HANDLE, false, pid);
                    procCache[pid] = proc;
                }
                if (proc == IntPtr.Zero) continue;

                if (!DuplicateHandle(proc, e.Handle, meProc, out IntPtr dup, 0, false, DUPLICATE_SAME_ACCESS))
                    continue;

                string? name = QueryNameWithTimeout(dup, 200);
                if (name != null && IsMatch(name, deviceTarget))
                    holders.Add(pid);
            }
        }
        finally
        {
            foreach (IntPtr p in procCache.Values)
                if (p != IntPtr.Zero) CloseHandle(p);
        }
        return holders;
    }

    private static bool IsMatch(string handleName, string deviceTarget) =>
        handleName.Equals(deviceTarget, StringComparison.OrdinalIgnoreCase) ||
        handleName.StartsWith(deviceTarget + "\\", StringComparison.OrdinalIgnoreCase);

    private static List<HandleEntry> EnumerateHandles()
    {
        int len = 1 << 20;
        IntPtr buf = Marshal.AllocHGlobal(len);
        try
        {
            int status;
            while ((status = NtQuerySystemInformation(SystemExtendedHandleInformation, buf, len, out int ret)) == STATUS_INFO_LENGTH_MISMATCH)
            {
                Marshal.FreeHGlobal(buf);
                len = Math.Max(ret + (1 << 16), len * 2);
                buf = Marshal.AllocHGlobal(len);
            }
            if (status != 0)
                throw new InvalidOperationException($"NtQuerySystemInformation status 0x{status:X8}");

            long count = Marshal.ReadIntPtr(buf).ToInt64(); // header: NumberOfHandles, Reserved
            IntPtr basePtr = buf + IntPtr.Size * 2;
            int entrySize = Marshal.SizeOf<HandleEntry>();

            var list = new List<HandleEntry>((int)Math.Min(count, int.MaxValue));
            for (long i = 0; i < count; i++)
                list.Add(Marshal.PtrToStructure<HandleEntry>(IntPtr.Add(basePtr, (int)(i * entrySize))));
            return list;
        }
        finally { Marshal.FreeHGlobal(buf); }
    }

    // NtQueryObject(name) can block forever on a handle with pending synchronous I/O
    // (e.g. a serial monitor mid-read), so run it on a throwaway thread with a deadline.
    private static string? QueryNameWithTimeout(IntPtr dup, int timeoutMs)
    {
        string? result = null;
        var t = new Thread(() => result = QueryName(dup)) { IsBackground = true };
        t.Start();
        if (t.Join(timeoutMs))
        {
            CloseHandle(dup);
            return result;
        }
        // Hung: leak this handle + thread rather than block the whole scan.
        return null;
    }

    private static string? QueryName(IntPtr handle)
    {
        int len = 0x800;
        IntPtr buf = Marshal.AllocHGlobal(len);
        try
        {
            int status = NtQueryObject(handle, ObjectNameInformation, buf, len, out int ret);
            if (status == STATUS_INFO_LENGTH_MISMATCH && ret > 0)
            {
                Marshal.FreeHGlobal(buf);
                len = ret;
                buf = Marshal.AllocHGlobal(len);
                status = NtQueryObject(handle, ObjectNameInformation, buf, len, out ret);
            }
            if (status != 0) return null;

            var us = Marshal.PtrToStructure<UNICODE_STRING>(buf);
            if (us.Length == 0 || us.Buffer == IntPtr.Zero) return null;
            return Marshal.PtrToStringUni(us.Buffer, us.Length / 2);
        }
        catch { return null; }
        finally { Marshal.FreeHGlobal(buf); }
    }

    private static string? ResolveDosDevice(string port)
    {
        const int chars = 4096;
        IntPtr buf = Marshal.AllocHGlobal(chars * 2);
        try
        {
            int r = QueryDosDevice(port, buf, chars);
            return r == 0 ? null : Marshal.PtrToStringUni(buf); // first NUL-terminated target
        }
        finally { Marshal.FreeHGlobal(buf); }
    }

    private static string ProcessName(int pid)
    {
        try { return Process.GetProcessById(pid).ProcessName; }
        catch { return "(unknown)"; }
    }

    private static void EnableDebugPrivilege()
    {
        try
        {
            if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, out IntPtr token))
                return;
            try
            {
                if (!LookupPrivilegeValue(null, "SeDebugPrivilege", out LUID luid)) return;
                var tp = new TOKEN_PRIVILEGES
                {
                    Count = 1,
                    Privilege = new LUID_AND_ATTRIBUTES { Luid = luid, Attributes = SE_PRIVILEGE_ENABLED },
                };
                AdjustTokenPrivileges(token, false, ref tp, 0, IntPtr.Zero, IntPtr.Zero);
            }
            finally { CloseHandle(token); }
        }
        catch { /* best effort */ }
    }
}
