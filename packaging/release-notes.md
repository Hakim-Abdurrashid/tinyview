Tinyview now runs on Windows and macOS as well as Linux.

| System | Download |
|---|---|
| Windows 10 or 11, 64-bit | `Tinyview-windows-x64.zip`: unzip it and open `tinyview.exe` |
| macOS MACOS_MIN or later, Apple silicon or Intel | `Tinyview-macos.dmg`: drag Tinyview into Applications |
| Linux x86-64 (Ubuntu 22.04, Debian 12, Fedora 36 or newer) | `Tinyview-linux-x86_64.AppImage`: `chmod +x` it and run it |

The downloads are not signed. The first time, Windows asks you to confirm
(**More info**, then **Run anyway**), and on macOS you allow it in **System
Settings > Privacy & Security > Open Anyway**. On Linux, add your account to the
`dialout` group (`uucp` on Arch) so it may open the tinySA's USB port.

What changed:

- Windows and macOS talk to the tinySA through Qt Serial Port and use their
  own save and folder dialogs. On a Mac, the Save shortcut is ⌘S.
- On Linux nothing changed in how it measures. When the account may not open
  the USB port, the message now says how to fix it.
- The save dialog opens in Documents the first time.
