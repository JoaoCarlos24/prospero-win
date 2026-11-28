#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""In a PS5 title (WINE_PS5_NTDLL_DIR set), a console program started without a
terminal keeps its console title and gets a screen buffer on its standard
output and error (wine/patches/1043); without the variable, the requests fail
as in Wine. Without the patch SetConsoleTitleW fails with ERROR_INVALID_ACCESS
and Streets of Rage 4 (.NET's Console.Title, then Console.Clear) ended at
start.

Needs the host Wine from tools/build_host_wine.sh (PROSPERO_HOST_WINE, default
.deps/wine-host/install/usr/bin/wine) and x86_64-w64-mingw32-gcc; without either
the check is skipped with a message. stdin, stdout and stderr are not
terminals, or Wine would give the program a console of the terminal."""
from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "tests" / "wine_console_title.c"


def main() -> int:
    wine = os.environ.get("PROSPERO_HOST_WINE", str(ROOT / ".deps/wine-host/install/usr/bin/wine"))
    compiler = shutil.which("x86_64-w64-mingw32-gcc")
    if not os.access(wine, os.X_OK) or not compiler:
        print("wine console title skipped: needs the host Wine and x86_64-w64-mingw32-gcc")
        return 0
    with tempfile.TemporaryDirectory() as directory:
        exe = Path(directory) / "wine_console_title.exe"
        # A console program (no -mwindows): a GUI one gets no console at all.
        subprocess.run([compiler, "-O1", "-mconsole", "-o", str(exe), str(SOURCE)], check=True)
        env = dict(os.environ, WINEPREFIX=str(Path(directory) / "pfx"), WINEDEBUG="-all",
                   WINEDLLOVERRIDES="mscoree,mshtml=;winemenubuilder.exe=d")
        env.pop("WINE_PS5_NTDLL_DIR", None)
        for args, extra in (([], {"WINE_PS5_NTDLL_DIR": str(Path(wine).resolve().parent)}), (["desktop"], {})):
            done = subprocess.run([wine, str(exe), *args], stdin=subprocess.DEVNULL, capture_output=True,
                                  text=True, env=dict(env, **extra))
            assert done.returncode == 0, f"{args}: {done.stdout}{done.stderr}"
            assert "console-title verdict=pass" in done.stdout, done.stdout
    print("wine console title passed: in a title a console program without a terminal sets and reads its title"
          " and clears, fills and moves the cursor of its screen buffer; outside one the requests fail")
    return 0


if __name__ == "__main__":
    sys.exit(main())
