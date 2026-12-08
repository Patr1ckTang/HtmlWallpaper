#include "desktop.h"

#include <dwmapi.h>
#include <algorithm>
#include <map>
#include <utility>

namespace paper {
namespace {

struct MonitorName {
    std::wstring path;
    std::wstring friendly;
};

std::map<std::wstring, MonitorName> monitor_names() {
    UINT pathsCount{}, modesCount{};
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
    auto status = ERROR_INSUFFICIENT_BUFFER;
    for (int attempt = 0; status == ERROR_INSUFFICIENT_BUFFER && attempt < 3; ++attempt) {
        if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathsCount, &modesCount) != ERROR_SUCCESS)
            return {};
        paths.resize(pathsCount);
        modes.resize(modesCount);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathsCount, paths.data(), &modesCount, modes.data(), nullptr);
    }
    std::map<std::wstring, MonitorName> names;
    if (status != ERROR_SUCCESS) return names;
    paths.resize(pathsCount);
    for (const auto& path : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME source{};
        source.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(source),
            path.sourceInfo.adapterId, path.sourceInfo.id};
        DISPLAYCONFIG_TARGET_DEVICE_NAME target{};
        target.header = {DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME, sizeof(target),
            path.targetInfo.adapterId, path.targetInfo.id};
        if (DisplayConfigGetDeviceInfo(&source.header) != ERROR_SUCCESS ||
            DisplayConfigGetDeviceInfo(&target.header) != ERROR_SUCCESS) continue;
        std::wstring id(target.monitorDevicePath);
        if (id.empty()) continue;
        CharLowerBuffW(id.data(), static_cast<DWORD>(id.size()));
        auto& name = names[source.viewGdiDeviceName];
        if (name.path.empty() || id < name.path) name = {std::move(id), target.monitorFriendlyDeviceName};
    }
    return names;
}

LRESULT CALLBACK wallpaper_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if (message == WM_ERASEBKGND) return 1;
    return DefWindowProcW(window, message, wParam, lParam);
}

bool is_deskgo_desktop(HWND window) {
    wchar_t cls[64]{};
    if (!GetClassNameW(window, cls, ARRAYSIZE(cls)) ||
        std::wstring_view(cls) != L"TXMiniSkin" || !IsWindowVisible(window)) return false;

    if (const auto parent = GetParent(window)) {
        if (!FindWindowExW(parent, nullptr, L"SHELLDLL_DefView", nullptr)) return false;
    } else {
        // DeskGo can also draw the desktop in a top-level window spanning all displays.
        RECT rect{};
        if (!(GetWindowLongPtrW(window, GWL_STYLE) & WS_POPUP) || !GetWindowRect(window, &rect))
            return false;
        const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int right = left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int bottom = top + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        // The desktop overlay can stop one pixel short of the virtual screen edge.
        if (rect.left != left || rect.top != top || rect.right != right ||
            (rect.bottom != bottom && rect.bottom != bottom - 1)) return false;
    }

    DWORD pid{};
    GetWindowThreadProcessId(window, &pid);
    const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    wchar_t path[32768]{};
    DWORD size = ARRAYSIZE(path);
    const auto queried = QueryFullProcessImageNameW(process, 0, path, &size);
    CloseHandle(process);
    if (!queried) return false;
    const auto separator = wcsrchr(path, L'\\');
    return _wcsicmp(separator ? separator + 1 : path, L"DesktopMgr64.exe") == 0;
}

}

std::vector<Display> connected_displays() {
    struct Enumeration {
        std::map<std::wstring, MonitorName> names;
        std::vector<Display> displays;
    } result{monitor_names(), {}};
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL {
        auto& state = *reinterpret_cast<Enumeration*>(data);
        MONITORINFOEXW info{};
        info.cbSize = sizeof(info);
        if (!GetMonitorInfoW(monitor, &info)) return TRUE;
        const auto found = state.names.find(info.szDevice);
        const bool persistent = found != state.names.end();
        state.displays.push_back({
            persistent ? found->second.path : info.szDevice,
            persistent && !found->second.friendly.empty() ? found->second.friendly : info.szDevice,
            info.rcMonitor, (info.dwFlags & MONITORINFOF_PRIMARY) != 0, persistent});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    std::ranges::sort(result.displays, [](const Display& left, const Display& right) {
        if (left.primary != right.primary) return left.primary;
        return left.key < right.key;
    });
    if (result.displays.size() > 2) result.displays.resize(2);
    return result.displays;
}

bool DesktopLayer::valid() const {
    if (!IsWindow(icons) || !IsWindow(background) || (raised && !IsWindow(anchor))) return false;
    if (!raised) {
        return parent == background && GetAncestor(icons, GA_ROOT) != background &&
            GetAncestor(background, GA_ROOT) == background;
    }
    return IsWindow(parent) && GetParent(icons) == parent && GetParent(background) == parent;
}

HWND deskgo_desktop_window() {
    HWND found{};
    EnumWindows([](HWND host, LPARAM data) -> BOOL {
        auto& result = *reinterpret_cast<HWND*>(data);
        if (is_deskgo_desktop(host)) {
            result = host;
            return FALSE;
        }
        if (!FindWindowExW(host, nullptr, L"SHELLDLL_DefView", nullptr)) return TRUE;
        for (HWND view{}; (view = FindWindowExW(host, view, L"TXMiniSkin", nullptr));) {
            if (is_deskgo_desktop(view)) {
                result = view;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));
    return found;
}

std::optional<DesktopLayer> find_desktop_layer() {
    const auto progman = FindWindowW(L"Progman", nullptr);
    if (!progman) return std::nullopt;
    DWORD shellProcess{};
    GetWindowThreadProcessId(progman, &shellProcess);
    DWORD_PTR ignored{};
    SendMessageTimeoutW(progman, 0x052c, 0xD, 1, SMTO_ABORTIFHUNG | SMTO_BLOCK, 500, &ignored);

    if (GetWindowLongPtrW(progman, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP) {
        const auto icons = FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr);
        const auto background = FindWindowExW(progman, nullptr, L"WorkerW", nullptr);
        const DesktopLayer layer{progman, icons, background, icons, true};
        if (layer.valid()) return layer;
        return std::nullopt;
    }

    struct Search { DWORD process; DesktopLayer layer; } search{shellProcess, {}};
    EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto& match = *reinterpret_cast<Search*>(data);
        DWORD process{};
        GetWindowThreadProcessId(window, &process);
        if (process != match.process) return TRUE;
        const auto icons = FindWindowExW(window, nullptr, L"SHELLDLL_DefView", nullptr);
        if (!icons) return TRUE;
        for (auto worker = FindWindowExW(nullptr, window, L"WorkerW", nullptr); worker;
            worker = FindWindowExW(nullptr, worker, L"WorkerW", nullptr)) {
            GetWindowThreadProcessId(worker, &process);
            if (process != match.process || FindWindowExW(worker, nullptr, L"SHELLDLL_DefView", nullptr)) continue;
            if (!IsWindowVisible(worker)) continue;
            match.layer = {worker, icons, worker, HWND_TOP, false};
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.layer.valid() ? std::optional(search.layer) : std::nullopt;
}

bool place_wallpaper_window(HWND window, const DesktopLayer& layer, const Display& display) {
    if (!layer.valid() || GetParent(window) != layer.parent) return false;
    POINT corners[]{{display.rect.left, display.rect.top}, {display.rect.right, display.rect.bottom}};
    DPI_AWARENESS_CONTEXT old{};
    if (layer.parent) {
        old = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(layer.parent));
        PhysicalToLogicalPointForPerMonitorDPI(layer.parent, &corners[0]);
        PhysicalToLogicalPointForPerMonitorDPI(layer.parent, &corners[1]);
        MapWindowPoints(nullptr, layer.parent, corners, 2);
    }
    const auto positioned = SetWindowPos(window, layer.anchor,
        corners[0].x, corners[0].y, corners[1].x - corners[0].x, corners[1].y - corners[0].y,
        SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (positioned && layer.raised) {
        for (auto next = GetWindow(window, GW_HWNDNEXT); next; next = GetWindow(next, GW_HWNDNEXT)) {
            if (next == layer.background) {
                if (old) SetThreadDpiAwarenessContext(old);
                return true;
            }
        }
        SetWindowPos(layer.background, HWND_BOTTOM, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    if (old) SetThreadDpiAwarenessContext(old);
    return positioned != FALSE;
}

HWND create_wallpaper_window(const DesktopLayer& layer, const Display& display) {
    constexpr wchar_t name[] = L"Paper.Wallpaper";
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = wallpaper_proc;
    cls.lpszClassName = name;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    const auto old = SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(layer.parent));
    const DWORD style = WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
    const auto window = CreateWindowExW((layer.raised ? WS_EX_LAYERED : 0) | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        name, L"", style, 0, 0, 1, 1, layer.parent, nullptr, instance, nullptr);
    if (old) SetThreadDpiAwarenessContext(old);
    if (!window) return nullptr;
    if ((layer.raised && !SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA)) ||
        !place_wallpaper_window(window, layer, display)) {
        DestroyWindow(window);
        return nullptr;
    }
    return window;
}

std::optional<RECT> foreground_cover() {
    const auto window = GetForegroundWindow();
    if (!window || window == GetDesktopWindow() || window == GetShellWindow() || IsIconic(window) ||
        !IsWindowVisible(window)) return std::nullopt;
    wchar_t cls[64]{};
    GetClassNameW(window, cls, 64);
    if (std::wstring_view(cls) == L"Progman" || std::wstring_view(cls) == L"WorkerW") return std::nullopt;
    if (std::wstring_view(cls) == L"TXMiniSkin" && is_deskgo_desktop(window)) return std::nullopt;
    DWORD cloaked{};
    DwmGetWindowAttribute(window, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) return std::nullopt;
    RECT rect{};
    const auto hr = DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect));
    if (FAILED(hr) && !GetWindowRect(window, &rect)) return std::nullopt;
    return rect;
}

}
