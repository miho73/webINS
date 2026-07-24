# kill-com-port

A small self-contained Windows utility that finds the process holding a serial
(`COMx`) port and terminates it — for when a stray program (usually the Arduino
IDE Serial Monitor, or a crashed instance) keeps the port locked and webINS
can't connect (the "port already in use" / "semaphore timeout" failure).

Native **C++ / Win32** — no .NET runtime required to build **or** run.

## How it works

Unlike TCP ports, a serial (`COMx`) port has no built-in "who owns this?"
query. The tool enumerates every open handle in the system
(`NtQuerySystemInformation`), keeps the File handles, resolves each handle's NT
device name (`NtQueryObject`), and matches it against the device that `COMx`
maps to (`QueryDosDevice`) — the same technique Sysinternals' `handle.exe` uses.
Name lookups run under a timeout so a serial handle stuck in a blocking read
can't hang the scan.

## Build

Requires the **MSVC C++ toolchain** — Visual Studio 2022/2026 (or Build Tools)
with the **"Desktop development with C++"** workload. **No .NET SDK needed.**

Easiest — from any terminal in this folder:

```
build.bat
```

`build.bat` locates Visual Studio via `vswhere`, loads the x64 build
environment, and compiles a single static-CRT (`/MT`) native exe with the
`requireAdministrator` manifest embedded. Output:

```
tools/kill-com-port/kill-com-port.exe
```

Alternatives:

- From an **"x64 Native Tools Command Prompt for VS"**:

  ```
  cl /nologo /std:c++17 /EHsc /O2 /MT /W4 /DUNICODE /D_UNICODE kill-com-port.cpp /Fe:kill-com-port.exe /link /SUBSYSTEM:CONSOLE /MANIFEST:EMBED /MANIFESTUAC:"level='requireAdministrator' uiAccess='false'" advapi32.lib
  ```

- With **CMake**:

  ```
  cmake -B build -A x64
  cmake --build build --config Release
  ```

The resulting exe is ~200 KB, statically linked (no VC++ redistributable), and
runs on any Windows x64 machine.

## Usage

Always runs **as Administrator** — the embedded `requireAdministrator` manifest
triggers the UAC prompt on every launch (and the exe self-elevates as a fallback).
**Double-click the exe** for the interactive picker.

```
kill-com-port                 # list every COM port, pick one, then ask before killing
kill-com-port -n              # same picker, but only report the holder (dry run)
kill-com-port COM5            # target a port directly, skipping the picker
kill-com-port COM5 -y         # target COM5 and kill without the confirmation prompt
```

With no `COMx` argument the tool lists all present COM ports (with friendly names
such as `USB-SERIAL CH340 (COM5)`) and lets you choose by number.

Exit codes: `0` success / nothing to kill, `1` bad args or port not found or
aborted, `2` a termination failed.

## Caveats

- **Killing is a blunt tool.** Prefer just closing the app (Arduino IDE / Serial
  Monitor), or unplugging/replugging the USB device — that also frees the port.
- Needs **administrator rights**; some protected processes still can't be opened
  even elevated (it will say so instead of killing them).
- The COM → device path mapping is driver-specific (CH340 / FTDI / CP210x differ);
  the tool resolves it at runtime, so no per-adapter configuration is needed.
- A freshly built, unsigned exe may trip SmartScreen/antivirus the first time.
- x64 only. For ARM64, build from an ARM64 VS command prompt (or CMake `-A ARM64`).
