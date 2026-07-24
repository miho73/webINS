# kill-com-port

A small self-contained Windows utility that finds the process holding a serial
(`COMx`) port and terminates it — for when a stray program (usually the Arduino
IDE Serial Monitor, or a crashed instance) keeps the port locked and webINS
can't connect (the "semaphore timeout" / port-in-use failure).

It works like `Sysinternals handle.exe COMx` followed by `taskkill`, but as one
dependency-free binary: it enumerates every open handle in the system
(`NtQuerySystemInformation`), keeps the File handles, resolves each handle's NT
device name, and matches it against the device that `COMx` maps to
(`QueryDosDevice`). Name lookups run under a timeout so a serial handle stuck in
a blocking read can't hang the scan.

## Build

Requires the **.NET 8 SDK** (`dotnet --version` >= 8) on the build machine.
The *output* runs on any Windows x64 machine with no runtime installed.

```
cd tools/kill-com-port
dotnet publish -c Release
```

The single exe lands at:

```
tools/kill-com-port/bin/Release/net8.0/win-x64/publish/kill-com-port.exe
```

Copy that one file wherever you like.

## Usage

Must run **as Administrator** (it enumerates and terminates other processes).
The bundled manifest triggers the UAC elevation prompt automatically.

```
kill-com-port COM5            # show holder, then ask before killing
kill-com-port COM5 -n         # dry run: only report who holds it, kill nothing
kill-com-port COM5 -y         # kill without the confirmation prompt
```

Exit codes: `0` success / nothing to kill, `1` bad args or port not found or
aborted, `2` a termination failed.

## Caveats

- **Killing is a blunt tool.** If the holder is the Arduino IDE you lose unsaved
  work; if it is a system service you can destabilize Windows. Prefer just
  closing the app, or unplugging/replugging the USB device (that also frees it).
- Needs **administrator rights**; some protected processes still can't be opened
  even elevated (it will say so instead of killing them).
- The COM → device path mapping is driver-specific (CH340 / FTDI / CP210x differ);
  the tool resolves it at runtime, so no per-adapter configuration is needed.
- A freshly built, unsigned exe may trip SmartScreen/antivirus the first time.
- x64 only (matches the `win-x64` publish RID). Rebuild with `win-arm64` if needed.
