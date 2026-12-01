IPSOS GUI terminal cursor fix
=============================

Fixes terminal input in GUI windows where each newly typed character was
rendered at the first cell of the line.

Cause:
  term_redraw_window() calls term_set_window_geometry(). The old geometry
  helper restored term_x/term_y from the session's saved cursor snapshot on
  every redraw. The live cursor advanced after a character, but the saved
  snapshot remained stale, so the next redraw reset the cursor.

Changes:
  - Recalculate active terminal dimensions without restoring a stale cursor.
  - Clamp the live cursor only if the new window dimensions require it.
  - Keep the active session's saved cursor snapshot synchronized.
  - Save the live cursor before term_gui_enable() rebinds the active session.

Apply from the IPSOS project root:

  patch --dry-run -p1 < IPSOS-GUI-terminal-cursor-fix.patch
  patch -p1 < IPSOS-GUI-terminal-cursor-fix.patch

Validation performed:
  - Patch dry-run and actual application against IPSOS-GUI-shadow-fix.zip.
  - tools/test_selfhost.py: all 47 Buildfile entries compiled, linked, and
    converted to the BIOS image using a clean rebuild of the project's TCC.
  - QEMU interactive GUI behavior was not run in this environment.
