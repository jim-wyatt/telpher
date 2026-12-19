# Debugging

When the firmware doesn't do what you expect, try these from cheap to elaborate:

1. [The log](#1-the-log) shows what the Tab5 says about itself, and decodes a crash for you.
2. [The screen as text](#2-the-screen-as-text) shows what the Tab5 shows, without a camera.
3. [The PC first](#3-on-the-pc-first): the terminal, the drawing code and the update checks also
   run on your computer, where a debugger is easy.
4. [A debugger on the Tab5](#4-a-debugger-on-the-tab5): stop the firmware at a line, look at
   variables, step through it. It needs no extra hardware.

Every command here runs in a terminal where ESP-IDF is activated
([getting-started.md](getting-started.md#check-it)). `PORT` is the Tab5's serial port, as in
[getting-started.md](getting-started.md#8-flash): `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem...`
on macOS, `COM3` or similar on Windows.

## 1. The log

```sh
idf.py -p PORT monitor
```

The monitor restarts the Tab5 and shows everything it prints from the first moment on.
**Ctrl+]** leaves it. To watch without a restart, add `--no-reset` at the end
(the full command is `python -m esp_idf_monitor -p PORT --no-reset build/telpher.elf`).

Each line starts with a letter and a time in milliseconds since the start: `E` error,
`W` warning, `I` information. The word after the time names the part of the firmware that wrote
it, for example `net`, `vpn` or `screen`.

**A crash** prints `Guru Meditation Error: Core 0 panic'ed (...)`, the CPU's registers and a
*backtrace*: the chain of functions that led to the crash. The monitor translates the
addresses in it into function names, files and line numbers, as long as `build/` holds the
same build as the Tab5. So flash and monitor from the same build. The first lines with
a file in `main/` are usually the interesting ones. Then the Tab5 restarts by itself.

**Stack sizes.** Every *task* (a thread, in FreeRTOS, the small operating system inside ESP-IDF)
has its own fixed piece of memory for its local variables, its *stack*. After each SSH session
the log shows how much of each stack has never been used:

```text
I (260680) stack: Stack never used (bytes), after ssh: shell=30060 IDLE1=1168 ... tcpip=11124 lock=8764
```

If a number gets close to 0, that task's stack is too small, and it will crash some day.
A crash that mentions a stack overflow or a stack protection fault means it already did.

## 2. The screen as text

The byte Ctrl+T, sent over USB, makes the Tab5 print its screen as text. In `idf.py monitor`
press **Ctrl+T twice** (the monitor itself uses Ctrl+T once, for its own menu).
After the rows comes a line `--- status` with the status bar, each piece in `[ ]`,
for example `[05:55] [VPN] [ ✻ ] [ssh tab5@hub]`. Nothing is printed while the Tab5 is locked.

`test/deck.py` does the same from a script: it types for you, waits, and prints the
screen. Close the monitor first, because only one program can hold the port.

```sh
python test/deck.py 'info\r'          # type "info" and Enter, print the screen
python test/deck.py 'help\r' @3       # @3 waits 3 seconds before the screen is read
```

What you type goes to the Tab5 as if from its keyboard. If the Tab5 is in an SSH session, it
goes to that server, so check the screen before you type. Inside tmux, also check which
windows exist: a key meant for another window lands in the one that is open.

## 3. On the PC first

The terminal (`main/term.c` with libvterm), the drawing code (`main/render.c`), the keymap,
the clock rules and the update checks are plain C. They are built and tested on your computer
by `test/run.sh` and `test/update.sh`. A bug in them is much easier to find there:

- `test/run.sh shot out.png vim README.md` draws what the Tab5 would show for a command.
- `test/run.sh fuzz` sends hostile terminal output, with AddressSanitizer, which stops at the
  first out-of-bounds read or write and says where.
- To step through it in a debugger, copy the `gcc` line from `test/run.sh`, change `-O2` to
  `-O0`, write the program to a folder of your own (`-o`), and run it under `gdb`, or under
  your IDE's C debugger, with the same arguments `test/run.sh` gives it.

## 4. A debugger on the Tab5

The ESP32-P4 has a debug interface (JTAG) built in, on the same USB-C port as the serial
console. Two programs work together: **OpenOCD** talks to the chip over USB, and **GDB**, the
debugger, talks to OpenOCD. ESP-IDF installs both.

Flash first. The debugger takes its knowledge of the code (*symbols*) from
`build/telpher.elf` on your computer, and it only makes sense if that is the build on the Tab5.

### From the command line

In one terminal, start OpenOCD and leave it running:

```sh
openocd -c "set ESP_FLASH_SIZE 0" -f board/esp32p4-builtin.cfg
```

`ESP_FLASH_SIZE 0` keeps OpenOCD away from the flash. Otherwise it restarts the chip to load a
small flashing program, which sometimes fails on the P4. The cost is that only the chip's 3
*hardware breakpoints* are available.

In a second terminal, start GDB:

```sh
riscv32-esp-elf-gdb -ex "set remotetimeout 20" -ex "target extended-remote :3333" build/telpher.elf
```

Then, at GDB's `(gdb)` prompt:

```text
monitor reset halt                 restart the Tab5 and stop it at once
maintenance flush register-cache   forget what GDB knew from before the restart
thbreak app_main                   stop when the firmware's main function is reached
continue                           run until then
```

It stops at the first line of `app_main` in `main/main.c`. Some useful commands from here:

| Command | What it does |
|---|---|
| `break shell.c:600` | stop at that line (remember: 3 at most at a time) |
| `continue`, `next`, `step`, `finish` | run on; one line; into a function; out of it |
| `bt` | the backtrace: how the program got here |
| `print s_lock_after` | show a variable |
| `info threads`, `thread 3` | list the FreeRTOS tasks; switch to one |
| `detach` | let the Tab5 run on and leave |

While the Tab5 is stopped, everything on it stops: the screen, Wi-Fi, an SSH session. A
connection usually drops, and the Tab5 makes it again after it runs on.

When you are done, `detach`, `quit`, and Ctrl+C in the OpenOCD terminal. The Tab5 often stays
stopped after that, with its screen frozen: start `idf.py -p PORT monitor` once, which
restarts it. The same goes after **Shift+F5** in VS Code.

### In VS Code

The [Cortex-Debug](https://marketplace.visualstudio.com/items?itemName=marus25.cortex-debug)
extension runs OpenOCD and GDB for you: **F5** starts, **Shift+F5** stops, and breakpoints are
set by clicking left of a line number. Put this in `.vscode/launch.json`:

```jsonc
{
    "version": "0.2.0",
    "configurations": [
        {
            "name": "Tab5: debug (restart, stop in app_main)",
            "request": "launch",
            "type": "cortex-debug",
            "servertype": "openocd",
            "configFiles": ["board/esp32p4-builtin.cfg"],
            "openOCDPreConfigLaunchCommands": ["set ESP_FLASH_SIZE 0"],
            "toolchainPrefix": "riscv32-esp-elf",
            "cwd": "${workspaceFolder}",
            "executable": "${workspaceFolder}/build/telpher.elf",
            "debuggerArgs": ["-iex", "set remotetimeout 20"],
            "overrideLaunchCommands": ["monitor reset halt", "maintenance flush register-cache", "thbreak app_main"],
            "overrideRestartCommands": ["monitor reset halt", "maintenance flush register-cache", "thbreak app_main"]
        }
    ]
}
```

VS Code has to find `openocd` and `riscv32-esp-elf-gdb`. They are only on the `PATH` where
ESP-IDF is activated, so start VS Code from such a terminal (`code .`). If you start it
another way, give Cortex-Debug the full paths in `serverpath` and `gdbPath`; `which openocd`
and `which riscv32-esp-elf-gdb` in an activated terminal show them.

`.vscode/` is ignored by git, so this file stays yours. Espressif's
[ESP-IDF extension](https://marketplace.visualstudio.com/items?itemName=espressif.esp-idf-extension)
has a debugger of its own, if you already use it.

Espressif's guide has more:
[JTAG debugging](https://docs.espressif.com/projects/esp-idf/en/v6.1.1/esp32p4/api-guides/jtag-debugging/index.html).
