#pragma once

#include <windows.h>
#include <wrl.h>
#include <WebView2.h>

#include "library.h"

#include <functional>
#include <memory>

namespace paper {

class WallpaperView : public std::enable_shared_from_this<WallpaperView> {
public:
    using Completion = std::function<void(HRESULT)>;

    WallpaperView(HWND host, HWND anchor, const Library& library);
    ~WallpaperView();
    WallpaperView(const WallpaperView&) = delete;
    WallpaperView& operator=(const WallpaperView&) = delete;

    HWND window() const { return host_; }
    void initialize(ICoreWebView2Environment* environment, unsigned profile,
        Completion ready, std::function<void(bool browser)> failed);
    void navigate(const Entry& entry, Completion done);
    void resize() const;
    void pause(bool paused);

private:
    HRESULT configure(ICoreWebView2Controller* controller);
    HRESULT resource(ICoreWebView2WebResourceRequestedEventArgs* args);
    HRESULT navigation_start(ICoreWebView2NavigationStartingEventArgs* args, bool frame);
    HRESULT navigation_complete(ICoreWebView2NavigationCompletedEventArgs* args);
    void update_visibility();

    HWND host_{};
    HWND anchor_{};
    const Library& library_;
    Microsoft::WRL::ComPtr<ICoreWebView2Environment> environment_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> view_;
    std::string assetId_;
    std::wstring origin_;
    std::wstring entryUrl_;
    Completion loaded_;
    UINT64 navigationId_{};
    bool loadedSuccessfully_{};
    bool paused_{};
    bool visible_{};
    std::function<void(bool browser)> failed_;
};

}
