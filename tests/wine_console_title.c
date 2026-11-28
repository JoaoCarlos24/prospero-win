/* SPDX-License-Identifier: LGPL-2.1-or-later
 * The console of a console program without a terminal, in a PS5 title (patch
 * 1043). Wine gives such a program the window-less shell console, which has
 * no conhost behind it; without the patch every request to it fails, and
 * .NET's Console.Title and Console.Clear throw ("Invalid access", "Invalid
 * handle"). Run by tests/test_wine_console_title.py with no terminal on stdin,
 * stdout or stderr:
 *   (no argument)  WINE_PS5_NTDLL_DIR set: the title and the screen buffer
 *                  answer;
 *   desktop        without it: the requests fail as in Wine. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static int failed;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok" : "FAIL", what);
    if (!ok) failed = 1;
}

static void check_title(void)
{
    static const WCHAR title[] = L"Streets title";
    WCHAR buffer[64], original[MAX_PATH], small[6];
    DWORD len, original_len, error;
    BOOL ok;

    original_len = GetConsoleOriginalTitleW(original, ARRAYSIZE(original));
    len = GetConsoleTitleW(buffer, ARRAYSIZE(buffer));
    check(original_len && len == original_len && !lstrcmpW(buffer, original),
          "before a title is set, the title is the start-up one");
    SetLastError(0xdeadbeef);
    ok = SetConsoleTitleW(title);
    error = GetLastError();
    printf("set title %d error %lu\n", ok, ok ? 0 : error);
    check(ok, "SetConsoleTitleW succeeds");

    memset(buffer, 0xcc, sizeof(buffer));
    len = GetConsoleTitleW(buffer, ARRAYSIZE(buffer));
    check(len == lstrlenW(title) && !lstrcmpW(buffer, title), "GetConsoleTitleW returns the title set");

    memset(small, 0xcc, sizeof(small));
    len = GetConsoleTitleW(small, ARRAYSIZE(small));
    check(len == lstrlenW(title) && !memcmp(small, title, 5 * sizeof(WCHAR)) && !small[5],
          "a short buffer gets the start of the title and its full length");

    len = GetConsoleOriginalTitleW(buffer, ARRAYSIZE(buffer));
    check(len == original_len && !lstrcmpW(buffer, original), "the original title stays the start-up one");

    check(SetConsoleTitleA("Second"), "SetConsoleTitleA succeeds");
    len = GetConsoleTitleW(buffer, ARRAYSIZE(buffer));
    check(len == 6 && !lstrcmpW(buffer, L"Second"), "the second title replaces the first");

    check(SetConsoleTitleW(L""), "an empty title is accepted");
    SetLastError(0xdeadbeef);
    len = GetConsoleTitleW(buffer, ARRAYSIZE(buffer));
    check(!len && !buffer[0] && GetLastError() == ERROR_SUCCESS, "an empty title reads back as empty");
}

static void check_screen_buffer(void)
{
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE), err = GetStdHandle(STD_ERROR_HANDLE);
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    CONSOLE_SCREEN_BUFFER_INFO info;
    CONSOLE_CURSOR_INFO cursor;
    COORD origin = {0, 0}, last_row = {10, 24}, below = {0, 25}, pos = {5, 3}, outside = {80, 0};
    COORD above = {80, -1}, tall = {80, 40}, low = {0, 30};
    CONSOLE_FONT_INFOEX font = {sizeof(font)};
    HANDLE copy;
    DWORD filled, mode;

    /* What .NET's Console.Clear does. */
    check(GetConsoleScreenBufferInfo(out, &info) && info.dwSize.X == 80 && info.dwSize.Y == 25 &&
          info.srWindow.Right == 79 && info.srWindow.Bottom == 24 && info.wAttributes == 7,
          "standard output has an 80x25 screen buffer");
    check(FillConsoleOutputCharacterW(out, ' ', 80 * 25, origin, &filled) && filled == 80 * 25,
          "the whole buffer is filled with spaces");
    check(FillConsoleOutputAttribute(out, 7, 80 * 25, origin, &filled) && filled == 80 * 25,
          "the whole buffer is filled with an attribute");
    check(FillConsoleOutputCharacterW(out, 'x', 1000, last_row, &filled) && filled == 70,
          "a fill stops at the end of the buffer");
    check(FillConsoleOutputCharacterW(out, 'x', 10, below, &filled) && !filled,
          "a fill below the buffer fills nothing");
    check(FillConsoleOutputCharacterW(out, 'x', 2000, above, &filled) && !filled,
          "a fill above the buffer fills nothing");
    check(SetConsoleCursorPosition(out, origin), "the cursor goes home");

    /* What Console.SetCursorPosition, ForegroundColor and CursorVisible do. */
    check(SetConsoleCursorPosition(out, pos), "the cursor moves");
    SetLastError(0xdeadbeef);
    check(!SetConsoleCursorPosition(out, outside) && GetLastError() == ERROR_INVALID_PARAMETER,
          "a cursor outside the buffer is refused");
    check(SetConsoleTextAttribute(err, FOREGROUND_RED | FOREGROUND_INTENSITY), "the attribute changes");
    cursor.dwSize = 50;
    cursor.bVisible = FALSE;
    check(SetConsoleCursorInfo(out, &cursor), "the cursor is hidden");
    check(GetConsoleScreenBufferInfo(err, &info) && info.dwCursorPosition.X == 5 &&
          info.dwCursorPosition.Y == 3 && info.wAttributes == (FOREGROUND_RED | FOREGROUND_INTENSITY),
          "standard error shows the same buffer, cursor and attribute");
    check(GetConsoleCursorInfo(out, &cursor) && cursor.dwSize == 50 && !cursor.bVisible,
          "the cursor stays hidden");

    /* The window follows the cursor, as conhost's does. */
    check(SetConsoleScreenBufferSize(out, tall), "the buffer grows to 80x40");
    check(SetConsoleCursorPosition(out, low) && GetConsoleScreenBufferInfo(out, &info) &&
          info.dwSize.Y == 40 && info.srWindow.Top == 6 && info.srWindow.Bottom == 30,
          "the window scrolls down to the cursor");
    check(SetConsoleCursorPosition(out, origin) && GetConsoleScreenBufferInfo(out, &info) &&
          info.srWindow.Top == 0 && info.srWindow.Bottom == 24, "and back up to it");

    /* The font cannot be read back, so it is not changed either. */
    font.dwFontSize.Y = 16;
    check(!SetCurrentConsoleFontEx(out, FALSE, &font), "the font is not changed");

    /* Output still goes where it leads: it is not a console's. */
    check(!GetConsoleMode(out, &mode), "standard output still has no console mode");
    check(!GetConsoleScreenBufferInfo(in, &info), "standard input has no screen buffer");

    /* Only live standard output and error handles answer. */
    check(DuplicateHandle(GetCurrentProcess(), out, GetCurrentProcess(), &copy, 0, FALSE,
                          DUPLICATE_SAME_ACCESS), "standard output is duplicated");
    check(!GetConsoleScreenBufferInfo(copy, &info), "a copy of standard output has no screen buffer");
    check(SetStdHandle(STD_ERROR_HANDLE, copy) && GetConsoleScreenBufferInfo(copy, &info),
          "the copy answers once it is standard error");
    CloseHandle(copy);
    check(!GetConsoleScreenBufferInfo(copy, &info), "a closed standard error has no screen buffer");
    check(SetStdHandle(STD_ERROR_HANDLE, err), "standard error is restored");
    check(!GetConsoleScreenBufferInfo(copy, &info), "a handle no longer in a standard slot has no screen buffer");

}

static void check_free_console(void)
{
    WCHAR buffer[64];

    check(FreeConsole(), "the console is freed");
    SetLastError(0xdeadbeef);
    check(!SetConsoleTitleW(L"After") && !GetConsoleTitleW(buffer, ARRAYSIZE(buffer)),
          "without a console there is no title");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "desktop"))
    {
        CONSOLE_SCREEN_BUFFER_INFO info;

        SetLastError(0xdeadbeef);
        check(!SetConsoleTitleW(L"Desktop") && GetLastError() == ERROR_INVALID_ACCESS,
              "outside a title SetConsoleTitleW fails with ERROR_INVALID_ACCESS");
        check(!GetConsoleScreenBufferInfo(GetStdHandle(STD_OUTPUT_HANDLE), &info),
              "outside a title standard output has no screen buffer");
    }
    else
    {
        check_title();
        check_screen_buffer();
        check_free_console();
    }
    printf("console-title verdict=%s\n", failed ? "fail" : "pass");
    return failed;
}
