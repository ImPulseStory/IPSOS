# IPSOS desktop refresh

This update modernizes the existing IPSOS desktop/window manager while keeping
fullscreen terminal startup unchanged. Enter the desktop with the `gui`
command as before.

## Window controls

- Drag a window by its title bar to move it.
- Drag the lower-right corner to resize it.
- Use `–` in the title bar to minimize it to the taskbar.
- Use the square button to maximize/restore it. Maximized windows use the
  desktop work area above the taskbar.
- Use `X` to close it.
- Click a taskbar button to focus/restore a window; click the active window's
  taskbar button again to minimize it.

Minimized windows remain alive and keep the desktop active, even when every
open window is minimized.

## Start menu

The IPSOS button in the taskbar opens the Start menu:

- **Terminal** creates a new terminal session.
- **File Manager** opens the root directory.
- **Applications (/usr/bin)** opens `/usr/bin` in the file manager.
- **About IPSOS** opens the About window.

The file manager recognizes ELF files by their ELF magic and launches them
through the existing `exec_elf()` loader. Other files are opened in the editor.

## App resizing

- The terminal recomputes its visible columns and rows from the current window
  size whenever it redraws. Its backing cell buffer keeps a fixed stride, so
  resizing changes the viewport rather than reflowing old lines.
- The editor derives its visible text area from the window size and keeps the
  cursor's line in view after resizing.
- The file manager computes visible rows from its current client height and
  ignores clicks outside the visible list area.
- The public `window.h` API now exposes minimize, maximize/restore and state
  queries. Render callbacks receive the current client dimensions.

## Visual changes

- Dark navy-to-blue gradient wallpaper with subtle geometric accents.
- Bottom taskbar with Start button, open/minimized window buttons and status.
- Updated outlined mouse cursor.
- About IPSOS window.

## Build and verification

Run the project's usual clean build/self-host test. The update was checked with
`python3 tools/test_selfhost.py`: all 47 C/ASM Buildfile entries compiled,
linked with the embedded TCC ELF linker and converted into the BIOS image.

Interactive mouse behavior and final appearance still need to be exercised in
QEMU on the target display configuration.

## Current limitations

- The resize grip is the lower-right corner only; there are no independent
  left/right/top/bottom edge grips yet.
- Terminal resize changes the visible grid but does not reflow previously
  stored lines.
- The Start menu currently contains a small fixed set of launch entries; the
  Applications entry browses `/usr/bin` rather than dynamically enumerating
  menu metadata.
