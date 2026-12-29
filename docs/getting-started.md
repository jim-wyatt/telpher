# Getting started

This guide takes you from "I found this on GitHub" to a Tab5 that shows a `tab5 >` prompt.
You need a command line and an editor you like; you don't need to have flashed
an embedded device before. Plan for about an hour, most of it downloads.

What you will do: install Espressif's build tools, **build** the firmware (turn the C source
into a program for the Tab5's chip) and **flash** it (write that program into the Tab5's
flash memory over USB). Nothing here needs a soldering iron or opening the Tab5.

Words you will meet, once each:

| Word | Meaning |
|---|---|
| firmware | the program stored in the Tab5. This repository is the source of it |
| flash | the Tab5's permanent memory (16 MB), and the act of writing to it |
| ESP32-P4 | the Tab5's main chip. It is made by Espressif |
| ESP-IDF | Espressif's development kit: compiler, build tool `idf.py`, libraries. This project needs version **6.1.1** |
| SSH | the standard way to log in to another computer over a network |
| WireGuard | a VPN: an encrypted tunnel to a network you own. Its server here is called the **hub** |

## 1. What you need

- **M5Stack Tab5.** Check the sticker on its back for the display: this firmware has been
  tested on the **ST7121** version only (M5Stack has sold three: ILI9881C, ST7123 and ST7121).
  Others may work; if you try one, an issue telling how it went helps everybody.
- **Tab5 Keyboard**, the keyboard accessory. The firmware has no on-screen keyboard.
  Without it you can only type from your computer over USB (inside `idf.py monitor`).
- **A USB-C cable that carries data.** Many cables only charge: then the computer never shows a
  port, and nothing below works. If in doubt, use the cable of a phone or a hard disk that you
  know can transfer files.
- **A computer** with several gigabytes of free disk and an internet connection. Linux is tested;
  macOS and Windows follow Espressif's documentation and have not been tried with this project.
- Later, to use it: a computer you can reach with **SSH**, and optionally a **WireGuard hub**.
  You can do the whole installation without them.

## 2. Install ESP-IDF v6.1.1

Pick one route. Espressif's own guide is the authority for each:
[Get Started for the ESP32-P4, v6.1.1](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/index.html).
It must be version **6.1.1**: the project asks for 6.1 or newer, and has only been built with 6.1.1.

### Route A: VS Code

1. Install [Visual Studio Code](https://code.visualstudio.com/), then the **ESP-IDF** extension
   (extensions view, `Ctrl+Shift+X`, search "ESP-IDF" by Espressif).
2. Open the command palette (`Ctrl+Shift+P`, on macOS `Shift+⌘+P`) and run
   **ESP-IDF: Open ESP-IDF Installation Manager**. In the installer choose a *custom* installation
   and version **v6.1.1**. ("Easy" installs the latest release, which may be newer.)
3. Run **ESP-IDF: Select Current ESP-IDF Version** and pick v6.1.1, then
   **ESP-IDF: Doctor Command**, which reports problems with the installation.

Details: [the extension's installation page](https://docs.espressif.com/projects/vscode-esp-idf-extension/en/latest/installation.html).

### Route B: the command line

Espressif's installer is called **EIM** (ESP-IDF Installation Manager). Follow your system's page,
and choose version v6.1.1 where it asks:

- [Linux](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/linux-setup.html):
  install EIM (the page has `apt` and `dnf` repositories and a download), then
  `eim install -i v6.1.1`, or `eim wizard` to be asked.
- [macOS](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/macos-setup.html):
  first `brew install libgcrypt glib pixman sdl2 libslirp dfu-util cmake python`, then
  install EIM with Homebrew (`brew tap espressif/eim` and `brew install eim`), then `eim install -i v6.1.1` (`-i` selects the version; `eim --help` lists the options).
- [Windows](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/windows-setup.html):
  `winget install Espressif.EIM-CLI` (or the GUI, `Espressif.EIM`), then `eim install -i v6.1.1`
  in PowerShell.

At its end the installer writes an **activation script** and tells you where. Linux and macOS: it
is called `activate_idf_v6.1.1.sh`. Run it with `.` (source) in every new terminal before you use
`idf.py`; the [EIM documentation](https://docs.espressif.com/projects/idf-im-ui/en/latest/)
lists the file names for other shells and for Windows.

Linux or macOS without EIM, the way this project's author installed it:

```bash
mkdir -p ~/esp && cd ~/esp
git clone -b v6.1.1 --recursive https://github.com/espressif/esp-idf.git
cd esp-idf && ./install.sh esp32p4
```

and in every new terminal `. ~/esp/esp-idf/export.sh`. (You need `git`, Python 3.10 or newer and
the packages Espressif lists on its Linux and macOS pages.)

### Check it

In a terminal where ESP-IDF is activated (VS Code's own terminal does that for you with the extension):

```bash
idf.py --version
```

You should see `ESP-IDF v6.1.1`. If the command isn't found, you are in a terminal where the
activation script has not been run.

## 3. Get the code

```bash
git clone <the URL of this repository>
cd <the folder it made>
```

(Or download the ZIP from GitHub and unpack it.) In VS Code: *File, Open Folder*. If you have the
**CMake Tools** extension too, don't let it configure the project: it would make a `build/` folder
that confuses ESP-IDF. Use the ESP-IDF commands or `idf.py`.

All commands below are run in this folder, with ESP-IDF activated.

## 4. Connect the Tab5 and find its port

Plug the cable into the Tab5's **USB-C** port (the USB-A port is a host port for plugging
things *into* the Tab5). Switch the Tab5 on if it isn't: single-click the power button.

The Tab5 shows up as a **serial port**. Find out which, by comparing the list with and without
the cable:

| System | Look at | It will be something like |
|---|---|---|
| Linux | `ls /dev/ttyACM*` | `/dev/ttyACM0` |
| macOS | `ls /dev/cu.*` | `/dev/cu.usbmodem1101` |
| Windows | Device Manager, *Ports (COM & LPT)* | `COM5` |

Nothing appears? Try another cable first (see section 1), then another USB port.

**Linux permissions.** If a later command says "permission denied" for the port, your account is not
allowed to use serial ports. On most distributions:

```bash
sudo usermod -aG dialout $USER
```

then log out and in again (on Arch the group is `uucp`). The ESP-IDF docs describe this in
[Establish Serial Connection](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/get-started/establish-serial-connection.html).

**Windows.** The ESP32-P4's USB port should appear as a COM port without extra drivers. If you only
get an unknown device, or a `LIBUSB_ERROR_NOT_FOUND` error, install Espressif's drivers with `eim install-drivers`
([details](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-guides/jtag-debugging/configure-builtin-jtag.html#configure-usb-drivers)).

**Windows with WSL.** WSL can't see USB devices by itself. Pass the Tab5 on from Windows with
[usbipd-win](https://github.com/dorssel/usbipd-win): in PowerShell `usbipd list`, then once, as
administrator, `usbipd bind --busid 1-1`, and `usbipd attach --wsl --busid 1-1 --auto-attach`, with
your own bus ID. In WSL the port is then `/dev/ttyACM0`. Installing ESP-IDF natively on Windows (route A or B) is simpler.

**macOS.** The port should appear without a driver; Espressif's page above says what to check if it doesn't.

Below, `PORT` stands for what you found. VS Code users select it with **ESP-IDF: Select Port to Use**.

## 5. Check your build first

Before changing anything on the Tab5, make sure the code builds:

```bash
idf.py build
```

(VS Code: **ESP-IDF: Build your Project**.) The first time it downloads libraries (the SSH and
WireGuard libraries and M5Stack's board support) and compiles over two thousand files: a few minutes.
Later builds take seconds. It ends with:

```text
Project build complete. To flash, run:
```

You may see `Updates are off` later on the Tab5. That is the next section.

## 6. Back up what is on the Tab5

Flashing **replaces M5Stack's software**, including the demo that came on the Tab5. If you may want it back, save
the whole flash first. This needs the Tab5 connected and about 16 MB of disk space, and takes a few minutes:

```bash
esptool --chip esp32p4 -p PORT -b 921600 read-flash 0 ALL my-tab5.bin
```

(`esptool` is part of ESP-IDF's environment.) To go back one day:

```bash
esptool --chip esp32p4 -p PORT -b 921600 write-flash 0 my-tab5.bin
```

The backup holds whatever the Tab5 knows, such as a Wi-Fi password: keep the file private.
M5Stack also offers factory images; see the [Tab5 page](https://docs.m5stack.com/en/core/Tab5).

## 7. The update key (recommended)

This firmware can install new versions of itself over the network. To make sure it only ever installs
*yours*, every version is **signed** with private keys that stay on your computer, and the Tab5
contains the matching public half. That public half lives in the file `main/update_key.h`, which you
make once and which git ignores.

There are two keys: the Ed25519 one, and an ML-DSA-65 one for a second signature that a quantum computer
is not known to forge. Its public half is in `main/update_key_pq.h`. The firmware does not check that
second signature yet ([updates.md](updates.md#the-second-signature)).

```bash
tools/publish.py --key
```

(On Windows: `python tools/publish.py --key`; it needs `openssl` 3.5 or later and Python 3. On macOS the
built-in `openssl` is LibreSSL: if the script fails, install OpenSSL with Homebrew.) You should see:

```text
Made /home/you/.config/tab5/cyberdeck-signing.pem, /home/you/.config/tab5/cyberdeck-signing-pq.pem, /path/to/this/folder/main/update_key.h and /path/to/this/folder/main/update_key_pq.h.
Now flash the app over USB once: idf.py flash
```

It first asks you to choose a passphrase for the keys (twice, at least 12 characters).

- `cyberdeck-signing.pem` and `cyberdeck-signing-pq.pem` are the **private keys**, encrypted with that passphrase.
  Whoever has them *and* the passphrase can put any program on your Tab5. Keep them private, and **back up both**
  somewhere safe (a password manager, an encrypted disk), with the passphrase. If you lose a key or the passphrase,
  you can no longer publish updates the Tab5 will accept; you would flash new keys over USB.
- **Without `update_key.h`** the build still works and the Tab5 runs normally, but it can **never install an
  update over the network**: `update` answers "Updates are off". You would then update by flashing over USB each time.
  Adding the key later is possible: make it, build and flash once more.
- **Careful if you already use network updates:** never flash a build made *without* the key onto a
  Tab5 you update over the network. It would lose the ability to do so, and only a USB flash with the key brings it back.

Skipping this step is fine for a first try. How updates work, and what to set up on your server, is in
[updates.md](updates.md).

## 8. Flash

```bash
idf.py -p PORT flash
```

(VS Code: **ESP-IDF: Flash (UART) your Project**, with the flash method set to UART. The extension
asks the first time.) The tool connects, writes the bootloader, the partition table and the app, and checks them.
It writes about 3 MB, so expect a minute or so. The end looks like:

```text
Hard resetting via RTS pin...
Done
```

The Tab5 restarts by itself, and within a few seconds its screen shows a small Tab5 drawing with the
lines `board`, `chip`, `memory`, `screen`, `wi-fi`, `power`, `uptime`, `version`, `settings`, and below them
`Type help for commands, keys for the special keys.` and the prompt `tab5 >`.

(One step is skipped on purpose: the Wi-Fi chip, an ESP32-C6, keeps the firmware M5Stack put on it. Don't
try to flash that chip. If an update of it fails there is no way back.)

### If flashing fails: download mode

Normally the Tab5's USB port puts the chip into download mode by itself. If `idf.py` says
`Failed to connect`, `No serial data received`, or the port isn't there, do it by hand,
as [M5Stack describes](https://docs.m5stack.com/en/core/Tab5): connect the USB cable, then **press and hold
the power button until the green LED blinks, and release it**. If the Tab5 is stuck on, double-click the
power button to switch it off first. Then run the flash command again. More in [troubleshooting.md](troubleshooting.md#flashing-and-building).

## 9. Watch the log, and type over USB

```bash
idf.py -p PORT monitor
```

(VS Code: **ESP-IDF: Monitor Device**. `flash` and `monitor` can be combined: `idf.py -p PORT flash monitor`.)
This shows the Tab5's log: lines such as `Tab5 Keyboard attached, firmware N` and, when Wi-Fi is up,
`Connected to "..."`. What you type goes to the Tab5 as if from its keyboard, so you can
use it without the keyboard accessory. **Ctrl+]** leaves the monitor.

Close the monitor before you flash: only one program can hold the port.

## 10. Next

Attach the keyboard and carry on with [using.md](using.md): Wi-Fi, your first SSH connection,
the clock, WireGuard, and the passphrase. When something doesn't work:
[troubleshooting.md](troubleshooting.md).

If you changed the code and want to rebuild: `idf.py build`, then `idf.py -p PORT flash`. When it
doesn't do what you expect, [debugging.md](debugging.md) shows how to find out why.
Settings (Wi-Fi networks, saved hosts, keys) stay on the Tab5 through a flash.
