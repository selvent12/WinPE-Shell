# WinPE-Shell

A lightweight desktop shell for **Windows PE** (WinPE / WinRE based images, Windows 11 24H2/25H2/26H2, x64): desktop,
taskbar, Start menu and notification area, plus a companion utility for what a recovery environment usually lacks:
a shutdown dialog, a Display window (multi-monitor, live scale, brightness), a network switch that keeps the network
**off until you turn it on**, a volume icon and system information.

WinPE-Shell is a fork of the shell part of [PExplorer](https://github.com/slorelee/PExplorer) (WinXShell shell part,
by slorelee), itself based on the ReactOS Explorer. It is built entirely from source with the Microsoft build tools;
no prebuilt third-party binaries are used.

> Status (v0.1.4; this version was tested in VMware only, the hardware below with v0.1.3 and older): works in our own WinPE build (VMware; real hardware: AMD GPU with two monitors, Realtek Ethernet,
> laptops with Intel 12th gen and Core Ultra CPUs; Wi-Fi tested in a VM with a USB Wi-Fi adapter). No fixed
> folder: every program finds its configuration and logs next to its own exe (`<exe dir>\config`, `<exe dir>\logs`).

![Start menu, Windows 11 look](docs/img/startmenu-win11.jpg)

| All apps | Search | Shut down menu |
|---|---|---|
| ![All apps](docs/img/startmenu-win11-allapps.jpg) | ![Search](docs/img/startmenu-win11-search.jpg) | ![Shut down](docs/img/startmenu-win11-shutdown.jpg) |

Screenshots: WinPE 26H2 in a VM at 150 % scale (`"style": "win11"`, the right column title comes from
`win7.title`); desktop background: a CC0 / public domain photo.

## 1. Components

| Component | Path | Output | What it does |
|---|---|---|---|
| Shell | `src/` | `WinPE-Shell.exe` | Desktop, taskbar, Start menu, tray, desktop context menu |
| UI utility | `ui/` | `WinPE-ShellUI.exe` | Shutdown dialog, Display window + live scale, network ON/OFF + Wi-Fi, volume icon, `ms-settings:` handler |
| WinPE helpers | `winpe/` | `WinPE-ShellStart.exe`, `DisplayLayout.dll`, 2 scripts | Startup launcher + shell watchdog, display layout at boot, system information |
| Test tools | `tools/test/` | `DlgTest`, `ShellStress`, `ShellDump`, `DpiTest` | Checks inside a test VM (optional) |

## 2. Features

### Shell (`WinPE-Shell.exe`)
- Desktop with icons, wallpaper or solid colour, the standard shell view menus (View, Sort by, Refresh, Paste, New).
- Desktop that works like the Windows one: icons can be moved by drag (right drag: Move / Copy / Create shortcuts
  here; Ctrl copies, Alt makes shortcuts), files dropped from a file manager or onto a desktop folder / the Recycle
  Bin, New > Folder / Text Document renames the new item at once where the menu was opened, F2, copy / paste, Delete.
  Icon positions are kept across a refresh (F5) and a shell restart, one layout for each display scale and screen
  size (in the registry, so in RAM in WinPE). Icon spacing follows the real icon size and label font, also after the
  icon size is changed in the View menu or with Ctrl+Shift+1..4.
- Taskbar with Start button, quick launch, task buttons, notification area and clock.
- Task buttons as in Windows 11: the windows of one program are **grouped** on one button (`JS_TASKBAR.group_buttons`,
  default on; a second pill marks a group), **previews** of the windows above the button on hover (thumbnails, a list
  when they do not fit; click = switch, "x" or middle click = close; `JS_TASKBAR.previews`; a program that does not answer
  within 150 ms shows its icon instead), **middle click** on a button starts a new instance of the program (only programs
  on the WinPE drive, not installers, consoles or programs that need arguments). A group button has no "x". Files dragged over a task button bring its window to the front; files dropped
  on the quick launch bar are **pinned** there.
- Wallpaper on **every monitor** (the other monitors get the picture drawn for their size), reloaded when it is changed
  (`SPI_SETDESKWALLPAPER`, fit from `HKCU\Control Panel\Desktop`). The desktop **View** settings (icon size, auto
  arrange, align to grid, show icons) are kept across a shell restart. No Win+L (no session to lock in WinPE).
- **Windows 11 look** (`JS_TASKBAR.style = "win11"`): icon-only task buttons with rounded hover / active backgrounds
  and a running indicator, Windows logo Start button, Segoe UI clock, icons left (default) or centered.
- Start menu: classic cascading menu, or a two-column menu (`win7` / `win11` look) with pinned programs, All Programs
  tree, search (Enter without a match runs the text), configurable right column, Shut down + Restart menu, and
  programs found **at run time** in folders on the boot stick (`extra_folders`).
- Desktop context menu (each entry configurable / hideable): Display settings, Personalize, System properties, Open command window
  here, Restart shell, Restart..., Shut down... Alt+F4 on the desktop opens the shutdown dialog.
- Folder windows can be handed to a third-party file manager (for example Explorer++).
- System DPI aware; "Restart shell" exits with code `0x7F04` so a launcher's watchdog can tell it from a crash.
- Optional "x" on the hovered task button to close that window (`JS_TASKBAR.task_close_button`).
- "Show desktop" strip at the right end of the taskbar (as in Windows 7-11).
- Pinned programs defined at run time, also for programs added after the build (boot stick): Start menu right click
  "Pin to Start" / "Pin to taskbar", kept in a pins file (`JS_STARTMENU.pins_file`).

### UI utility (`WinPE-ShellUI.exe`)

| Command | What it does |
|---|---|
| `WinPE-ShellUI shutdown\|restart [/dryrun]` | Shutdown dialog: semi-opaque overlay on every monitor, Restart / Shut down; Esc or a click outside cancels |
| `WinPE-ShellUI open display [/select N]` | Display window |
| `WinPE-ShellUI open network` | Network window |
| `WinPE-ShellUI open sysinfo` | System information (pluggable: a command line in `winpe-shellui.ini`) |
| `WinPE-ShellUI uri <uri>` | Handler for `ms-settings:` and `ms-availablenetworks:` |
| `WinPE-ShellUI net on\|off\|toggle\|status [/quiet] [/boot]` | Network control |
| `WinPE-ShellUI tray-net` | Network icon in the tray |
| `WinPE-ShellUI tray-vol` | Volume icon in the tray |
| `WinPE-ShellUI scale <percent> [/norestart]` | Live display scale on every display (restarts the shell if it changed) |
| `WinPE-ShellUI calendar` | Calendar above the clock: time, long date, month view (Esc or a click elsewhere closes it) |
| `WinPE-ShellUI snip [/now]` | Snipping tool: New (rectangular / full-screen snip), Save As (PNG, JPEG, BMP), Copy; the snip goes to the clipboard. `/now` = snip at once (Print Screen) |
| `WinPE-ShellUI dim <20..100>` | Dims the screen when its brightness cannot be set (no WMI panel / DDC/CI): gamma ramp of the display driver (no extra memory), else a click-through dimming layer (without DWM it costs 4 bytes of RAM per pixel while the screen is dimmed: about 8 MB for 1920x1080, 33 MB for 3840x2160). `100` ends it. The Display window's brightness row uses it for such monitors |
| `WinPE-ShellUI tray-bat` | Battery icon in the tray (charge, charging / plugged in / time left; menu "On battery, turn off screen after"); on battery the screen turns off after 15 min and the disks after 30 min; the Windows battery icon is hidden while it runs; ends at once on a PC without a battery |
| `WinPE-ShellUI agent` | Start-up step, runs in the background: hot keys **Win+A** (Quick settings) and **Win+V** (clipboard history); keeps the clipboard history (text and pictures, last 25, pictures 96 MB in all, in memory only; items marked private by password managers are not kept); applies the settings kept on the boot stick (time zone, touchpad, personalization); the X: RAM drive deletes **without the Recycle Bin** (deleting there is final, after the confirmation) |
| `WinPE-ShellUI quick` | **Quick settings** flyout (Win+A): Network on/off, Display, Touchpad, On-screen keyboard, Date & time, Clipboard tiles; brightness and volume sliders, output device, battery |
| `WinPE-ShellUI clipboard` | **Clipboard history** (Win+V): newest first; click or Enter pastes into the window that had the focus, Delete / "x" removes, "Clear all" |
| `WinPE-ShellUI touchpad` | **Mouse & touchpad**: cursor speed, sensitivity, taps, two-finger scroll, scrolling direction, pinch zoom, active with a mouse; mouse pointer speed and primary button |
| `WinPE-ShellUI datetime [sync [server]]` | **Date & time**: time zone, daylight saving, set by hand, **Sync now** (SNTP, default `time.windows.com`); also from the calendar ("Date and time settings"). `datetime sync` without a window (rc 0 = synchronized) |
| `WinPE-ShellUI personalize` | **Personalize**: background picture and fit (fill, tile, center), app mode light / dark |
| `WinPE-ShellUI openwith <file>` | **Open with** (the Windows 11 dialog does not run in WinPE): the programs registered for the extension, then those of the Start menu and desktop, Browse...; "Always use this app" makes it the default for the extension (HKCU, this boot). The image registers it as the file verb "Open with..." and as the Debugger of `OpenWith.exe` (Image File Execution Options), so files without a program open it too: Windows runs `OpenWith.exe "<file>"`, or `OpenWith.exe -Embedding` as the COM server of their open verb (a double click), which the utility then serves |
| `WinPE-ShellUI net ip <adapter> show\|dhcp\|static ...` | Manual IP / DNS from the command line (see Network) |
| `WinPE-ShellUI bitlocker [X:] [/check]` | Unlocks BitLocker drives: locked drives, password, 48-digit recovery key or a key file (.BEK, "Key file..."); shows which of these unlock the selected drive and the recovery key ID (the one listed in the Microsoft account / company portal; drives encrypted by Windows itself have TPM + recovery key, and the TPM does not unlock in WinPE). BitLocker WMI through PowerShell; the secret goes on standard input, never on a command line or into a log. `/check` = only if a drive is locked (start-up step) |

**Display window**: monitors drawn by their real position; Extend / Duplicate / only display N; per display
resolution, refresh rate, orientation, main display; every change with a 15 s "Keep changes?" countdown and automatic
revert; brightness for laptop panels (WMI) and external monitors (DDC/CI, `dxva2.dll`); **live scale** from 100 % up to
the largest scale every display accepts, the same on all displays (the shell is system DPI aware), re-applied after a
layout change or a revert; "Save as default". Works with the Basic Display Adapter.

**Network** (for images where the network stays off until the user turns it on): `net off /boot` makes sure the
image starts OFF (adapters disabled, no IPv4 address) without making the desktop wait for slow services: whatever is
still stopping is finished and verified by a background `net off /finish`. Services that must not run before the user
turns the network on (`Dnscache`, the Wi-Fi services `WlanSvc` / `Wcmsvc`) stay disabled at boot (`bootDisabled=`):
`net on` switches them to demand start, `net off` back to disabled. `net on` installs drivers for adapters without one,
starts the services in order, `wpeutil InitializeNetwork`, waits for a DHCP lease and checks DNS; `net off`
disconnects, stops the services and disables the adapters, then verifies that no address and no service is left.
Tray icon (off / turning on / connected), network window with adapters, IP, DNS and a Wi-Fi list (WPA2/WPA3-Personal
through a temporary profile that is never stored). A state left behind by a killed process is reset.

**Manual IP / DNS**, as the Windows "Internet Protocol Version 4 (TCP/IPv4) Properties": the network window lists the
adapters (status, IPv4 address, automatic / manual settings, DNS servers); Properties... (or a double click) opens the
dialog: automatic or manual address, subnet mask, default gateway, preferred / alternate DNS server, and Advanced...
(several addresses, gateways with metric, interface metric, ordered DNS list, DNS suffix). The checks and questions of
Windows (loopback, multicast, host part all 0 / 1, gateway outside the subnet, address in use, APIPA, conflict after
applying). "Keep these settings on the boot stick" stores them in `<stick>\MyPE\config\network.ini` (one section per
MAC address); `net on` applies them again. Command line:
`net ip <index|MAC|name> show|dhcp|static <ip>/<prefix>[,...] [gw=<gw>[:metric]] [dns=a,b|auto] [metric=auto|N] [suffix=x] [/save] [/quiet]`
(rc 2 usage, 5 adapter not found, 8 invalid, 4 busy, 9 not applied, 10 address conflict).
`net on` starts the firewall before the adapters; if it cannot be started, the exit code is 11 and a warning is shown.

**Settings kept on the boot stick** (see "Boot stick" in section 4), each window has a "Keep
these settings on the boot stick" box: `MyPE\config\network.ini`, `touchpad.ini`, `datetime.ini`, `personalize.ini`,
and the picture as `MyPE\config\wallpaper.jpg` / `.bmp`.

**Dark mode**: `[ui] theme=dark|light` in `winpe-shellui.ini` (Personalize > app mode), otherwise the Windows choice
`AppsUseLightTheme`; the windows of the utility (network, IP properties, display, date & time, touchpad, personalize,
BitLocker) follow it.

**Volume icon**: level / mute icon of the default playback device, volume window (slider, Mute, Mixer), menu (Mute,
Volume mixer, Sound settings); follows device changes and live scale changes.

### WinPE helpers (`winpe/`)
- **`WinPE-ShellStart.exe`** (C, no console): the only `winpeshl.ini` entry. Runs `wpeinit`, then the steps of
  `<exe dir>\config\startup.ini` `[run]` (`wait|`, `nowait|`, `wait<seconds>|` = wait at most that long), then starts
  the shell and restarts it when it exits. Crashes: at most 4 starts in 60 s, then a rescue command prompt; requested
  restarts (exit codes `0x7F04` / `0x7F05`) have their own, larger limit. A hung shell (its taskbar window does not
  answer for about 2 minutes) is ended with `0x7F06` and restarted like a crash. Log: `<exe dir>\logs\startup.log`.
  The scripts use the folder above their `bin\` (`<base>\config`, `<base>\logs`, `<base>\WinPE-ShellUI.exe`).
- **`DisplayLayout.dll`** (C#, P/Invoke only) + **`Set-DisplayLayout.ps1`**: at boot, waits for the GPU driver, sets
  Extend mode, the native resolution / refresh of every monitor, the main display and positions from `display.json`,
  falls back to one monitor on the Basic Display Adapter, then applies the default scale live (`WinPE-ShellUI scale`). A
  `display.json` on the boot stick overrides the scale: `-StickMarker` (default `MyPE\mype-stick`, the same file as
  `extra_folders_marker`) marks the stick, `-StickConfig` (default `MyPE\config\display.json`) is the file read there;
  `-StickMarker ''` turns this off.
- **`Show-SystemInfo.ps1`**: read-only system report (system, firmware / Secure Boot, CPU, memory modules, graphics,
  disks and volumes, network adapters) shown in Notepad; used as `sysinfo=` in `winpe-shellui.ini`.

## 3. Build

Requirements: Windows 10/11 x64, **Visual Studio 2022 Build Tools** with *Desktop development with C++* (MSVC v143)
and the **Windows 11 SDK 10.0.26100**. No NuGet, vcpkg, CMake or network access during the build.

```powershell
git clone https://github.com/selvent12/WinPE-Shell.git
cd WinPE-Shell
.\build.ps1                        # shell + UI utility
.\build.ps1 -TestTools             # + test tools
.\build.ps1 -VsPath D:\BuildTools  # if vswhere cannot find Build Tools
```
Output: `out\shell\WinPE-Shell.exe`, `out\ui\WinPE-ShellUI.exe`, `out\winpe\` (WinPE-ShellStart.exe, DisplayLayout.dll built with the
Windows .NET Framework 4 `csc.exe`, the two scripts), `out\test\*.exe`, logs and `out\build-sha256.csv` (SHA256 and
PE machine of every binary). The shell treats the x64 truncation warnings (C4311/C4312/C4302/C4244/C4267/C4090) as
errors; the UI utility builds with `/W4 /WX`. MSVC binaries are not bit-for-bit reproducible across machines: if you
keep an allowlist of hashes, re-approve after each build.

CI: `.github/workflows/build.yml` runs the same `build.ps1 -TestTools` on a GitHub Windows runner (preinstalled
VS 2022 + Windows SDK, read-only token, no extra downloads) and uploads the binaries with `build-sha256.csv`.
Releases: a tag `v*` runs `.github/workflows/release.yml`, which builds the same way and attaches
`WinPE-Shell-<tag>-x64.zip` (+ `.sha256`) and `build-sha256.csv` to a GitHub release.

## 4. Configuration

### Shell: `WinPE-Shell.jcfg` (JSON next to `WinPE-Shell.exe`)
```json
{
  "JS_FILEEXPLORER": { "3rd_filename": "X:\\Program Files\\Explorer++\\Explorer++.exe",
                       "3rd_open_arguments": "\"%s\"" },
  "JS_DESKTOP": { "bkcolor": [30, 34, 48], "wallpaperstyle": 0,
                  "wallpaper": [ "*:\\MyPE\\config\\wallpaper.jpg", "X:\\MyPE\\wallpaper.jpg" ],
                  "menu": { "display":  { "command": "X:\\Tools\\WinPE-ShellUI.exe", "parameters": "open display" },
                            "sysprops": { "command": "X:\\Tools\\WinPE-ShellUI.exe", "parameters": "open sysinfo" },
                            "cmdhere":  { "hide": true } } },
  "JS_TASKBAR": { "theme": "dark", "style": "win11", "align": "left", "height": 48, "smallicon": 32,
                  "bkcolor": [32, 32, 32] },
  "JS_STARTMENU": {
    "style": "win11",
    "extra_folders": [ "*:\\MyPE\\Programs" ],
    "extra_folders_marker": "MyPE\\mype-stick",
    "commands": { "reboot":   { "command": "X:\\Tools\\WinPE-ShellUI.exe", "parameters": "restart" },
                  "shutdown": { "command": "X:\\Tools\\WinPE-ShellUI.exe", "parameters": "shutdown" } },
    "win7": { "title": "WinPE", "pinned": [ "Command Prompt" ],
              "right": [ { "text": "This PC", "command": "::explorer" }, {}, { "text": "Run...", "command": "::run" } ],
              "width_left": 300, "width_right": 200, "height": 520 }
  }
}
```
- **Boot stick** (`*:\` paths, settings kept on the stick, `Set-DisplayLayout.ps1`): what is read from it runs with the
  rights of the shell (SYSTEM), so a drive counts as the boot stick only when it has the marker file
  (`MyPE\mype-stick`) **and** is removable, on an external bus (USB, SD, MMC, FireWire) or the drive WinPE was started
  from (`PEBootRamdiskSourceDrive`). Files reached through a junction or symbolic link are ignored. An internal disk
  with the same file is not accepted. An empty marker (`""`) drops only the marker file, not the rule about the drive.
  Test VMs with the files on a virtual hard disk: `WPS_STICK_ALLOW_FIXED=1` in `[env]` of `startup.ini`.
- `JS_FILEEXPLORER.3rd_filename`: program for folder windows; `3rd_open_arguments`: its arguments, `%s` = folder (put
  into quotes when needed), `%%` = a percent sign. Folders opened from the desktop use `JS_DESKTOP.3rd_open_arguments`
  if it is set, otherwise the same arguments. `hook_GetShellWindow` no longer exists (ignored).
- `JS_DESKTOP.wallpaper`: one BMP/JPG path, or a list of candidates - the first existing file wins. `*:\` = that file
  on the boot stick, with the marker `wallpaper_marker` (default: `JS_STARTMENU.extra_folders_marker`), so
  a picture on the boot stick replaces the default without a new image; the internal disk is never used.
  `wallpaperstyle`: 0 = stretched to the screen. `winpe\New-Wallpaper.ps1` draws a default (`-Style hills`: sky,
  clouds, green hills; `-Style dark`), own drawing, no third-party picture.
- `JS_DESKTOP.menu.<key>` (`display`, `sysprops`, `cmdhere`, `restartshell`, `restart`, `shutdown`): `command`,
  `parameters`, `text`, `hide`. URI commands are started with the protocol class.
- `JS_TASKBAR.style`: `"classic"` (default) or `"win11"`; `align` (win11): `"left"` (default) or `"center"`;
  `smallicon` as a number = icon size (96 DPI). Values are case-insensitive and read once at start.
- `JS_TASKBAR.clock_command` `{ "command", "parameters" }`: run on a click on the clock (e.g. `WinPE-ShellUI.exe
  calendar`); without it a double click opens the Date and Time panel.
- `JS_HOTKEY.printscreen` `{ "command", "parameters" }`: Print Screen runs it (e.g. `WinPE-ShellUI.exe snip /now`);
  the key is registered only when a command is set.
- `JS_TASKBAR.task_close_button` (default `false`): an "x" in the corner of the hovered task button closes the window.
- `JS_TASKBAR.visible` (default `true`): `false` = no taskbar (same as `notaskbar: true`, the name WinXShell uses).
- `JS_TASKBAR.disable_showdesktop` (default `false`): no Win+D and no "show desktop" quick launch button.
- `JS_NOTIFYAREA.hide_toggle_button` (default `false`): no button for the hidden notification icons.
- `JS_NOTIFYCLOCK.visible` (default `true`): `false` = no clock.
- `JS_NOTIFYAREA.hide_showdesktop_button` (default `false`): no "show desktop" strip right of the clock.
- `JS_QUICKLAUNCH.visible` (default `true`): `false` = no quick launch bar (and so no taskbar pins).
- `JS_STARTMENU.start_icon`: `"empty"`, or the path of an `.ico` file drawn instead of the Windows logo.
- `JS_STARTMENU.pins_file`: list of ini files, `*:\` = the drive with `extra_folders_marker` (the boot stick), e.g.
  `[ "*:\MyPE\config\pins.ini", "X:\MyPE\config\pins.ini" ]`. Read: the first existing file. Written by the
  Start menu's "Pin to ..." (right click on a program): the first file whose folder exists or can be made, so pins
  made with the stick present stay on the stick (a new file starts as a copy of the one read so far). Sections
  `[start]` (added to the left column) and `[taskbar]` (shortcuts in the quick launch folder, made at shell start):
  one entry per line, a name as in All Programs (`Folder\Name`) or a file path (`*:\` allowed).
- `JS_DESKTOP.restart_on_resolution_change` (default `true`): when the main display's resolution changes (Display
  window, or a program that switches the mode itself), the shell restarts after 2 s so desktop and taskbar icons are
  redrawn at the new size.
- `JS_STARTMENU.style`: `"classic"` (default), `"win7"` (two columns) or `"win11"` (same menu, Windows 11 look:
  search on top, rounded corners, floating, centered with `align: center`).
  - `win7.pinned`: left column (names as in All Programs, `Folder\\Name`); default = shortcuts directly in Programs.
  - `win7.right`: right column, `{}` = separator; special commands `::explorer`, `::run`, `::restart`, `::shutdown`.
  - `norestart`, `noshutdown`, `norun` hide entries; `norun` (or the NoRun policy) also turns off Win+R and commands
    typed into the search box. Keys: Ctrl+Esc, Esc, arrows, Enter, Left/Right.
  - `extra_folders`: folders read at run time and merged into Programs (`*:\` = that folder on the
    boot stick; scanned on a background thread). Only launchable files (`.lnk .exe .url .msc .bat .cmd`), hidden files
    skipped. `extra_folders_marker`: a `*:\` pattern only matches drives that contain this file (the boot stick), so the
    internal disk of the PC being examined cannot add Start menu entries.

### UI utility: `winpe-shellui.ini` (UTF-16, `<exe dir>\config\winpe-shellui.ini`, former name `mypeui.ini` still read; log `<exe dir>\logs\winpe-shellui.log`)
```ini
[features]
display=enabled           ; enabled = built-in window, empty = "not available yet", other = command line to run
network=enabled
sysinfo=<command line>    ; e.g. a PowerShell script that shows system information

[network]
mode=manual               ; manual | full-off | noNicKeepTcpip
onServices=BFE,MpsSvc,nsi,Dhcp,Dnscache,NlaSvc,lmhosts,LanmanWorkstation,Wcmsvc,WlanSvc
offServices=WlanSvc,Wcmsvc,LanmanWorkstation,lmhosts,NlaSvc,Dhcp
bootDisabled=Dnscache,WlanSvc,Wcmsvc  ; Start=4 in the image; "net on" -> demand start, "net off" -> disabled again
waitSeconds=60            ; "net on": longest wait for a DHCP lease
dnsTestName=
```
`bootDisabled` services that refuse to be stopped (Dnscache) are accepted as still running after `net off`; all other
`offServices` must be stopped for "OFF verified".
Links handed to a configured command are passed as one quoted argument; links with quotes or control characters are
refused. Network intent is kept in `HKLM\SOFTWARE\WinPE-Shell\Network` (`State`) in the RAM registry.

## 5. Using it in a WinPE image
All files below are **Microsoft files from the ADK or from the matching `install.wim`**; nothing third-party is needed.

### Minimal set (tested)
The smallest set of parts found to work, added by hand to a mounted WinPE image (offline). Tested 2026-12-10 in a VM on
a **clean** WinPE (`boot.wim` index 2 of the Windows 11 ISO 26300.9457) with `install.wim` of the **same** build:
desktop, taskbar, Start menu, tray, clock menu, Adjust date/time, Quick settings, Display, Network, Open with, the
Open/Save dialog, Personalize, shutdown dialog, `start ms-settings:display`, Notepad, Regedit and Task Manager work.
Take every Windows file from `install.wim` of the same build as the WinPE image; mixing builds breaks it.

> **A working Desktop Window Manager (DWM) is needed for all the options.** WinPE has no DWM, and this set does
> not add one. Without it the windows keep the classic frames, and drivers for real graphics cards (WDDM) can leave
> no display at all. In the test, the VMware SVGA driver gave a black screen, so the test VM uses the Basic Display
> driver at its default resolution. Copying the DWM files of `install.wim` is not enough: `dwm.exe` then crashes in a loop
> (`dwmcore.dll`, `0x8007007F`, a missing function). Each crash opens a new session, and the mouse stops working.
> Making DWM work is up to whoever builds the WinPE image. WinPE-Shell does not provide it. Without DWM the shell
> runs, but with the limits above.

**Files of WinPE-Shell** (`<dir>` = folder of the UI utility, e.g. `X:\WinPE-Shell`)

| File | Notes |
|---|---|
| `X:\Program Files\WinPE-Shell\WinPE-Shell.exe` + `WinPE-Shell.jcfg` | the shell; `.jcfg`: `JS_TASKBAR` `win11`, `JS_STARTMENU` `win11`, optional `JS_FILEEXPLORER.3rd_filename` (file manager) |
| `<dir>\WinPE-ShellUI.exe`, `<dir>\WinPE-ShellStart.exe` | UI utility, start-up launcher |
| `<dir>\config\winpe-shellui.ini` (UTF-16): `display=enabled`, `network=enabled`, `[network] mode=manual` | without it the Display / Network windows only say "not available" |
| `<dir>\config\startup.ini` (UTF-16): `wpeinit`, `[run]` `tray-vol`, `tray-bat`, `agent`, `tray-net`, `[shell]` | start-up steps, keys `1`..`64` run in order |
| `<dir>\bin\Set-DisplayLayout.ps1`, `Show-SystemInfo.ps1`, `DisplayLayout.dll` | optional, need PowerShell (see Dependencies) |
| `Windows\System32\winpeshl.ini`: `[LaunchApps]` `%SYSTEMDRIVE%\<dir>\WinPE-ShellStart.exe` | without a running `winpeshl` entry WinPE reboots |
| Start menu shortcuts in `ProgramData\Microsoft\Windows\Start Menu\Programs` | Command Prompt, Regedit, Notepad, Task Manager, Network (`WinPE-ShellUI.exe open network`), Display (`open display`), Snipping Tool (`snip`) |

**Windows files from `install.wim`** (each was missing in the clean image)

| Files | Why |
|---|---|
| `System32\ieframe.dll`, **`MLANG.dll`** (+ `en-US\*.mui`) | ShellExecute of a URL protocol: without `ieframe` "module not found"; without `MLANG` (loaded on demand) it **hangs** and the handler never starts |
| `Windows\SystemResources\*.mun` of every binary in the image | Windows 11 keeps icons and dialogs there: without them the Open/Save dialog crashes and MMC fails |
| `Fonts\segoeui.ttf`, `SegUIVar.ttf`, `SegoeIcons.ttf` | WinPE has Segoe UI only in italic / bold / light: **all text was italic**; the Windows 11 icon font |
| `System32\timedate.cpl` (+ `.mui`) | Adjust date/time in the clock menu |
| `System32\themeservice.dll`, `themeui.dll` (+ `.mui`), `Resources\Themes\aero.theme`, `Resources\Themes\aero\shell\NormalColor\shellstyle.dll` (+ `.mui`) | the Themes service that applies `aero.msstyles` (WinPE has the style, not the service); controls are drawn in the Windows 11 style |
| `Windows\Cursors\*` named in `aero.theme` | WinPE has no `Cursors` folder: once the theme is applied the pointer is invisible without them |
| **not** `dwm.exe`, `uDWM.dll`, `dwmcore.dll`, `dxgi.dll`, `d3d11.dll`, `dcomp.dll`, ... | see the DWM note above |

**Registry** (offline: `SOFTWARE`, `SYSTEM`, `DEFAULT` hives of the image)

| Key / value | Why |
|---|---|
| `SOFTWARE\Microsoft\Windows NT\CurrentVersion\Fonts`: the three fonts above | register the fonts |
| `SOFTWARE\Classes\CLSID` copied from `install.wim` (backup/restore privileges, no ACL change) | WinPE keeps only part of the COM classes: `ms-settings:` ended with "Class not registered" |
| `SOFTWARE\Classes\ms-settings`, `ms-availablenetworks` (`URL Protocol`) `\shell\open\command` = `"<dir>\WinPE-ShellUI.exe" uri "%1"` | Windows Settings links open the UI utility |
| `SOFTWARE\Classes\*\shell\WinPE-OpenWith\command` = `"<dir>\WinPE-ShellUI.exe" openwith "%1"`; `Image File Execution Options\OpenWith.exe` `Debugger` = `"<dir>\WinPE-ShellUI.exe" openwith` | the Windows 11 Open with dialog ends at once in WinPE |
| `SYSTEM\ControlSet001\Services\Themes` from `install.wim`; `SYSTEM\Setup\AllowStart\Themes`; `Themes` added to `SOFTWARE\...\Svchost` `netsvcs` | the Themes service may start in WinPE |
| `SOFTWARE\Microsoft\Windows\CurrentVersion\Themes` from `install.wim`; `HKU\.DEFAULT\...\CurrentVersion\Themes`: `CurrentTheme` = `X:\Windows\Resources\Themes\aero.theme`, `InstallVisualStyle` = `%ResourceDir%\Themes\Aero\Aero.msstyles`, `InstallVisualStyleColor` = `NormalColor`, `InstallVisualStyleSize` = `NormalSize`, `SetupVersion` = `10` | the theme to apply |
| `HKU\.DEFAULT\...\Explorer\Advanced`: `Hidden=2`, `ShowSuperHidden=0`, `HideFileExt=0` | the shell runs as SYSTEM; no hidden files on the desktop |

**Optional**
- Folder windows: a file manager such as Explorer++ in `JS_FILEEXPLORER.3rd_filename` (`"3rd_open_arguments": "\"%s\""`);
  the native folder window hangs in WinPE.
- Drivers: `Add-WindowsDriver` on the mounted image only stages them (Device Manager problem 18). Install them at start-up
  with a `startup.ini` step, e.g.
  `1=wait600|cmd.exe /d /c for %f in (X:\Windows\INF\oem*.inf) do drvload.exe "%f"`.
  Graphics drivers need DWM (see above).
- PowerShell (WinPE-WMI, NetFx, Scripting, PowerShell): `Set-DisplayLayout.ps1` as a start-up step, `Show-SystemInfo.ps1`.

Not covered: audio, Wi-Fi (see Dependencies) and a working DWM.

### Dependencies

| Needed by | WinPE optional components (ADK `WinPE_OCs`) | Files / services (from `install.wim` unless in WinPE already) |
|---|---|---|
| Shell (`WinPE-Shell.exe`) | none | `shell32`, `comctl32` v6, `shlwapi`, `uxtheme`, `dwmapi`, `msimg32` (in WinPE); the **`Windows\SystemResources\*.mun`** of every binary in the image (Windows 11 keeps system icons there: without them the Open/Save dialog crashes and MMC fails); the `en-US\*.mui` of every added file |
| Folder windows (optional) | none | a file manager such as Explorer++ (`JS_FILEEXPLORER.3rd_filename`); the native folder window hangs in WinPE |
| UI utility (`WinPE-ShellUI.exe`) | WinPE-WMI (brightness of laptop panels, `root\wmi`) | `iphlpapi`, `setupapi`, `cfgmgr32`, `newdev`, `dnsapi`, `wpeutil`, `drvload` (in WinPE); `dxva2.dll` (DDC/CI brightness of external monitors, loaded at run time); `ieframe.dll` + `MLANG.dll` and the `Classes\CLSID` of `install.wim` (ShellExecute of `ms-settings:`, see the quick start) |
| Network window / Wi-Fi | (WinRE base: networking present) | network services `BFE MpsSvc nsi Dhcp Dnscache NlaSvc lmhosts LanmanWorkstation`; Wi-Fi: `WlanSvc` (depends on `nativewifip`, `RpcSs`, `Ndisuio`, `wcmsvc`), `Wcmsvc` (`wcmsvc.dll`, `wcmapi.dll`, `wcmcsp.dll`; in its **own** svchost group - sharing WlanSvc's froze WinPE), `wlanapi.dll` (loaded at run time), `nwifi.sys`, WLAN profile / security DLLs; the `Control\NetworkSetup2\Filters` keys of the Native WiFi filters (without them NativeWifiP does not start and there is no WLAN interface); NIC / Wi-Fi drivers (the in-box ones from `install.wim` load in WinPE; some newer vendor drivers do not) |
| Volume icon | none | Core Audio (`AudioSrv`, `AudioEndpointBuilder`, `mmdevapi.dll`, `audioses.dll`), the in-box audio driver packages (`hdaudbus`, `hdaudio`, `ks`, `wdmaudio`, `usbaudio2`, ...), optional `SndVol.exe` (mixer) and `mmsys.cpl` (Sound panel) |
| Agent, Quick settings, Date & time, Personalize | none | `comdlg32` (picture dialog), `ws2_32` (SNTP), `dwmapi` (dark title bars, optional); on-screen keyboard tile: `osk.exe`, `OskSupport.dll`, `en-US\osk.exe.mui` (not in WinPE: from `install.wim`) |
| Live display scale | none | `user32` DisplayConfig (in WinPE); the shell's manifest is system DPI aware |
| `WinPE-ShellStart.exe` | none | `wpeinit` (in WinPE); `cmd.exe` as the rescue prompt |
| `Set-DisplayLayout.ps1` + `DisplayLayout.dll` | WinPE-WMI, WinPE-NetFx, WinPE-Scripting, WinPE-PowerShell | .NET Framework 4 (`Add-Type` of the DLL) |
| `Show-SystemInfo.ps1` | WinPE-WMI, WinPE-NetFx, WinPE-Scripting, WinPE-PowerShell, WinPE-StorageWMI, WinPE-SecureBootCmdlets | `notepad.exe` to show the report |

- **Files**: `WinPE-Shell.exe` + `WinPE-Shell.jcfg` (any folder, e.g. `X:\Program Files\WinPE-Shell`);
  `WinPE-ShellUI.exe` and `WinPE-ShellStart.exe` in one folder `<dir>` with `<dir>\config\` (`winpe-shellui.ini`,
  `startup.ini`, `display.json`) and `<dir>\logs\` (created at run time); the scripts and `DisplayLayout.dll` in
  `<dir>\bin\`.
- **Registry** (offline): `Classes\ms-settings` and `ms-availablenetworks` -> `"<dir>\WinPE-ShellUI.exe" uri "%1"`; remove
  leftover `DesktopBackground\Shell\*` verbs; Open with: `Classes\*\shell\WinPE-OpenWith\command` ->
  `"<dir>\WinPE-ShellUI.exe" openwith "%1"`, the native `*\shellex\ContextMenuHandlers\Open With` removed, and
  `Image File Execution Options\OpenWith.exe` `Debugger` = `"<dir>\WinPE-ShellUI.exe" openwith` (the protected
  `Unknown\shell\openas` key is not changed; no Windows file is replaced); per-user settings in `HKU\.DEFAULT` (the shell runs as SYSTEM); network
  off by default (`EnableNetwork=false` in `Unattend.xml`, services on demand, `Dnscache`, `WlanSvc` and `Wcmsvc`
  disabled at boot).
- **Startup**: `winpeshl.ini` starts one long-running launcher that runs `wpeinit`, the startup steps (`net off /boot`,
  `tray-net`, `tray-vol`, a display layout script) and then starts and watches the shell (restart on exit; treat exit
  code `0x7F04` as a requested restart). If the last program in `winpeshl.ini` exits, WinPE reboots.
- **DPI**: `LogPixels` is read at session start only, but the per-monitor scale can be changed live
  (`WinPE-ShellUI scale`); processes started afterwards get the new DPI, so a shell restart draws the taskbar sharp.
- The Windows 11 `explorer.exe` cannot be the WinPE shell (its taskbar needs AppX/XAML and a real logon session).

## 6. Changes compared with upstream
Base: PExplorer branch `WinXShell_shellpart` @ `5f8b886` (2018-08-19). Releases: **v0.1.0** = 01-16,
**v0.1.1** = 01-19, **v0.1.2** = 01-21, **v0.1.3** = 01-22, **v0.1.4** = 01-23 (see [Releases](https://github.com/selvent12/WinPE-Shell/releases)).
- **01-06** VS 2022 (v143) + Windows 11 SDK; no `-install` (no `Winlogon\Shell` write); no `Run`/`RunOnce` processing;
  no `wsock32`; empty / not-ready drives as empty folders; x64 clean (truncation warnings are errors).
- **07** Desktop context menu (Display settings, System properties, Open command window here, Restart shell, Restart,
  Shut down); "Restart shell" = clean exit with an 8 s guard.
- **08** Two-column Start menu (`win7`) + `extra_folders` (background scan).
- **09** Windows 11 look (`JS_TASKBAR.style = "win11"`, `align`; `JS_STARTMENU.style = "win11"`).
- **10** System DPI aware manifest; live display scale in the utility.
- **11** One scale on all displays (smallest maximum), re-applied after a layout change.
- **12** Review fixes: icons without a C: drive, classic look not DPI-scaled twice, exit code `0x7F04` for a requested
  restart, centered layout without flicker, narrow screens, `start_icon: "empty"` in win11 style, repaint only on a
  foreground change, thread-safe `extra_folders` at exit, case-insensitive values, `WINPESHELL_FEATURES=` marker string;
  utility: one restart per Apply, brightness worker with its own target list, URI checks, stale network state reset,
  volume icon.
- **13** `extra_folders_marker` (boot stick only); volume icon: icon size follows live scale changes, the slider
  follows outside volume changes, logging limited, stale audio enumerator re-created.
- **14** WinPE helpers moved here from the image builder: startup launcher / watchdog, display layout, system
  information (`winpe/`, built by `build.ps1`).
- **15** Names: `WinPE-Shell.exe` (+ `WinPE-Shell.jcfg`, `WinXShell.jcfg` still read), `WinPE-ShellUI.exe`,
  `WinPE-ShellStart.exe`; configuration and logs relative to the exe folder; registry key
  `HKLM\SOFTWARE\WinPE-Shell\Network`; window classes / mutexes `WinPE-Shell.*`; wallpaper list.
- **16** Public release preparation: neutral internal names (`ShellStress`, `ShellDump`, `WPS_*` identifiers), the
  boot-stick paths of `Set-DisplayLayout.ps1` as parameters, current screenshots, release workflow.
- **17** Fixes from a test on real hardware: calendar on a clock click, snipping tool + Print Screen, shell restart
  after a resolution change, the Display window scrolls when it does not fit the screen (low resolution).
- **18** Fixes and options taken over from the later PExplorer `WinXShell` branch (rewritten here, no Lua): quick
  launch rescanned only when its folder changed (was every second), Start menu guard for an empty / scrolled list,
  tray icons of version 4 and later; the secure CRT functions were silently mapped to the unbounded ones (`_MS_VER`
  typo in the ReactOS code) - fixed, and the remaining unbounded string copies replaced; hang detection in the
  watchdog; task "x" button, `visible` / `disable_showdesktop` / `hide_toggle_button` / clock `visible` options;
  `dim` (screen dimming) and `bitlocker` (unlock) in the utility; "show desktop" strip, Start button picture from an
  `.ico` file, quick launch `visible`, run-time pins (Start menu / taskbar, pins file on the boot stick), `tray-bat`;
  BitLocker key information (protectors, recovery key ID) and unlock with a key file (.BEK).
- **19** Review fixes and Wi-Fi (v0.1.1): the BitLocker key information is read without blocking and with a 60 s
  limit; the snipping tool checks every GDI step and frees partial captures; the `GetShellWindow` hook is off by
  default, restores the page protection and flushes the instruction cache; `net off /boot` no longer makes the desktop
  wait (with a Wi-Fi adapter it took 60 s) - background `net off /finish`, a second stop pass for a manual `net off`,
  Wi-Fi services disabled at boot (`bootDisabled`) and still verified.
- **20** Laptops (v0.1.2): desktop icon spacing from the real icon size and label font (it was the system default,
  too wide at high scale); one battery icon (the Windows one is hidden while `tray-bat` runs); on battery the screen
  turns off after 15 min (menu "On battery, turn off screen after") and the disks after 30 min, no dimming; no false
  "charging" when the charge state is unknown; the snipping tool fails cleanly when the capture fails; the pins file is
  written to a temporary file and then replaced.
- **21** Desktop like Windows (v0.1.2): the shell view ignores icon drags when it is not hosted by Explorer, so the
  shell starts them; a drop on an empty place moves only the icons (right drag: Move / Copy / Create shortcuts here,
  Ctrl / Alt copy or make shortcuts), any other drop goes to Windows (folders, Recycle Bin, other programs); the
  desktop accepts dropped files again (drop target registered on its list); icon positions kept across a refresh and
  a shell restart (scale or resolution change), one layout for each icon cell and screen size; New > ... renames the
  new item at once (the menu has the view as its site) and places it where the menu was opened;
  `IShellBrowser::GetViewStateStream`; a shell restart waits while icons are dragged; review fixes (equal labels,
  menu and drop target cleanup).
- **22** Explorer-like features (v0.1.3): manual IP / DNS like the TCP/IPv4 Properties of Windows (network
  window); taskbar grouping, window previews, middle click (new instance) and drag & drop onto task buttons; wallpaper
  on every monitor, Personalize in the desktop menu, desktop View settings kept across a shell restart; no Win+L;
  `WinPE-ShellUI` agent (Win+A Quick settings, Win+V clipboard history, settings of the boot stick applied at start,
  X: without Recycle Bin), touchpad / mouse settings, date & time (time zones, SNTP sync), Personalize (picture, fit,
  light / dark mode, kept on the stick), Open with, dark mode of the utility windows. Audit fixes: clipboard pictures
  validated and limited (96 MB, items marked private not kept), SNTP answers checked (connected socket, echoed nonce,
  unsynchronized servers refused), previews never wait more than 150 ms for a busy program, the stick wallpaper fit
  applied once the desktop exists, Open with keeps the arguments of the registered command, IP check continues after
  an accepted question, no "x" on group buttons, middle click limited to programs on the WinPE drive. Files without a
  program open the Open with dialog (OpenWith.exe Debugger + its COM class served by the utility); icon spacing
  follows an icon size change made in the View menu (the view changes it through `IListView`, without a message).
- **23** Security and stability review of the whole code (v0.1.4): the internal disk of the PC can no longer pass as the boot
  stick; programs and DLLs started by full path or from System32 only; control flow guard, ASLR and DEP in all three
  programs; no function hook in shell32 any more; firewall before the network adapters; messages of other programs
  (tray, app bar, clipboard, settings URIs) checked before use; an invalid `WinPE-Shell.jcfg` falls back to the defaults;
  programs that do not answer no longer block the taskbar; leaks of icons, bitmaps and shell folders closed; monitors
  left of the main one in Win+D; "show only on N", scale and layout restored when display changes are reverted; three
  and more monitors in `Set-DisplayLayout.ps1`; many smaller fixes (see the git history).

## 7. License and credits
- Shell (`src/`): GNU LGPL 2.1 or later, as the upstream sources. Descends from the **ReactOS Explorer** (Copyright the
  ReactOS project and Martin Fuchs) and **PExplorer / WinXShell shell part** by slorelee
  (https://github.com/slorelee/PExplorer, branch `WinXShell_shellpart`, commit `5f8b886f`, full history kept here).
- `src/vendor/json.*`: Copyright (c) 2013 Jeff Weinstein, MIT License (`src/vendor/LICENSE`).
- UI utility (`ui/`), WinPE helpers (`winpe/`), test tools, build scripts and documentation: selvent12, GNU LGPL 2.1
  or later.
- The utility's features were designed from public documentation and observed behaviour; no code from closed-source
  shells was used. "Windows" is a trademark of Microsoft Corporation; this project is not affiliated with Microsoft,
  ReactOS or the authors of WinXShell.

Full text: [LICENSE](LICENSE).
