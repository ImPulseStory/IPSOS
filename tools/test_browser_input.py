#!/usr/bin/env python3
"""Guard the Browser's foreground keyboard-polling path.

exec_elf() waits for the application task group, suspending term_run(), which is
normally the consumer of the PS/2 queue.  The Browser must therefore poll the
registered non-blocking readKey() API itself.
"""
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
app = (ROOT / "src/apps/browser/browser_app.c").read_text(encoding="utf-8")
tcc = (ROOT / "src/tcc/tcc_port.c").read_text(encoding="utf-8")

loop_start = app.index("while (window_is_open(browser_window))")
loop_end = app.index("window_destroy(browser_window);", loop_start)
loop = app[loop_start:loop_end]

assert "while ((key = (unsigned char)readKey()) != 0)" in loop, \
    "Browser must poll the registered non-blocking keyboard API itself"
assert "browser_key(browser_window, key)" in loop, \
    "Browser must deliver polled keys to its address/page handler"
assert "TCC_SYMBOL(readKey);" in tcc, \
    "the keyboard API used by Browser must be registered with guest TCC"

print("browser keyboard routing regression: PASS")
