#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Run the PS5 user driver's controller notice (patch 0984's notify_pad_changes,
with patch 1044's baseline) against a model of the title's change count.

The title connects the player's controller before Wine starts, so its count
of connections is already 1 when win32u installs the driver. That controller
is no news: the driver's first look must post nothing, or a window that
handles WM_DEVICECHANGE before its input is set up gets a device change
Windows never sends (a GameMaker game read a null DirectInput interface and
ended at its first start). Later connections and disconnections are each
announced once, also one that comes between the driver's install and its
first look, when a second thread installs the driver as well. A control build of the series without 1044 posts at the
first look, as the console did.

ps5drv.c is a file of the series (patch 0400 creates it), so it is rebuilt
from the patches alone, without a Wine checkout."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PATCHES = ROOT / "wine/patches"
FIX = "1044-win32u-ps5-say-nothing-of-a-controller-connected-before-the-program.patch"
PS5DRV = "dlls/win32u/ps5drv.c"


def patched_ps5drv(skip=()):
    """ps5drv.c with every patch of the series that changes it, but those in skip."""
    with tempfile.TemporaryDirectory() as directory:
        for patch in sorted(PATCHES.glob("[0-9][0-9][0-9][0-9]-*.patch")):
            # Some patches of the series have no "diff --git" line; every one names the file it changes.
            if patch.name not in skip and f"\n+++ b/{PS5DRV}\n" in patch.read_text():
                subprocess.run(["git", "apply", f"--include={PS5DRV}", str(patch)], cwd=directory, check=True)
        return (Path(directory) / PS5DRV).read_text()


def function(source, signature):
    """The definition that starts with signature, through its closing brace."""
    match = re.search(r"^" + re.escape(signature), source, re.M)
    assert match, signature
    end = source.index("\n{", match.start()) + 2
    depth = 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


def driver_code(source):
    """The driver's pad-change state, its notice, and the part of
    ps5_install_user_driver that finds the title's count."""
    start = source.index("static UINT32 (*pad_changes)(void);")
    state = source[start:source.index("\n\n", start)]
    notice = function(source, "static void notify_pad_changes(void)")
    install = function(source, "void ps5_install_user_driver(void)")
    first = install.index("    pad_changes = dlsym(")
    setup = install[first:install.index("#ifdef SONAME_LIBVULKAN", first)]
    return f"{state}\n\n{notice}\n\nstatic void install_driver(void)\n{{\n{setup}}}\n"


HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t UINT32;
typedef void *HWND;
typedef unsigned int UINT;
typedef uintptr_t WPARAM;
typedef intptr_t LPARAM;
#define HWND_BROADCAST ((HWND)0xffff)
#define WM_DEVICECHANGE 0x0219
#define DBT_DEVNODES_CHANGED 0x0007
#define RTLD_DEFAULT ((void *)0)
#define TRACE(...) do { } while (0)
#define FALSE 0

/* The title's sink: its count of controller connections and disconnections,
 * or none outside a title. */
static UINT32 title_changes;
static int title_has_count = 1;
static UINT32 count_of_changes(void) { return title_changes; }
static void *dlsym(void *handle, const char *name)
{
    (void)handle;
    return title_has_count && !strcmp(name, "pw_wine_pad_changes") ? (void *)count_of_changes : NULL;
}

static int posts;
static int NtUserPostMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    assert(hwnd == HWND_BROADCAST && msg == WM_DEVICECHANGE && wparam == DBT_DEVNODES_CHANGED && !lparam);
    posts++;
    return 1;
}

/*CODE*/

int main(void)
{
    /* The controller the title connected before Wine started. */
    title_changes = 1;
    install_driver();
    notify_pad_changes();
#ifdef CONTROL
    assert(posts == 1);  /* the first look announced it */
    return 0;
#else
    assert(posts == 0);  /* no news */
    notify_pad_changes();
    assert(posts == 0);

    /* It goes and comes back: each is told once, however many looks. */
    title_changes = 2;
    notify_pad_changes();
    notify_pad_changes();
    assert(posts == 1);
    title_changes = 3;
    notify_pad_changes();
    assert(posts == 2);
    /* Two changes between looks: one notice. */
    title_changes = 5;
    notify_pad_changes();
    notify_pad_changes();
    assert(posts == 3);
    return 0;
#endif
}
'''

TWICE = r'''
int main(void)
{
    title_changes = 1;
    install_driver();
    /* A controller connects before the first look, and another thread
     * loading the driver installs it again: still told, once. */
    title_changes = 2;
    install_driver();
    notify_pad_changes();
    notify_pad_changes();
    assert(posts == 1);
    return 0;
}
'''

LATE = r'''
int main(void)
{
    /* No controller at start: the first one to connect is news. */
    title_changes = 0;
    install_driver();
    notify_pad_changes();
    assert(posts == 0);
    title_changes = 1;
    notify_pad_changes();
    assert(posts == 1);

    /* Outside a title there is no count and nothing is posted. */
    title_has_count = 0;
    pad_changes = NULL;
    install_driver();
    title_changes = 7;
    notify_pad_changes();
    assert(posts == 1);
    return 0;
}
'''


def build_and_run(folder, name, code, defines=(), main=None):
    harness = HARNESS.replace("/*CODE*/", code)
    if main:
        harness = harness[:harness.index("int main(void)")] + main
    (folder / f"{name}.c").write_text(harness)
    command = shlex.split(os.environ.get("CC", "cc")) + shlex.split(os.environ.get("CFLAGS", "-O2"))
    # -UNDEBUG: the checks are asserts, and inherited flags must not turn them off.
    command += ["-std=gnu11", "-UNDEBUG", "-Wno-unused-function", "-Wno-unused-parameter"]
    command += [f"-D{d}" for d in defines]
    subprocess.run(command + [str(folder / f"{name}.c"), "-o", str(folder / name)], check=True)
    subprocess.run([str(folder / name)], check=True)


def main():
    code = driver_code(patched_ps5drv())
    control = driver_code(patched_ps5drv(skip={FIX}))
    assert control != code
    with tempfile.TemporaryDirectory() as directory:
        folder = Path(directory)
        build_and_run(folder, "notice", code)
        build_and_run(folder, "notice-late", code, main=LATE)
        build_and_run(folder, "notice-twice", code, main=TWICE)
        build_and_run(folder, "notice-control", control, ["CONTROL"])
    print("wine pad notice passed: a controller connected before the driver is no news, later changes are told "
          "once each (also one between two installs and the first look), nothing outside a title; the control without 1044 posts at the first look")


if __name__ == "__main__":
    main()
