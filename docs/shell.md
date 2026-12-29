# proOS Shell

The proOS shell provides a text-based interface for interacting with the system once the kernel finishes booting. This guide covers the default commands and interactive behavior.

## Prompts and Input
- The shell prompt is `proOS >> `.
- Input is line buffered. Press Enter to submit the current line.
- Press Backspace to delete the most recently typed character.
- Type the start of a command to get fuzzy suggestions (see Autocomplete below).
- Press the Up Arrow to recall the previously executed command. Repeated presses walk backward through command history. Press the Down Arrow to move toward newer entries or clear the line once you reach the end of history.

## Autocomplete (fzf-style)

The shell has a built-in fuzzy finder over all shell commands. It is the same
command table that `help` prints (`shell_suggest_commands` in `kernel/shell.c`).

- While you type the command name, the graphical Terminal shows a popup with
  up to five matching commands, best match first, plus a short summary.
- Matching is fzf-style: the typed letters must appear in order inside the
  command name, not only at the start. For example, `u` suggests `users`,
  `run`, `gui`, `mount`, `mouse`. The matcher favors prefixes, consecutive
  letters and matches at the start or after `_`.
- Press Up/Down to move the highlight in the popup.
- Press Tab to complete the highlighted command into the input line.
- When the popup is not open, Up/Down still walk the command history.
- After a space (arguments), the popup closes; command-name completion only.
- In the VGA recovery shell, Tab completes the best fuzzy match.


## Built-in Commands
- `help` — Display available commands.
- `clear` — Clear the active console (VGA recovery console or graphical terminal).
- `echo` — Print a message or redirect output to a file.
- `mem` — Show memory usage and uptime.
- `memdump <addr> [len]` — Dump memory starting at a physical address.
- `reboot` — Issue a warm reboot.
- `ls` — List files in the RAM filesystem.
- `cat <path>` — Display file contents from RAMFS.
- `lsfs` — List files in the FAT16 image if present.
- `catfs <path>` — Display files from the FAT16 image.
- `mod` — Manage dynamic modules (list, load, unload).
- `pkg list [volume-mount]` — List installed PMD packages.
- `pkg install <bundle-path> [volume-mount]` — Install a local `.PMD` directory bundle.
- `pkg update <bundle-or-repository-path>` — Update an installed package from
  a bundle or scan a local repository; an optional volume mount selects the
  installed package store.
- `pmdcheck <file.pmd>` — Validate a legacy static ELF32/i386 application image.
- `run <file.pmd|file.elf>` — Start a static ELF32/i386 image in the restricted Ring 3 runtime.
- `mouse sensitivity <1-8>` — Set the default relative-movement sensitivity.
- `mouse sensitivity ps2 [1-8|default]` — Read/set a PS/2-specific sensitivity override, or return to the default.
- `ping [-c count] <host|ipv4>` — Send ICMP echo requests to a host or IP
  (hostnames resolve through the DNS cache; `net ping` accepts the same arguments).
- `gfx` — Render the compositor demo.
- `kdlg` — Dump recent kernel logs.
- `kdlvl [lvl]` — Adjust log verbosity.
- `tasks` — List running processes.
- `proc_count` — Report the process count.
- `spawn <n>` — Stress test process creation.
- `devs` — Display registered devices.
- `shutdown` — Power off using ACPI when available.

## Input
The `inputd` broker polls the PS/2 keyboard and mouse module interfaces and
forwards events to the GUI service. Mouse sensitivity is configurable globally
or specifically for the PS/2 source. USB HID and absolute/multitouch devices
are not supported yet.

## Command History
- The shell keeps a rolling history of recent commands.
- Duplicate consecutive commands are not stored twice.
- History persists only for the current session.

## Extensibility
The shell is implemented in `kernel/shell.c`. New commands can be added by extending the dispatch logic in `shell_execute` and exporting helper routines for the target subsystem.

The desktop Terminal uses the same command dispatcher through
`shell_execute_line`; it does not define a separate command set. Output is
temporarily routed from the VGA/VBE console to the terminal window while a
graphical command executes. Escape continues to hand input to the recovery
shell. See [gui-rendering-terminal.md](gui-rendering-terminal.md) for the
frontend, output routing, and emulator verification notes.

See [native-packages.md](native-packages.md) for the PMD bundle format and
current package-manager limitations.
