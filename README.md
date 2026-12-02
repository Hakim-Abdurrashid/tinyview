# Tinyview

![Tinyview plotting a sweep, with the definition of the trace under the pointer](docs/screenshot.png)

A live view of a tinySA Ultra spectrum analyzer. It plots power against
frequency, sets the start and stop frequencies and the resolution bandwidth
(RBW), and explains every part of itself: point at anything and wait a moment.
It runs on Windows, macOS and Linux.

## Download

Get the newest version from [Releases](https://github.com/Hakim-Abdurrashid/tinyview/releases/latest):

| System | File | Install |
|---|---|---|
| Windows 10 or 11, 64-bit | `Tinyview-windows-x64.zip` | Unzip it and open `tinyview.exe` in the `Tinyview` folder. |
| macOS 14.4 or later, Apple silicon or Intel | `Tinyview-macos.dmg` | Open it and drag Tinyview into Applications. |
| Linux, x86-64 | `Tinyview-linux-x86_64.AppImage` | Make it executable (`chmod +x`) and run it. |

- The downloads are not signed, so Windows and macOS ask before they open
  them the first time. On Windows choose **More info**, then **Run anyway**. On
  macOS open Tinyview once, then go to **System Settings > Privacy & Security**
  and choose **Open Anyway**.
- On Linux your account needs to be allowed to use USB serial ports: run
  `sudo usermod -aG dialout $USER` (the group is `uucp` on Arch), then log out
  and back in.
- Windows 10 and 11 and macOS need no driver for the tinySA.

## Use

Connect the tinySA with a USB cable that carries data, switch it on, and open
Tinyview.

- **Range:** type a start and a stop and press Enter. `88M`, `4.115 GHz`, and a
  plain number in the unit beside the box all work. Every change is read back
  from the tinySA before it is called set.
- **RBW:** the list shows how long a sweep of the present range would take with
  each choice.
- **Save CSV:** saves the sweep that is on the screen when you press it, in the
  desktop's own save dialog. See [Saved files](#saved-files).
- **Auto save:** sweeps over and over and saves every sweep as a CSV file of its
  own. See [Auto save](#auto-save).
- **Power axis:** fits itself to the trace, or stays where you set it. This
  only changes the picture, not the measurement.

| Key | Does |
|---|---|
| Space | Pause or resume |
| Ctrl+S (⌘S on a Mac) | Save the sweep as CSV |
| F | Auto save: show or hide its form |
| S | Type a start frequency |
| E | Type a stop frequency |
| R | Choose the RBW |
| A | Auto scale the power axis |
| T | Show the table of points |
| D | Definitions on or off |
| ? | List the shortcuts |
| Q | Quit |

## Saved files

One line for each measured point, in order from the start frequency to the stop
frequency. Each line is an ordered pair, the frequency in Hz and then the power
in dBm:

```csv
frequency(Hz),power(dBm)
3000000000,-88.5625
3002483296,-87.90625
```

- Frequencies are whole hertz, exactly as the tinySA reports them. Powers are
  exact too: the tinySA measures in steps of 1/32 dB.
- A point the tinySA had no reading for keeps its line, with nothing after the
  comma.
- The suggested name says when and what was measured, such as
  `2026-11-30_14-05-33_3GHz-4.115GHz_rbw-600kHz.csv`. The dialog opens in the
  folder saved to last, and the first time in Documents.
- Versions before 0.3.0 wrote the power first. The header always says which
  order a file has.

## Auto save

Press F or **Auto save**, fill in the form, and press **Start saving**.

| Box | What it sets |
|---|---|
| Start, stop | The range of every sweep. They start out as the range in use. |
| Step by a span of | Tick it to go through the range in steps. See [Steps](#steps). |
| RBW | The resolution bandwidth of every sweep, or Auto. |
| File name | The files are `name_1.csv`, `name_2.csv`, `name_3.csv`, and so on. |
| Folder | Where they are saved. **Browse…** opens the file explorer. |
| Number of CSV files | How many to make, or tick **Until I press Stop**. |

- The tinySA has to confirm the range and the RBW before anything is saved. Every
  file then holds one whole sweep measured with them after the run began.
- A file that is already there is never written over. The numbers go on after the
  highest one in the folder, and the form says where they will start.
- During a run the range, the RBW, and Pause are locked. If they are changed on
  the tinySA itself, they are set back, and sweeps of anything else are not saved.
- If the tinySA is unplugged or busy, the run waits and goes on when it is back.
- A sweep cut short by a touch on the tinySA's screen is not saved.
- If a file cannot be saved, for example because the disk is full, the run ends
  and says so. There is never half a file.
- Stop with the **Stop saving** button, or with F and then Enter. Quitting during
  a run asks first. The form remembers what the last run used.

### Steps

Tick **Step by a span of** to measure the range a span at a time. From 0.5 GHz to
5 GHz, by a span of 0.25 GHz, with 11 **CSV files for each step**, it makes

```
0_5GHz-0_75GHz_1.csv  to  0_5GHz-0_75GHz_11.csv
0_75GHz-1GHz_1.csv    to  0_75GHz-1GHz_11.csv
1GHz-1_25GHz_1.csv    to  1GHz-1_25GHz_11.csv
```

and so on up to `4_75GHz-5GHz_11.csv`, 198 files in all, and then ends by itself.

- Every file is named after the range it holds, with `_` for the decimal point. The
  first number is in the unit chosen for the start, the second in the unit chosen
  for the stop. The form shows the names before anything starts.
- If the span does not fit a whole number of times, the last step is narrower and
  ends at the stop.
- All files of a step are made before the next one begins, and neighboring steps
  share the point where they meet.
- With RBW on Auto the tinySA picks the filter again for every step. Choose one by
  hand if all steps should be measured alike.
- Every step's numbers go on after the highest one it already has in the folder.
- After an interruption the run goes on with the step it was in. To repeat only
  part of it, set the start and stop to that part.

## Good to know

- Only one program can use the tinySA at a time. While Tinyview is open, no
  other program can open it (tinySA-App, a serial terminal, a script), and the
  other way round.
- Tinyview asks for one sweep at a time and reads it when it is complete, so
  every picture is one whole sweep. When it closes, the tinySA goes back to
  sweeping on its own. If the cable is pulled out while Tinyview is open, the
  tinySA stays paused until Tinyview finds it again or it is resumed from its
  own menu.
- Averaging and max hold set on the tinySA itself start over with every sweep
  while Tinyview is open.
- Never connect a supply rail straight to the RF port. Its limits are +6 dBm
  and 5 V DC.

## Definitions

They are in `src/definitions.json`, one entry per term. An item in the window
names its entry with a `def` property. The tests fail when an entry is missing
or when any place in the window has none.

## Build

It needs Qt 6.12, and on Windows and macOS also Qt Serial Port.

On Linux, `bin/build` builds it, `bin/test` runs the tests (ten to fifteen
minutes, on an imitation tinySA and cut off from the desktop, so nothing needs
to be connected and nothing opens on the screen), `bin/check-device` checks
saving and auto save on the real tinySA (about a minute and a half, with
Tinyview closed), and `bin/install` installs it for the current user.

Linux talks to the tinySA through serial code of its own and asks the desktop
portal for its file dialogs. Windows and macOS use Qt Serial Port and their own
dialogs. `qmake CONFIG+=qserialport_link tests/tinyview_tests.pro` runs the
tests through the Qt Serial Port code on Linux.

[`.github/workflows/build.yml`](.github/workflows/build.yml) runs the tests on
Linux and macOS and packages Tinyview for all three systems. Pushing a tag such
as `v0.5.0` publishes the packages as a release.

Tinyview carries the font it is laid out in, Liberation Sans (`src/fonts`,
under the SIL Open Font License in `src/fonts/OFL.txt`), so its window looks
the same on every system.

The rules for talking to the tinySA come from its firmware source at the
version in use (`v1.4-140-g294ba13`) and from measurements on a tinySA Ultra,
hardware V0.4.5.1.1. They are noted where they matter, in `src/analyzer.cpp`
and `src/protocol.cpp`.
