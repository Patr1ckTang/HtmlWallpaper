"""Exercise the Win32 app in an interactive session with two extended displays."""

import ctypes as c
import ctypes.wintypes as w
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import mkdtemp
import time


user32 = c.WinDLL("user32", use_last_error=True)
ENUMPROC = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
user32.EnumWindows.argtypes = (ENUMPROC, w.LPARAM)
user32.EnumChildWindows.argtypes = (w.HWND, ENUMPROC, w.LPARAM)
user32.GetWindowThreadProcessId.argtypes = (w.HWND, c.POINTER(w.DWORD))
user32.GetClassNameW.argtypes = (w.HWND, w.LPWSTR, c.c_int)
user32.GetDlgItem.argtypes = (w.HWND, c.c_int)
user32.GetDlgItem.restype = w.HWND
user32.PostMessageW.argtypes = (w.HWND, w.UINT, w.WPARAM, w.LPARAM)
user32.SendMessageW.argtypes = (w.HWND, w.UINT, w.WPARAM, w.LPARAM)
user32.SendMessageW.restype = w.LPARAM
user32.IsWindowVisible.argtypes = (w.HWND,)
user32.GetWindowRect.argtypes = (w.HWND, c.POINTER(w.RECT))
user32.FindWindowW.argtypes = (w.LPCWSTR, w.LPCWSTR)
user32.FindWindowW.restype = w.HWND
user32.GetParent.argtypes = (w.HWND,)
user32.GetParent.restype = w.HWND
user32.GetAncestor.argtypes = (w.HWND, w.UINT)
user32.GetAncestor.restype = w.HWND
user32.WindowFromPoint.argtypes = (w.POINT,)
user32.WindowFromPoint.restype = w.HWND
user32.GetForegroundWindow.restype = w.HWND
user32.GetCursorPos.argtypes = (c.POINTER(w.POINT),)
user32.SetCursorPos.argtypes = (c.c_int, c.c_int)
user32.mouse_event.argtypes = (w.DWORD, w.DWORD, w.DWORD, w.DWORD, w.WPARAM)
user32.GetDC.argtypes = (w.HWND,)
user32.GetDC.restype = w.HDC
user32.ReleaseDC.argtypes = (w.HWND, w.HDC)
user32.SetProcessDpiAwarenessContext.argtypes = (w.HANDLE,)
gdi32 = c.WinDLL("gdi32", use_last_error=True)
gdi32.GetPixel.argtypes = (w.HDC, c.c_int, c.c_int)
gdi32.GetPixel.restype = w.DWORD

IDs = ("a" * 32, "b" * 32, "c" * 32)
WM_COMMAND, WM_GETTEXT = 0x0111, 0x000D
LB_SETCURSEL, CB_SETCURSEL = 0x0186, 0x014E


def windows(pid):
    found = []

    @ENUMPROC
    def collect(hwnd, _):
        owner = w.DWORD()
        user32.GetWindowThreadProcessId(hwnd, c.byref(owner))
        if owner.value == pid:
            name = c.create_unicode_buffer(96)
            user32.GetClassNameW(hwnd, name, len(name))
            found.append((hwnd, name.value))
        return True

    @ENUMPROC
    def collect_top(hwnd, _):
        collect(hwnd, 0)
        user32.EnumChildWindows(hwnd, collect, 0)
        return True

    user32.EnumWindows(collect_top, 0)
    return found


def wait_for(description, predicate, timeout=25):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if result := predicate():
            return result
        time.sleep(0.1)
    raise AssertionError(f"Timed out: {description}")


@contextmanager
def temporary_profile():
    directory = Path(mkdtemp(prefix="desktop-test-", dir="build")).resolve()
    try:
        yield directory
    finally:
        end = time.monotonic() + 20
        while directory.exists():
            try:
                shutil.rmtree(directory)
            except OSError as error:
                # WebView2 can finish writing its profile after the host exits.
                if getattr(error, "winerror", None) not in (2, 3, 5, 32, 145) or time.monotonic() >= end:
                    raise
                time.sleep(0.25)


def wallpaper_windows(pid):
    bounds = set()
    for hwnd, kind in windows(pid):
        if kind == "Paper.Wallpaper" and user32.IsWindowVisible(hwnd):
            rect = w.RECT()
            if user32.GetWindowRect(hwnd, c.byref(rect)):
                bounds.add((rect.left, rect.top, rect.right, rect.bottom))
    return bounds


def wallpaper_colors(pid):
    screen = user32.GetDC(None)
    try:
        result = []
        for left, top, right, bottom in wallpaper_windows(pid):
            colors = []
            for fraction in (1, 2, 3):
                pixel = gdi32.GetPixel(screen, left + (right - left) * fraction // 4,
                                       top + (bottom - top) // 3)
                red, green, blue = pixel & 255, (pixel >> 8) & 255, (pixel >> 16) & 255
                if green > red + 50 and green > 70 and blue < green + 15:
                    colors.append("A")
                elif red > green + 40 and red > blue + 50:
                    colors.append("B")
                else:
                    colors.append(f"#{red:02x}{green:02x}{blue:02x}")
            # Desktop icons can cover a sample point while the wallpaper is rendered correctly.
            majority = next((color for color in ("A", "B") if colors.count(color) >= 2), None)
            result.append(majority or "/".join(colors))
        return sorted(result)
    finally:
        user32.ReleaseDC(None, screen)


def check_desktop_input(pid):
    for hwnd, kind in windows(pid):
        if kind != "Paper.Wallpaper" or not user32.IsWindowVisible(hwnd):
            continue
        assert user32.GetAncestor(hwnd, 2) != hwnd, "Wallpaper became a top-level window"
        parent_name = c.create_unicode_buffer(64)
        user32.GetClassNameW(user32.GetParent(hwnd), parent_name, len(parent_name))
        assert parent_name.value in ("WorkerW", "Progman"), parent_name.value
        rect = w.RECT()
        assert user32.GetWindowRect(hwnd, c.byref(rect))
        point = w.POINT((rect.left + rect.right) // 2, (rect.top + rect.bottom) // 2)
        target = user32.WindowFromPoint(point)
        name = c.create_unicode_buffer(64)
        user32.GetClassNameW(target, name, len(name))
        expected = "TXMiniSkin" if os.environ.get("PAPER_TEST_DESKGO") == "1" else "SysListView32"
        assert name.value == expected, f"Desktop input went to {name.value}"


def click_deskgo_secondary(pid):
    bounds = wallpaper_windows(pid)
    left, top, right, bottom = next(rect for rect in bounds if
                                    not (rect[0] <= 0 < rect[2] and rect[1] <= 0 < rect[3]))
    point = w.POINT((left + right) // 2, (top + bottom) // 2)
    target = user32.WindowFromPoint(point)
    name = c.create_unicode_buffer(64)
    user32.GetClassNameW(target, name, len(name))
    assert name.value == "TXMiniSkin", f"Secondary desktop click would hit {name.value}"
    previous = w.POINT()
    assert user32.GetCursorPos(c.byref(previous))
    try:
        assert user32.SetCursorPos(point.x, point.y)
        user32.mouse_event(0x0002, 0, 0, 0, 0)  # Left button down.
        user32.mouse_event(0x0004, 0, 0, 0, 0)  # Left button up.
        time.sleep(0.5)  # Let the app process its deferred foreground update.
        foreground = user32.GetForegroundWindow()
        target_pid, foreground_pid = w.DWORD(), w.DWORD()
        user32.GetWindowThreadProcessId(target, c.byref(target_pid))
        user32.GetWindowThreadProcessId(foreground, c.byref(foreground_pid))
        user32.GetClassNameW(foreground, name, len(name))
        assert target_pid.value and foreground_pid.value == target_pid.value, (
            f"DeskGo did not receive foreground focus after click: {name.value}")
        assert wallpaper_windows(pid) == bounds and wallpaper_colors(pid) == ["A", "B"], (
            "Clicking the DeskGo desktop must leave both wallpapers visible")
    finally:
        user32.SetCursorPos(previous.x, previous.y)


def seed(root):
    index = root / "settings.json"
    for wall_id, color in zip(IDs[:2], ("#137472", "#c15c34")):
        pack = root / "Wallpapers" / wall_id
        pack.mkdir(parents=True)
        (pack / "index.html").write_text('<!doctype html><link rel="stylesheet" href="style.css">', encoding="utf-8")
        (pack / "style.css").write_text(f"body {{ background: {color}; }}", encoding="utf-8")
    index.write_text(json.dumps({
        "version": 1, "shared": IDs[0], "screens": {},
        "wallpapers": [
            {"id": wall_id, "name": label, "file": "index.html"}
            for wall_id, label in zip(IDs, ("A", "B", "Missing"))
        ]
    }), encoding="utf-8")
    return index


def command(hwnd, entry, screen):
    assert user32.SendMessageW(user32.GetDlgItem(hwnd, 200), LB_SETCURSEL, entry, 0) == entry
    assert user32.SendMessageW(user32.GetDlgItem(hwnd, 201), CB_SETCURSEL, screen, 0) == screen
    assert user32.PostMessageW(hwnd, WM_COMMAND, 103, 0)


def main():
    user32.SetProcessDpiAwarenessContext(-4)
    assert user32.FindWindowW("Progman", None), "An interactive Explorer desktop is required"
    assert user32.GetSystemMetrics(80) == 2, "Connect exactly two extended displays"
    with temporary_profile() as profile:
        config = seed(profile)
        read_settings = lambda: json.loads(config.read_text(encoding="utf-8"))
        app = Path("build/HtmlWallpaper-desktop-test.exe").resolve()
        proc = subprocess.Popen([app], env={**os.environ, "PAPER_TEST_PROFILE": str(profile)})
        hwnd = None
        try:
            hwnd = wait_for("the wallpaper library", lambda: next((
                handle for handle, kind in windows(proc.pid) if kind == "Paper.Wallpaper.Library"), None))
            status = user32.GetDlgItem(hwnd, 202)
            text = c.create_unicode_buffer(255)

            def status_text():
                user32.SendMessageW(status, WM_GETTEXT, len(text), c.addressof(text))
                return text.value

            try:
                wait_for("two visible wallpaper windows with distinct bounds",
                         lambda: len(wallpaper_windows(proc.pid)) == 2)
            except AssertionError:
                print("Wallpaper windows:", windows(proc.pid), "Status:", status_text(), flush=True)
                raise
            try:
                wait_for("both desktop surfaces display wallpaper A",
                         lambda: wallpaper_colors(proc.pid) == ["A", "A"], timeout=4)
            except AssertionError:
                print("Actual desktop colors:", wallpaper_colors(proc.pid), flush=True)
                raise

            command(hwnd, entry=1, screen=2)
            wait_for("the second display's independent wallpaper saved",
                     lambda: list(read_settings()["screens"].values()) == [IDs[1]])
            assigned = read_settings()
            assert assigned["shared"] == IDs[0] and len(wallpaper_windows(proc.pid)) == 2
            wait_for("the desktop visibly displays two different wallpapers",
                     lambda: wallpaper_colors(proc.pid) == ["A", "B"], timeout=4)
            check_desktop_input(proc.pid)
            if os.environ.get("PAPER_TEST_DESKGO") == "1":
                click_deskgo_secondary(proc.pid)

            command(hwnd, entry=2, screen=0)
            wait_for("previous wallpapers restored after failed switch",
                     lambda: "已恢复" in status_text() and len(wallpaper_windows(proc.pid)) == 2)
            assert read_settings() == assigned, "A failed switch must preserve the previous assignments"

            command(hwnd, entry=1, screen=0)
            wait_for("new shared choice saved", lambda: read_settings()["shared"] == IDs[1])
            assert not read_settings()["screens"] and len(wallpaper_windows(proc.pid)) == 2

            user32.PostMessageW(hwnd, WM_COMMAND, 104, 0)
            wait_for("system wallpapers restored", lambda: not wallpaper_windows(proc.pid))
            assert not read_settings()["shared"] and not read_settings()["screens"]
            print("Passed: visible two-screen rendering, independent selection, rollback, shared selection and stop.")
        finally:
            if hwnd:
                user32.PostMessageW(hwnd, WM_COMMAND, 106, 0)
            try:
                proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                proc.terminate()
                proc.wait(timeout=10)


if __name__ == "__main__":
    main()
