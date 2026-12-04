# HtmlWallpaper

轻量的 Windows 11 本地 HTML 动态壁纸工具，支持两块屏幕独立播放。

A lightweight Windows 11 app for local HTML live wallpapers, with independent playback on up to two displays.

![ChatGPT 标志旋转壁纸 / ChatGPT logo spin wallpaper](assets/ChatGPT-Logo-Spin-preview.gif)

[下载最新版 / Download latest release](https://github.com/Patr1ckTang/HtmlWallpaper/releases/latest) · [查看壁纸源码 / View wallpaper source](examples/ChatGPT-Logo-Spin.html)

## 功能 / Features

| 中文 | English |
| --- | --- |
| 导入单个 HTML，或导入含有 index.html、CSS、JS 和图片的目录。 | Import a single HTML file or a folder containing index.html, CSS, JavaScript, and images. |
| 两块扩展屏幕可共用壁纸，也可各自设置。 | Use one wallpaper on both extended displays or assign a different one to each. |
| 通过系统托盘打开壁纸库、切换壁纸或停止播放，可选登录后自动恢复。 | Open the library, switch wallpapers, or stop playback from the system tray. Optionally restore wallpapers at sign-in. |
| 播放只使用本地素材，页面的远程请求会被拦截。 | Playback uses local assets. Remote page requests are blocked. |

## 快速开始 / Quick start

1. 下载并解压 **HtmlWallpaper-win-x64.zip**，运行 **HtmlWallpaper.exe**。需要 Windows 11 x64 和 [Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/)。

   Download and extract **HtmlWallpaper-win-x64.zip**, then run **HtmlWallpaper.exe**. Requires Windows 11 x64 and the [Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/).

2. 选择「导入 HTML」，打开包内的 **examples/ChatGPT-Logo-Spin.html**。导入壁纸目录时选择「导入目录」，并将入口命名为 **index.html**。

   Choose **导入 HTML** (Import HTML) and open **examples/ChatGPT-Logo-Spin.html** from the ZIP. For a folder-based wallpaper, choose **导入目录** (Import Folder) and name its entry point **index.html**.

3. 从列表选中壁纸，选择「全部屏幕」或指定显示器，再点「应用壁纸」。需要自动恢复时勾选「开机自启动」。

   Select a wallpaper, choose **全部屏幕** (All Displays) or an individual display, then click **应用壁纸** (Apply Wallpaper). Enable **开机自启动** (Start at Sign-in) to restore it automatically.

如果使用腾讯桌面整理，在其「设置中心 → 桌面整理」勾选「兼容第三方桌面壁纸」。程序界面目前为中文。

If you use Tencent DeskGo, enable **兼容第三方桌面壁纸** (Third-party wallpaper compatibility) in its desktop organization settings. The app interface is currently in Chinese.

新安装的壁纸库和配置位于 **%LocalAppData%\HtmlWallpaper**，旧版用户沿用 **%LocalAppData%\Paper**。

New installations store the library and settings in **%LocalAppData%\HtmlWallpaper**. Existing Paper installations continue to use **%LocalAppData%\Paper**.

## 构建 / Build

安装 Visual Studio 2022 的 C++ 桌面开发工具和 Windows SDK。首次构建会从 NuGet 下载固定版本的依赖。

Install Visual Studio 2022 with the Desktop development with C++ workload and a Windows SDK. The first build downloads pinned dependencies from NuGet.

    .\build.ps1 -Test -Package

程序输出到 **build\HtmlWallpaper.exe**，发布包输出到 **dist\HtmlWallpaper-win-x64.zip**。接有两块扩展屏幕时，可安装 Python 并运行 **.\build.ps1 -DesktopTest** 做实机测试。

The executable is written to **build\HtmlWallpaper.exe** and the ZIP to **dist\HtmlWallpaper-win-x64.zip**. To run the desktop smoke test, install Python, connect two extended displays, and run **.\build.ps1 -DesktopTest**.

## 标志说明 / Branding

ChatGPT 标志仅出现于示例壁纸。HtmlWallpaper 是独立项目，与 OpenAI 无隶属或背书关系。

The ChatGPT logo appears in the sample wallpaper. HtmlWallpaper is an independent project and is not affiliated with or endorsed by OpenAI.
