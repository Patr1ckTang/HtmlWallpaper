#include "desktop.h"
#include "renderer.h"

#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <deque>
#include <stdexcept>
#include <utility>

namespace paper {
namespace {

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

constexpr wchar_t appClass[] = L"Paper.Wallpaper.Library";
constexpr wchar_t appTitle[] = L"HtmlWallpaper 动态壁纸";
constexpr wchar_t runKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t runName[] = L"PaperLiveWallpaper";
constexpr UINT trayMessage = WM_APP + 1;
constexpr UINT callbackMessage = WM_APP + 2;
constexpr UINT showMessage = WM_APP + 3;
constexpr UINT desktopMessage = WM_APP + 4;
constexpr UINT playbackMessage = WM_APP + 5;
constexpr UINT_PTR topologyTimer = 1, deadlineTimer = 2, retryTimer = 3, playbackTimer = 4;
enum Command { libraryCommand = 100, importFile, importFolder, applyCommand, stopCommand, startupCommand, exitCommand };

std::filesystem::path data_root() {
    PWSTR raw{};
    if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &raw)))
        throw std::runtime_error("无法定位本地应用数据目录。");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
    const std::filesystem::path base(path.get());
    const auto legacy = base / L"Paper";
    return std::filesystem::is_directory(legacy) ? legacy : base / L"HtmlWallpaper";
}

std::wstring startup_command_line() {
    std::wstring path(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!length || length >= path.size()) throw std::runtime_error("无法定位 HtmlWallpaper.exe。");
    path.resize(length);
    return L"\"" + path + L"\" --autostart";
}

bool startup_enabled() {
    wchar_t command[260]{};
    DWORD size = sizeof(command);
    return RegGetValueW(HKEY_CURRENT_USER, runKey, runName, RRF_RT_REG_SZ, nullptr, command, &size) == ERROR_SUCCESS &&
        _wcsicmp(command, startup_command_line().c_str()) == 0;
}

void set_startup(bool enabled) {
    LSTATUS result{};
    if (enabled) {
        const auto command = startup_command_line();
        if (command.size() >= 260) throw std::runtime_error("程序路径过长，请将 HtmlWallpaper.exe 移到较短的路径。");
        result = RegSetKeyValueW(HKEY_CURRENT_USER, runKey, runName, REG_SZ, command.c_str(),
            static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        result = RegDeleteKeyValueW(HKEY_CURRENT_USER, runKey, runName);
        if (result == ERROR_FILE_NOT_FOUND || result == ERROR_PATH_NOT_FOUND) return;
    }
    if (result != ERROR_SUCCESS) throw std::runtime_error("无法修改开机自启动设置。");
}

std::optional<std::filesystem::path> select_import(HWND parent, bool folder) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog))))
        throw std::runtime_error("无法打开文件选择器。");
    DWORD options{};
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
        (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST));
    if (folder) {
        dialog->SetTitle(L"选择包含 index.html 的目录");
    } else {
        constexpr COMDLG_FILTERSPEC types[]{{L"HTML 壁纸 (*.html; *.htm)", L"*.html;*.htm"}};
        dialog->SetFileTypes(1, types);
        dialog->SetTitle(L"选择独立的 HTML 壁纸文件");
    }
    const auto result = dialog->Show(parent);
    if (result == HRESULT_FROM_WIN32(ERROR_CANCELLED)) return std::nullopt;
    ComPtr<IShellItem> selection;
    PWSTR raw{};
    if (FAILED(result) || FAILED(dialog->GetResult(&selection)) ||
        FAILED(selection->GetDisplayName(SIGDN_FILESYSPATH, &raw)))
        throw std::runtime_error("无法读取选择的路径。");
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, CoTaskMemFree);
    return std::filesystem::path(path.get());
}

bool covers(const RECT& window, const RECT& screen) {
    return window.left <= screen.left && window.top <= screen.top &&
        window.right >= screen.right && window.bottom >= screen.bottom;
}

std::wstring error_text(const std::exception& error) {
    try { return from_utf8(error.what()); }
    catch (const std::exception&) { return L"操作失败。"; }
}

class App {
public:
    explicit App(std::filesystem::path root) : root_(std::move(root)), library_(root_) {}
    int run(bool quiet);

private:
    struct Slot {
        Display display;
        unsigned profile;
        std::shared_ptr<WallpaperView> view;
        std::string loaded;
    };
    struct Change {
        Settings next;
        std::deque<std::wstring> remaining;
        std::vector<std::wstring> touched;
        unsigned token{};
        bool commit{};
        bool failures{};
    };

    static App* instance_;
    static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static void CALLBACK window_event(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD);
    LRESULT message(UINT message, WPARAM wParam, LPARAM lParam);
    void create_controls();
    void layout();
    void show();
    void create_tray();
    void tray_menu();
    void command(WORD command);
    void refresh_library(int selected = -1) const;
    void refresh_screens();
    void refresh_controls() const;
    void notice(std::wstring text);
    void import(bool folder);
    void apply();
    void stop();

    void topology();
    void sync_shell_hook();
    void restore();
    void begin(Settings next, bool commit, std::wstring_view target = {});
    void advance();
    void result(unsigned token, const std::wstring& key, HRESULT hr);
    void abort_change();
    void play(const std::wstring& key, const Entry& entry, unsigned token);
    void ensure_environment();
    void renderer_crashed(unsigned profile, bool browser);
    void update_playback();
    void release_idle();
    void post(std::function<void()> callback);

    const std::filesystem::path root_;
    Library library_;
    Settings settings_;
    bool settingsReadable_{true};
    std::map<std::wstring, Slot, std::less<>> slots_;
    std::vector<Display> screens_;
    std::optional<DesktopLayer> desktop_;
    std::optional<Change> change_;
    unsigned generation_{};
    unsigned retries_{};
    unsigned crashRetries_{};
    ULONGLONG lastCrash_{};
    std::shared_ptr<int> lifetime_{std::make_shared<int>(0)};
    ComPtr<ICoreWebView2Environment> environment_;
    bool environmentLoading_{};
    HRESULT environmentFailure_{S_OK};
    std::function<void(HRESULT)> environmentReady_;
    std::deque<std::function<void()>> callbacks_;

    HWND window_{};
    HWND files_{};
    HWND folders_{};
    HWND wallpapers_{};
    HWND screenPicker_{};
    HWND applyButton_{};
    HWND stopButton_{};
    HWND startupButton_{};
    HWND status_{};
    HFONT font_{};
    HICON icon_{};
    UINT taskbarCreated_{};
    HWINEVENTHOOK foregroundHook_{};
    HWINEVENTHOOK locationHook_{};
    HWINEVENTHOOK shellHook_{};
    bool locked_{};
    bool closing_{};
    bool trayAdded_{};
};

App* App::instance_{};

int App::run(bool quiet) {
    instance_ = this;
    const auto module = GetModuleHandleW(nullptr);
    icon_ = LoadIconW(module, MAKEINTRESOURCEW(101));
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.hInstance = module;
    cls.lpfnWndProc = window_proc;
    cls.lpszClassName = appClass;
    cls.hIcon = icon_;
    cls.hIconSm = static_cast<HICON>(LoadImageW(module, MAKEINTRESOURCEW(101), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    if (!RegisterClassExW(&cls)) return 1;
    if (cls.hIconSm) icon_ = cls.hIconSm;
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    window_ = CreateWindowExW(0, appClass, appTitle, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 590, 430, nullptr, nullptr, module, this);
    if (!window_) return 1;
    create_controls();
    try { settings_ = library_.load(); }
    catch (const std::exception&) {
        settingsReadable_ = false;
        notice(L"无法读取本地壁纸库配置。已保留原配置文件。");
    }
    refresh_library();
    create_tray();
    WTSRegisterSessionNotification(window_, NOTIFY_FOR_THIS_SESSION);
    topology();
    if (!quiet) show();
    MSG event{};
    while (GetMessageW(&event, nullptr, 0, 0) > 0) {
        if (!IsWindowVisible(window_) || !IsDialogMessageW(window_, &event)) {
            TranslateMessage(&event);
            DispatchMessageW(&event);
        }
    }
    instance_ = nullptr;
    return static_cast<int>(event.wParam);
}

LRESULT CALLBACK App::window_proc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto data = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        const auto app = static_cast<App*>(data->lpCreateParams);
        app->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    if (const auto app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA))) {
        try { return app->message(message, wParam, lParam); }
        catch (const std::exception& error) { app->notice(error_text(error)); return 0; }
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void CALLBACK App::window_event(HWINEVENTHOOK hook, DWORD event, HWND window, LONG object, LONG child, DWORD, DWORD) {
    const auto app = instance_;
    if (!app || app->closing_) return;
    if (hook == app->shellHook_) {
        if (object == OBJID_WINDOW && child == CHILDID_SELF && app->desktop_ &&
            (window == app->desktop_->parent || window == app->desktop_->background ||
                window == app->desktop_->icons || window == app->desktop_->anchor))
            PostMessageW(app->window_, desktopMessage, 0, 0);
    } else if (event == EVENT_SYSTEM_FOREGROUND ||
        (object == OBJID_WINDOW && child == CHILDID_SELF && window == GetForegroundWindow())) {
        PostMessageW(app->window_, playbackMessage, 0, 0);
    }
}

LRESULT App::message(UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == taskbarCreated_ && taskbarCreated_) {
        trayAdded_ = false;
        create_tray();
        PostMessageW(window_, desktopMessage, 0, 0);
        return 0;
    }
    switch (message) {
    case WM_SIZE:
        layout();
        return 0;
    case WM_DPICHANGED: {
        const auto rect = reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window_, nullptr, rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        PostMessageW(window_, desktopMessage, 0, 0);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        const auto info = reinterpret_cast<MINMAXINFO*>(lParam);
        const auto dpi = GetDpiForWindow(window_);
        info->ptMinTrackSize = {MulDiv(480, dpi, 96), MulDiv(330, dpi, 96)};
        return 0;
    }
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lParam) == wallpapers_) refresh_controls();
        else command(LOWORD(wParam));
        return 0;
    case WM_CLOSE:
        if (!trayAdded_) create_tray();
        if (trayAdded_) ShowWindow(window_, SW_HIDE);
        else command(exitCommand);
        return 0;
    case WM_DISPLAYCHANGE:
    case WM_DEVICECHANGE:
    case desktopMessage:
        retries_ = 0;
        SetTimer(window_, topologyTimer, 250, nullptr);
        return 0;
    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETDESKWALLPAPER || wParam == SPI_SETWORKAREA)
            SetTimer(window_, topologyTimer, 250, nullptr);
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (wParam == WTS_SESSION_LOCK || wParam == WTS_SESSION_UNLOCK) {
            locked_ = wParam == WTS_SESSION_LOCK;
            update_playback();
            if (!locked_ && desktop_ && !desktop_->valid()) PostMessageW(window_, desktopMessage, 0, 0);
        }
        return 0;
    case playbackMessage:
        SetTimer(window_, playbackTimer, 100, nullptr);
        return 0;
    case WM_TIMER:
        KillTimer(window_, wParam);
        if (wParam == topologyTimer) topology();
        else if (wParam == retryTimer) restore();
        else if (wParam == playbackTimer) update_playback();
        else if (wParam == deadlineTimer && change_ && !change_->remaining.empty()) {
            const auto key = change_->remaining.front();
            result(change_->token, key, HRESULT_FROM_WIN32(ERROR_TIMEOUT));
        }
        return 0;
    case trayMessage:
        if (LOWORD(lParam) == WM_CONTEXTMENU || LOWORD(lParam) == WM_RBUTTONUP) tray_menu();
        else if (LOWORD(lParam) == NIN_SELECT || LOWORD(lParam) == NIN_KEYSELECT ||
            LOWORD(lParam) == WM_LBUTTONDBLCLK) show();
        return 0;
    case callbackMessage:
        while (!callbacks_.empty() && !closing_) {
            auto callback = std::move(callbacks_.front());
            callbacks_.pop_front();
            callback();
        }
        return 0;
    case showMessage:
        show();
        return 0;
    case WM_DESTROY: {
        closing_ = true;
        if (shellHook_) UnhookWinEvent(shellHook_);
        if (foregroundHook_) UnhookWinEvent(foregroundHook_);
        if (locationHook_) UnhookWinEvent(locationHook_);
        slots_.clear();
        environment_.Reset();
        if (font_) DeleteObject(font_);
        NOTIFYICONDATAW info{};
        info.cbSize = sizeof(info);
        info.hWnd = window_;
        info.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &info);
        WTSUnRegisterSessionNotification(window_);
        PostQuitMessage(0);
        return 0;
    }
    default:
        return DefWindowProcW(window_, message, wParam, lParam);
    }
}

void App::create_controls() {
    const auto child = [this](const wchar_t* kind, const wchar_t* text, DWORD style, int id, DWORD ex = 0) {
        return CreateWindowExW(ex, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
            window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    };
    files_ = child(L"BUTTON", L"导入 HTML…", WS_TABSTOP, importFile);
    folders_ = child(L"BUTTON", L"导入目录…", WS_TABSTOP, importFolder);
    wallpapers_ = child(L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY, 200, WS_EX_CLIENTEDGE);
    screenPicker_ = child(L"COMBOBOX", L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, 201);
    applyButton_ = child(L"BUTTON", L"应用壁纸", WS_TABSTOP, applyCommand);
    status_ = child(L"STATIC", L"导入壁纸后，选择要应用的屏幕。", SS_NOPREFIX, 202);
    startupButton_ = child(L"BUTTON", L"开机自启动", WS_TABSTOP | BS_AUTOCHECKBOX, startupCommand);
    stopButton_ = child(L"BUTTON", L"停止动态壁纸", WS_TABSTOP, stopCommand);
    layout();
}

void App::layout() {
    if (!status_) return;
    RECT client{};
    GetClientRect(window_, &client);
    const UINT dpi = GetDpiForWindow(window_);
    const auto px = [dpi](int value) { return MulDiv(value, dpi, 96); };
    const int width = MulDiv(client.right, 96, dpi), height = MulDiv(client.bottom, 96, dpi);
    const int listHeight = std::max(35, height - 159);
    const auto move = [&px](HWND window, int x, int y, int width, int height) {
        MoveWindow(window, px(x), px(y), px(width), px(height), TRUE);
    };
    move(files_, 16, 14, 120, 28);
    move(folders_, 146, 14, 120, 28);
    move(wallpapers_, 16, 52, width - 32, listHeight);
    move(screenPicker_, 16, 62 + listHeight, width - 152, 180);
    move(applyButton_, width - 126, 62 + listHeight, 110, 26);
    move(status_, 16, 93 + listHeight, width - 32, 28);
    move(startupButton_, 16, height - 36, 140, 26);
    move(stopButton_, width - 147, height - 37, 131, 27);
    const auto font = CreateFontW(-MulDiv(10, dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0,
        DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (font) {
        for (const auto control : {files_, folders_, wallpapers_, screenPicker_, applyButton_, stopButton_, startupButton_, status_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (font_) DeleteObject(font_);
        font_ = font;
    }
}

void App::show() {
    refresh_controls();
    ShowWindow(window_, SW_RESTORE);
    SetForegroundWindow(window_);
}

void App::create_tray() {
    NOTIFYICONDATAW info{};
    info.cbSize = sizeof(info);
    info.hWnd = window_;
    info.uID = 1;
    info.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    info.uCallbackMessage = trayMessage;
    info.hIcon = icon_;
    wcscpy_s(info.szTip, appTitle);
    trayAdded_ = Shell_NotifyIconW(NIM_ADD, &info) || Shell_NotifyIconW(NIM_MODIFY, &info);
    if (trayAdded_) {
        info.uVersion = NOTIFYICON_VERSION_4;
        Shell_NotifyIconW(NIM_SETVERSION, &info);
    }
}

void App::tray_menu() {
    const auto menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, libraryCommand, L"壁纸库");
    AppendMenuW(menu, MF_STRING, importFile, L"导入 HTML…");
    AppendMenuW(menu, MF_STRING, importFolder, L"导入目录…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, stopCommand, L"停止动态壁纸");
    AppendMenuW(menu, MF_STRING | (startup_enabled() ? MF_CHECKED : MF_UNCHECKED), startupCommand, L"开机自启动");
    AppendMenuW(menu, MF_STRING, exitCommand, L"退出");
    POINT point{};
    GetCursorPos(&point);
    SetForegroundWindow(window_);
    const auto selected = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
        point.x, point.y, 0, window_, nullptr);
    DestroyMenu(menu);
    PostMessageW(window_, WM_NULL, 0, 0);
    if (selected) command(static_cast<WORD>(selected));
}

void App::command(WORD id) {
    switch (id) {
    case libraryCommand: show(); break;
    case importFile: show(); import(false); break;
    case importFolder: show(); import(true); break;
    case applyCommand: apply(); break;
    case stopCommand: stop(); break;
    case startupCommand: {
        try {
            const bool enabled = !startup_enabled();
            set_startup(enabled);
            notice(enabled ? L"已开启开机自启动。" : L"已关闭开机自启动。");
        } catch (const std::exception& error) { notice(error_text(error)); }
        refresh_controls();
        break;
    }
    case exitCommand: DestroyWindow(window_); break;
    }
}

void App::refresh_library(int selected) const {
    SendMessageW(wallpapers_, LB_RESETCONTENT, 0, 0);
    for (const auto& entry : settings_.entries)
        SendMessageW(wallpapers_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(entry.name.c_str()));
    if (selected >= 0) SendMessageW(wallpapers_, LB_SETCURSEL, selected, 0);
    refresh_controls();
}

void App::refresh_screens() {
    SendMessageW(screenPicker_, CB_RESETCONTENT, 0, 0);
    SendMessageW(screenPicker_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"全部屏幕"));
    for (const auto& display : screens_) {
        const auto size = std::to_wstring(display.rect.right - display.rect.left) + L" × " +
            std::to_wstring(display.rect.bottom - display.rect.top);
        const auto label = display.name + L" · " + size + (display.primary ? L" · 主屏" : L" · 副屏");
        SendMessageW(screenPicker_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
    }
    SendMessageW(screenPicker_, CB_SETCURSEL, 0, 0);
}

void App::refresh_controls() const {
    const bool idle = !change_ && settingsReadable_;
    const bool selected = SendMessageW(wallpapers_, LB_GETCURSEL, 0, 0) != LB_ERR;
    EnableWindow(files_, idle);
    EnableWindow(folders_, idle);
    EnableWindow(applyButton_, idle && selected && !screens_.empty());
    EnableWindow(stopButton_, settingsReadable_);
    SendMessageW(startupButton_, BM_SETCHECK, startup_enabled() ? BST_CHECKED : BST_UNCHECKED, 0);
}

void App::notice(std::wstring text) {
    if (status_) SetWindowTextW(status_, text.c_str());
}

void App::post(std::function<void()> callback) {
    if (closing_) return;
    callbacks_.push_back(std::move(callback));
    PostMessageW(window_, callbackMessage, 0, 0);
}

void App::import(bool folder) {
    if (change_ || !settingsReadable_) return;
    if (const auto path = select_import(window_, folder)) {
        const auto entry = library_.import(settings_, *path);
        refresh_library(static_cast<int>(settings_.entries.size()) - 1);
        notice(L"已导入 " + entry.name + L"。");
    }
}

void App::apply() {
    if (change_ || !settingsReadable_ || screens_.empty()) return;
    const auto index = SendMessageW(wallpapers_, LB_GETCURSEL, 0, 0);
    const auto screen = SendMessageW(screenPicker_, CB_GETCURSEL, 0, 0);
    if (index < 0 || static_cast<size_t>(index) >= settings_.entries.size() ||
        screen < 0 || static_cast<size_t>(screen) > screens_.size()) return;
    const auto& entry = settings_.entries[index];
    auto next = settings_;
    if (screen == 0) {
        next.assign_all(entry.id);
    } else {
        const auto& display = screens_[static_cast<size_t>(screen - 1)];
        if (!display.persistent) {
            notice(L"Windows 未返回此屏幕的设备标识。可将壁纸应用到全部屏幕。");
            return;
        }
        next.assign_screen(display.key, entry.id);
    }
    retries_ = 0;
    crashRetries_ = 0;
    environmentFailure_ = S_OK;
    KillTimer(window_, retryTimer);
    begin(std::move(next), true, screen == 0 ? std::wstring_view{} : screens_[static_cast<size_t>(screen - 1)].key);
}

void App::stop() {
    if (!settingsReadable_) return;
    auto next = settings_;
    next.assign_all({});
    library_.save(next);
    abort_change();
    KillTimer(window_, retryTimer);
    settings_ = std::move(next);
    for (auto& [key, slot] : slots_) {
        slot.view.reset();
        slot.loaded.clear();
    }
    release_idle();
    notice(L"已恢复系统壁纸。");
    refresh_controls();
}

void App::topology() {
    abort_change();
    KillTimer(window_, retryTimer);
    screens_ = connected_displays();
    refresh_screens();
    std::erase_if(slots_, [this](const auto& item) {
        return std::ranges::find(screens_, item.first, &Display::key) == screens_.end();
    });
    for (const auto& display : screens_) {
        if (auto found = slots_.find(display.key); found != slots_.end()) {
            auto& slot = found->second;
            slot.display = display;
            if (slot.view) {
                if (desktop_ && place_wallpaper_window(slot.view->window(), *desktop_, display)) {
                    slot.view->resize();
                } else {
                    slot.view.reset();
                    slot.loaded.clear();
                }
            }
        } else {
            const bool firstInUse = std::ranges::any_of(slots_, [](const auto& item) { return item.second.profile == 1; });
            slots_.emplace(display.key, Slot{display, firstInUse ? 2u : 1u, {}, {}});
        }
    }
    if (desktop_ && !desktop_->valid()) desktop_.reset();
    environmentFailure_ = S_OK;
    restore();
}

void App::sync_shell_hook() {
    if (shellHook_) { UnhookWinEvent(shellHook_); shellHook_ = nullptr; }
    if (!desktop_ || !desktop_->valid()) return;
    DWORD process{};
    GetWindowThreadProcessId(desktop_->background, &process);
    if (process) shellHook_ = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY,
        nullptr, window_event, process, 0, WINEVENT_OUTOFCONTEXT);
}

void App::restore() {
    if (!change_ && settingsReadable_) begin(settings_, false);
    else release_idle();
}

void App::begin(Settings next, bool commit, std::wstring_view target) {
    Change change{std::move(next), {}, {}, ++generation_, commit, false};
    for (const auto& screen : screens_) {
        if (!target.empty() && target != screen.key) continue;
        const auto& slot = slots_.at(screen.key);
        const auto desired = change.next.wallpaper_for(screen.key);
        if (slot.loaded != desired) change.remaining.push_back(screen.key);
    }
    change_ = std::move(change);
    if (!change_->remaining.empty()) notice(commit ? L"正在应用壁纸…" : L"正在恢复壁纸…");
    refresh_controls();
    advance();
}

void App::advance() {
    while (change_ && !change_->remaining.empty()) {
        const auto key = change_->remaining.front();
        auto& slot = slots_.at(key);
        const auto id = change_->next.wallpaper_for(key);
        change_->touched.push_back(key);
        if (id.empty()) {
            slot.view.reset();
            slot.loaded.clear();
            change_->remaining.pop_front();
            continue;
        }
        if (!desktop_ || !desktop_->valid()) {
            desktop_ = find_desktop_layer();
            sync_shell_hook();
        }
        if (!desktop_) {
            if (change_->commit) {
                abort_change();
                notice(L"桌面层尚未就绪。系统壁纸仍可使用，请稍后重试。");
            } else {
                change_.reset();
                notice(retries_ < 5 ? L"正在等待 Windows 桌面就绪。"
                    : L"无法挂载 Windows 桌面。系统壁纸仍可使用。");
            }
            if (retries_++ < 5) SetTimer(window_, retryTimer, 1000 + retries_ * 500, nullptr);
            release_idle();
            refresh_controls();
            return;
        }
        const auto entry = change_->next.find(id);
        const auto token = change_->token;
        SetTimer(window_, deadlineTimer, 15000, nullptr);
        if (entry) play(key, *entry, token);
        else post([this, token, key] { result(token, key, HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)); });
        return;
    }
    if (!change_) return;
    const auto failures = change_->failures;
    const auto worked = !change_->touched.empty();
    if (change_->commit) {
        try {
            library_.save(change_->next);
            settings_ = std::move(change_->next);
            notice(deskgo_desktop_window() ? L"已应用壁纸。若背景静止，请在腾讯桌面整理中开启「兼容第三方桌面壁纸」。" : L"已应用壁纸。");
        } catch (const std::exception& error) {
            abort_change();
            notice(error_text(error));
            restore();
            return;
        }
    } else if (failures) {
        notice(FAILED(environmentFailure_) ? L"无法启动 WebView2。请确认 Microsoft Edge WebView2 Runtime 已安装。"
            : L"部分壁纸无法恢复。对应屏幕将显示系统壁纸。");
    } else if (worked) {
        notice(L"已恢复保存的壁纸。");
    }
    environmentReady_ = {};
    change_.reset();
    release_idle();
    update_playback();
    refresh_controls();
}

void App::result(unsigned token, const std::wstring& key, HRESULT hr) {
    if (!change_ || change_->token != token || change_->remaining.empty() || change_->remaining.front() != key)
        return;
    KillTimer(window_, deadlineTimer);
    auto& slot = slots_.at(key);
    if (SUCCEEDED(hr)) {
        slot.loaded = change_->next.wallpaper_for(key);
    } else if (change_->commit) {
        const auto failedEnvironment = FAILED(environmentFailure_);
        abort_change();
        release_idle();
        restore();
        notice(failedEnvironment ? L"无法启动 WebView2。请确认 Microsoft Edge WebView2 Runtime 已安装。"
            : L"无法加载所选壁纸，正在恢复原来的分配。");
        return;
    } else {
        slot.view.reset();
        slot.loaded.clear();
        change_->failures = true;
    }
    change_->remaining.pop_front();
    advance();
}

void App::abort_change() {
    if (!change_) return;
    KillTimer(window_, deadlineTimer);
    for (const auto& key : change_->touched) {
        auto& slot = slots_.at(key);
        slot.view.reset();
        slot.loaded.clear();
    }
    environmentReady_ = {};
    change_.reset();
}

void App::play(const std::wstring& key, const Entry& entry, unsigned token) {
    const auto done = [this, key, token](HRESULT hr) {
        post([this, key, token, hr] { result(token, key, hr); });
    };
    const auto start = [this, key, token, entry, done](HRESULT hr) {
        if (!change_ || change_->token != token || change_->remaining.empty() || change_->remaining.front() != key)
            return;
        if (FAILED(hr)) { done(hr); return; }
        auto& slot = slots_.at(key);
        if (slot.view) {
            slot.view->navigate(entry, done);
            return;
        }
        if (!desktop_ || !desktop_->valid()) { done(E_HANDLE); return; }
        const auto host = create_wallpaper_window(*desktop_, slot.display);
        if (!host) { done(E_HANDLE); return; }
        slot.view = std::make_shared<WallpaperView>(host, desktop_->anchor, library_);
        update_playback();
        const std::weak_ptr view(slot.view);
        slot.view->initialize(environment_.Get(), slot.profile,
            [view, entry, done](HRESULT status) {
                if (FAILED(status)) { done(status); return; }
                if (const auto live = view.lock()) live->navigate(entry, done);
            }, [this, profile = slot.profile, view](bool browser) {
                post([this, profile, view, browser] { if (!view.expired()) renderer_crashed(profile, browser); });
            });
    };
    if (environment_) {
        start(S_OK);
    } else {
        environmentReady_ = start;
        ensure_environment();
    }
}

void App::ensure_environment() {
    if (environmentLoading_) return;
    const auto finish = [this](HRESULT result, ComPtr<ICoreWebView2Environment> environment) {
        environmentLoading_ = false;
        environmentFailure_ = result;
        environment_ = std::move(environment);
        if (auto ready = std::exchange(environmentReady_, {})) ready(result);
        else release_idle();
    };
    environmentLoading_ = true;
    std::error_code error;
    const auto data = root_ / L"WebView";
    std::filesystem::create_directories(data, error);
    if (error) {
        finish(E_ACCESSDENIED, {});
        return;
    }
    const std::weak_ptr lifetime(lifetime_);
    const auto hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, data.c_str(), nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, finish, lifetime](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                if (!lifetime.expired()) {
                    ComPtr<ICoreWebView2Environment> ready(environment);
                    post([finish, result, ready] { finish(result, ready); });
                }
                return S_OK;
            }).Get());
    if (FAILED(hr)) finish(hr, {});
}

void App::renderer_crashed(unsigned profile, bool browser) {
    abort_change();
    for (auto& [key, slot] : slots_) {
        if (browser || slot.profile == profile) {
            slot.view.reset();
            slot.loaded.clear();
        }
    }
    if (browser) environment_.Reset();
    release_idle();
    const auto now = GetTickCount64();
    if (now - lastCrash_ >= 60000) crashRetries_ = 0;
    lastCrash_ = now;
    if (crashRetries_++ < 2) {
        SetTimer(window_, retryTimer, 1250, nullptr);
        notice(L"壁纸渲染已中断，正在恢复。");
    } else {
        notice(L"壁纸渲染多次中断。请选择壁纸重新应用。");
    }
    refresh_controls();
}

void App::update_playback() {
    const bool playing = std::ranges::any_of(slots_, [](const auto& item) { return item.second.view != nullptr; });
    if (playing && !foregroundHook_) {
        foregroundHook_ = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
            nullptr, window_event, 0, 0, WINEVENT_OUTOFCONTEXT);
        locationHook_ = SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE,
            nullptr, window_event, 0, 0, WINEVENT_OUTOFCONTEXT);
    }
    if (!playing) {
        if (foregroundHook_) UnhookWinEvent(std::exchange(foregroundHook_, nullptr));
        if (locationHook_) UnhookWinEvent(std::exchange(locationHook_, nullptr));
        return;
    }
    const auto foreground = foreground_cover();
    for (const auto& [key, slot] : slots_) {
        if (slot.view) slot.view->pause(locked_ || (foreground && covers(*foreground, slot.display.rect)));
    }
}

void App::release_idle() {
    const bool playing = std::ranges::any_of(slots_, [](const auto& item) { return item.second.view != nullptr; });
    if (!playing && !environmentReady_) {
        environment_.Reset();
        if (shellHook_) UnhookWinEvent(std::exchange(shellHook_, nullptr));
        desktop_.reset();
    }
    update_playback();
}

}
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR command, int) {
    const bool quiet = std::wstring_view(command) == L"--autostart";
    const auto mutex = CreateMutexW(nullptr, FALSE, L"Local\\Paper.LiveWallpaper");
    const auto duplicate = mutex && GetLastError() == ERROR_ALREADY_EXISTS;
    if (duplicate || !mutex) {
        if (duplicate && !quiet) {
            if (const auto window = FindWindowW(paper::appClass, nullptr))
                PostMessageW(window, paper::showMessage, 0, 0);
        }
        if (mutex) CloseHandle(mutex);
        return duplicate ? 0 : 1;
    }
    const auto apartment = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int result = 1;
    if (SUCCEEDED(apartment)) {
        try {
            // Keep the existing Run value so Windows retains its startup approval state.
            wchar_t previous[260]{};
            DWORD bytes = sizeof(previous);
            if (RegGetValueW(HKEY_CURRENT_USER, paper::runKey, paper::runName, RRF_RT_REG_SZ,
                    nullptr, previous, &bytes) == ERROR_SUCCESS &&
                std::wstring_view(previous).ends_with(L"\\Paper.exe\" --autostart")) {
                paper::set_startup(true);
            }
            paper::App app(paper::data_root());
            result = app.run(quiet);
        } catch (const std::exception& error) {
            MessageBoxW(nullptr, paper::error_text(error).c_str(), paper::appTitle, MB_ICONERROR | MB_OK);
        }
        CoUninitialize();
    }
    CloseHandle(mutex);
    return result;
}
