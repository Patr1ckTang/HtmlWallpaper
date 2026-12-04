#include "renderer.h"

#include <shlwapi.h>
#include <utility>

namespace paper {
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

const wchar_t* mime_type(const std::filesystem::path& path) {
    auto extension = path.extension().wstring();
    if (!extension.empty()) CharLowerBuffW(extension.data(), static_cast<DWORD>(extension.size()));
    constexpr std::pair<std::wstring_view, const wchar_t*> types[] = {
        {L".html", L"text/html"}, {L".htm", L"text/html"}, {L".css", L"text/css"},
        {L".js", L"text/javascript"}, {L".mjs", L"text/javascript"}, {L".json", L"application/json"},
        {L".wasm", L"application/wasm"}, {L".svg", L"image/svg+xml"}, {L".png", L"image/png"},
        {L".jpg", L"image/jpeg"}, {L".jpeg", L"image/jpeg"}, {L".gif", L"image/gif"},
        {L".webp", L"image/webp"}, {L".avif", L"image/avif"}, {L".ico", L"image/x-icon"},
        {L".woff", L"font/woff"}, {L".woff2", L"font/woff2"}, {L".ttf", L"font/ttf"}, {L".otf", L"font/otf"},
        {L".mp4", L"video/mp4"}, {L".webm", L"video/webm"}, {L".mp3", L"audio/mpeg"},
        {L".wav", L"audio/wav"}, {L".ogg", L"audio/ogg"}, {L".txt", L"text/plain"}
    };
    for (const auto& [suffix, mime] : types) if (extension == suffix) return mime;
    return L"application/octet-stream";
}

constexpr wchar_t headers[] =
    L"X-Content-Type-Options: nosniff\r\n"
    L"X-DNS-Prefetch-Control: off\r\n"
    L"Referrer-Policy: no-referrer\r\n"
    L"Content-Security-Policy: default-src 'self'; "
    L"script-src 'self' 'unsafe-inline' 'unsafe-eval' blob:; style-src 'self' 'unsafe-inline' data:; "
    L"img-src 'self' data: blob:; media-src 'self' data: blob:; font-src 'self' data:; "
    L"connect-src 'self'; worker-src 'self' blob:; frame-src 'self' data: blob:; "
    L"object-src 'none'; base-uri 'self'; form-action 'none'";

}

WallpaperView::WallpaperView(HWND host, HWND anchor, const Library& library)
    : host_(host), anchor_(anchor), library_(library) {}

WallpaperView::~WallpaperView() {
    if (controller_) controller_->Close();
    if (host_ && IsWindow(host_)) DestroyWindow(host_);
}

void WallpaperView::initialize(ICoreWebView2Environment* environment, unsigned profile,
    Completion ready, std::function<void(bool browser)> failed) {
    environment_ = environment;
    failed_ = std::move(failed);
    ComPtr<ICoreWebView2Environment10> modern;
    ComPtr<ICoreWebView2ControllerOptions> options;
    auto hr = environment_.As(&modern);
    if (SUCCEEDED(hr)) hr = modern->CreateCoreWebView2ControllerOptions(&options);
    const auto name = L"Display" + std::to_wstring(profile);
    if (SUCCEEDED(hr)) hr = options->put_ProfileName(name.c_str());
    if (FAILED(hr)) { ready(hr); return; }
    const auto weak = weak_from_this();
    auto handler = Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
        [weak, ready](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
            if (const auto self = weak.lock()) {
                if (SUCCEEDED(result)) result = self->configure(controller);
                ready(result);
            } else if (controller) {
                controller->Close();
            }
            return S_OK;
        });
    hr = modern->CreateCoreWebView2ControllerWithOptions(host_, options.Get(), handler.Get());
    if (FAILED(hr)) ready(hr);
}

HRESULT WallpaperView::configure(ICoreWebView2Controller* controller) {
    if (!controller || !IsWindow(host_)) return E_HANDLE;
    controller_ = controller;
    auto hr = controller_->get_CoreWebView2(&view_);
    if (FAILED(hr)) return hr;
    controller_->put_IsVisible(FALSE);
    resize();

    ComPtr<ICoreWebView2Settings> settings;
    hr = view_->get_Settings(&settings);
    if (FAILED(hr)) return hr;
    settings->put_AreDevToolsEnabled(FALSE);
    settings->put_AreDefaultContextMenusEnabled(FALSE);
    settings->put_AreDefaultScriptDialogsEnabled(FALSE);
    settings->put_IsStatusBarEnabled(FALSE);
    settings->put_IsZoomControlEnabled(FALSE);
    if (FAILED(hr = settings->put_AreHostObjectsAllowed(FALSE))) return hr;
    if (FAILED(hr = settings->put_IsWebMessageEnabled(FALSE))) return hr;
    ComPtr<ICoreWebView2_8> audio;
    if (SUCCEEDED(view_.As(&audio))) audio->put_IsMuted(TRUE);

    ComPtr<ICoreWebView2_22> requestFilter;
    if (FAILED(hr = view_.As(&requestFilter))) return hr;
    hr = requestFilter->AddWebResourceRequestedFilterWithRequestSourceKinds(
        L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL, COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL);
    if (FAILED(hr)) return hr;

    const auto weak = weak_from_this();
    EventRegistrationToken token{};
    hr = view_->add_WebResourceRequested(Callback<ICoreWebView2WebResourceRequestedEventHandler>(
        [weak](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
            if (const auto self = weak.lock()) return self->resource(args);
            return E_ABORT;
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view_->add_NavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
        [weak](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
            if (const auto self = weak.lock()) return self->navigation_start(args, false);
            return args->put_Cancel(TRUE);
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view_->add_FrameNavigationStarting(Callback<ICoreWebView2NavigationStartingEventHandler>(
        [weak](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
            if (const auto self = weak.lock()) return self->navigation_start(args, true);
            return args->put_Cancel(TRUE);
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view_->add_NavigationCompleted(Callback<ICoreWebView2NavigationCompletedEventHandler>(
        [weak](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
            if (const auto self = weak.lock()) return self->navigation_complete(args);
            return S_OK;
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view_->add_NewWindowRequested(Callback<ICoreWebView2NewWindowRequestedEventHandler>(
        [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
            return args->put_Handled(TRUE);
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    hr = view_->add_PermissionRequested(Callback<ICoreWebView2PermissionRequestedEventHandler>(
        [](ICoreWebView2*, ICoreWebView2PermissionRequestedEventArgs* args) -> HRESULT {
            return args->put_State(COREWEBVIEW2_PERMISSION_STATE_DENY);
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    ComPtr<ICoreWebView2_4> downloads;
    if (FAILED(hr = view_.As(&downloads))) return hr;
    hr = downloads->add_DownloadStarting(Callback<ICoreWebView2DownloadStartingEventHandler>(
        [](ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) -> HRESULT {
            args->put_Handled(TRUE);
            return args->put_Cancel(TRUE);
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    ComPtr<ICoreWebView2_18> schemes;
    if (FAILED(hr = view_.As(&schemes))) return hr;
    hr = schemes->add_LaunchingExternalUriScheme(Callback<ICoreWebView2LaunchingExternalUriSchemeEventHandler>(
        [](ICoreWebView2*, ICoreWebView2LaunchingExternalUriSchemeEventArgs* args) -> HRESULT {
            return args->put_Cancel(TRUE);
        }).Get(), &token);
    if (FAILED(hr)) return hr;
    return view_->add_ProcessFailed(Callback<ICoreWebView2ProcessFailedEventHandler>(
        [weak](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs* args) -> HRESULT {
            COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
            args->get_ProcessFailedKind(&kind);
            const bool browser = kind == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
            if (browser || kind == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
                if (const auto self = weak.lock(); self && self->failed_) self->failed_(browser);
            }
            return S_OK;
        }).Get(), &token);
}

void WallpaperView::navigate(const Entry& entry, Completion done) {
    if (!view_) { done(E_PENDING); return; }
    const auto path = L"/" + encode_url_segment(entry.file);
    if (!library_.resource(entry.id, path)) {
        done(HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND));
        return;
    }
    assetId_ = entry.id;
    origin_ = L"https://" + from_utf8(assetId_) + L".paper.invalid";
    entryUrl_ = origin_ + path;
    navigationId_ = 0;
    loaded_ = std::move(done);
    ComPtr<ICoreWebView2_3> suspend;
    if (SUCCEEDED(view_.As(&suspend))) suspend->Resume();
    const auto hr = view_->Navigate(entryUrl_.c_str());
    if (FAILED(hr)) {
        auto finished = std::exchange(loaded_, {});
        finished(hr);
    }
}

HRESULT WallpaperView::navigation_start(ICoreWebView2NavigationStartingEventArgs* args, bool frame) {
    PWSTR raw{};
    if (FAILED(args->get_Uri(&raw)) || !raw) return args->put_Cancel(TRUE);
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> uri(raw, CoTaskMemFree);
    const std::wstring_view url(uri.get());
    if (frame) {
        if (url.starts_with(origin_ + L"/") || url == L"about:blank" || url == L"about:srcdoc" ||
            url.starts_with(L"data:") || url.starts_with(L"blob:" + origin_ + L"/")) return S_OK;
        return args->put_Cancel(TRUE);
    }
    if (url.substr(0, url.find_first_of(L"#?")) != entryUrl_) return args->put_Cancel(TRUE);
    if (loaded_ && navigationId_ == 0) args->get_NavigationId(&navigationId_);
    return S_OK;
}

HRESULT WallpaperView::navigation_complete(ICoreWebView2NavigationCompletedEventArgs* args) {
    UINT64 id{};
    args->get_NavigationId(&id);
    if (id != navigationId_ || !loaded_) return S_OK;
    BOOL success{};
    args->get_IsSuccess(&success);
    ComPtr<ICoreWebView2NavigationCompletedEventArgs2> status;
    int response = 200;
    if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&status)))) status->get_HttpStatusCode(&response);
    loadedSuccessfully_ = success && response >= 200 && response < 400;
    update_visibility();
    auto done = std::exchange(loaded_, {});
    done(loadedSuccessfully_ ? S_OK : E_FAIL);
    return S_OK;
}

HRESULT WallpaperView::resource(ICoreWebView2WebResourceRequestedEventArgs* args) {
    int code = 403;
    const wchar_t* reason = L"Forbidden";
    ComPtr<IStream> stream;
    std::wstring responseHeaders = headers;
    try {
        ComPtr<ICoreWebView2WebResourceRequest> request;
        PWSTR raw{};
        if (SUCCEEDED(args->get_Request(&request)) && SUCCEEDED(request->get_Uri(&raw)) && raw) {
            const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> uri(raw, CoTaskMemFree);
            const std::wstring_view url(uri.get());
            if (!origin_.empty() && url.starts_with(origin_ + L"/")) {
                PWSTR rawMethod{};
                request->get_Method(&rawMethod);
                const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> method(rawMethod, CoTaskMemFree);
                const std::wstring_view verb(method ? method.get() : L"");
                const auto file = library_.resource(assetId_, url.substr(origin_.size()));
                if (verb != L"GET" && verb != L"HEAD") {
                    code = 405;
                    reason = L"Method Not Allowed";
                } else if (file && (verb == L"HEAD" ||
                    SUCCEEDED(SHCreateStreamOnFileEx(file->c_str(), STGM_READ | STGM_SHARE_DENY_NONE,
                        FILE_ATTRIBUTE_NORMAL, FALSE, nullptr, &stream)))) {
                    const auto length = std::filesystem::file_size(*file);
                    code = 200;
                    reason = L"OK";
                    responseHeaders += L"\r\nContent-Type: ";
                    responseHeaders += mime_type(*file);
                    responseHeaders += L"\r\nContent-Length: " + std::to_wstring(length);
                } else {
                    code = 404;
                    reason = L"Not Found";
                }
            }
        }
    } catch (const std::exception&) {
        stream.Reset();
        code = 500;
        reason = L"Read Error";
    }

    ComPtr<ICoreWebView2WebResourceResponse> response;
    const auto hr = environment_->CreateWebResourceResponse(stream.Get(), code, reason,
        responseHeaders.c_str(), &response);
    return SUCCEEDED(hr) ? args->put_Response(response.Get()) : hr;
}

void WallpaperView::resize() const {
    if (!controller_) return;
    RECT rect{};
    GetClientRect(host_, &rect);
    controller_->put_Bounds(rect);
    controller_->NotifyParentWindowPositionChanged();
}

void WallpaperView::pause(bool paused) {
    if (paused_ == paused) return;
    paused_ = paused;
    update_visibility();
}

void WallpaperView::update_visibility() {
    if (!controller_) return;
    const bool wanted = loadedSuccessfully_ && !paused_;
    const bool changed = visible_ != wanted;
    visible_ = wanted;
    ComPtr<ICoreWebView2_3> suspend;
    view_.As(&suspend);
    if (visible_) {
        if (changed) {
            if (suspend) suspend->Resume();
            SetWindowPos(host_, anchor_, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_SHOWWINDOW);
            controller_->put_IsVisible(TRUE);
        }
    } else {
        if (changed) {
            controller_->put_IsVisible(FALSE);
            ShowWindow(host_, SW_HIDE);
        }
        if (paused_ && suspend) {
            suspend->TrySuspend(Callback<ICoreWebView2TrySuspendCompletedHandler>(
                [](HRESULT, BOOL) -> HRESULT { return S_OK; }).Get());
        }
    }
}

}
