# NoTaskbarLint

Keeps every Windows 11 notification area icon visible on the taskbar, instead of letting them collect behind the **^** arrow.

Windows hides new tray icons by default. Some apps also count as new after every update, because their install path contains the version number, so their icons keep disappearing. NoTaskbarLint makes them visible again within about a second.

- One 30 KB program with nothing else to install
- Under 1 MB of RAM while idle (1.3 MB of private memory reserved)
- No polling: it sleeps until Windows reports a change, so it uses no CPU while idle
- No administrator rights and no network access

## Install

Download `notaskbarlint.exe` from the [latest release](https://github.com/jurney/winseelint/releases/latest) (64-bit Intel/AMD). Put it in a folder where it can stay, then run this from that folder:

```powershell
.\notaskbarlint.exe --install
```

It starts right away and at every sign-in. If you move the file, run `--install` again.

To stop it and remove it from sign-in:

```powershell
.\notaskbarlint.exe --uninstall
```

Then delete the file. Icons that are already visible stay visible.

Run it with no options to start it for the current session only.

## Tray icon

Click or right-click the NoTaskbarLint icon for its menu:

- **About** shows the version and a link to this page.
- **Quit** stops it until you next sign in. To stop it for good, use `--uninstall`.

## Good to know

- **Every icon is made visible,** including any you hid on purpose. There is no exceptions list. While it is running, turning an icon off in Settings turns it straight back on.
- **Windows 11 only.** Windows 10 stores this setting differently.
- **The setting is undocumented,** so a Windows update could change how it works. Tested on Windows 11 26H2 (build 26300).
- The program is not code-signed, so SmartScreen may warn you when you first run a downloaded copy.

## How it works

Explorer keeps one registry entry per icon under `HKCU\Control Panel\NotifyIconSettings`. An icon is always visible when its `IsPromoted` value is `1`. NoTaskbarLint waits for changes with `RegNotifyChangeKeyValue`, then sets `IsPromoted` to `1` on any entry where it is not. It never deletes entries. Explorer applies the change immediately.

`--install` adds a `NoTaskbarLint` value to `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`.

## Build

You need Visual Studio 2022 or its Build Tools, with the **Desktop development with C++** workload.

```powershell
.\build.cmd
```

The program is written to `build\notaskbarlint.exe`.

## License

[MIT](LICENSE)
