#pragma once

#include <windows.h>
#include <optional>
#include <string>
#include <vector>

namespace paper {

struct Display {
    std::wstring key;
    std::wstring name;
    RECT rect{};
    bool primary{};
    bool persistent{};
};

struct DesktopLayer {
    HWND parent{};
    HWND icons{};
    HWND background{};
    HWND anchor{};
    bool raised{};
    bool valid() const;
};

std::vector<Display> connected_displays();
HWND deskgo_desktop_window();
std::optional<DesktopLayer> find_desktop_layer();
HWND create_wallpaper_window(const DesktopLayer& layer, const Display& display);
bool place_wallpaper_window(HWND window, const DesktopLayer& layer, const Display& display);
std::optional<RECT> foreground_cover();

}
