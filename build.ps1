param([switch]$Test, [switch]$Package, [switch]$DesktopTest)

$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    $visualStudio = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $visualStudio) { throw 'Visual Studio 2022 with the C++ desktop workload is required.' }
    $vsDevCmd = Join-Path $visualStudio 'Common7\Tools\VsDevCmd.bat'
    $packages = @('microsoft.web.webview2/1.0.4314.35', 'nlohmann.json/3.12.0')
    New-Item -ItemType Directory -Force -Path '.deps', 'build' | Out-Null
    foreach ($dependency in $packages) {
        $name, $version = $dependency.Split('/')
        $destination = ".deps\$name.$version"
        if (Test-Path -LiteralPath "$destination\build\native\include") { continue }
        $archive = "$destination.zip"
        $uri = "https://api.nuget.org/v3-flatcontainer/$dependency/$name.$version.nupkg"
        Invoke-WebRequest -Uri $uri -OutFile $archive
        Expand-Archive -LiteralPath $archive -DestinationPath $destination -Force
    }

    $webview = '.deps\microsoft.web.webview2.1.0.4314.35\build\native'
    $json = '.deps\nlohmann.json.3.12.0\build\native'
    $setup = 'call "{0}" -no_logo -arch=x64 -host_arch=x64' -f $vsDevCmd
    $flags = '/nologo /std:c++20 /EHsc /utf-8 /W4 /MT /O2 /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_WIN32_WINNT=0x0A00 /Isrc'
    $includes = "/I$json\include /I$webview\include"
    if ($Test) {
        & cmd.exe /d /c "$setup && cl $flags $includes /Fo:build\ /Fe:build\state_tests.exe tests\state_tests.cpp src\library.cpp ole32.lib user32.lib && build\state_tests.exe"
        if ($LASTEXITCODE -ne 0) { throw "State tests failed ($LASTEXITCODE)." }
    }
    $system = 'user32.lib gdi32.lib ole32.lib oleaut32.lib shell32.lib shlwapi.lib advapi32.lib dwmapi.lib wtsapi32.lib version.lib'
    & cmd.exe /d /c "$setup && rc /nologo /fo build\HtmlWallpaper.res src\HtmlWallpaper.rc"
    if ($LASTEXITCODE -ne 0) { throw "Icon compilation failed ($LASTEXITCODE)." }
    $link = '/link /SUBSYSTEM:WINDOWS /MANIFEST:EMBED /MANIFESTINPUT:src\HtmlWallpaper.manifest'
    & cmd.exe /d /c "$setup && cl $flags $includes /Fo:build\ /Fe:build\HtmlWallpaper.exe src\app.cpp src\desktop.cpp src\library.cpp src\renderer.cpp $webview\x64\WebView2LoaderStatic.lib $system build\HtmlWallpaper.res $link"
    if ($LASTEXITCODE -ne 0) { throw "HtmlWallpaper failed to build ($LASTEXITCODE)." }
    if ($DesktopTest) {
        & cmd.exe /d /c "$setup && cl $flags $includes /Fo:build\ /Fe:build\HtmlWallpaper-desktop-test.exe tests\desktop_smoke_main.cpp src\desktop.cpp src\library.cpp src\renderer.cpp $webview\x64\WebView2LoaderStatic.lib $system build\HtmlWallpaper.res $link"
        if ($LASTEXITCODE -ne 0) { throw "Desktop test build failed ($LASTEXITCODE)." }
        $desktopShell = New-Object -ComObject Shell.Application
        $desktopShell.MinimizeAll()
        try {
            & python.exe tests\desktop_smoke.py
            if ($LASTEXITCODE -ne 0) { throw "Desktop smoke test failed ($LASTEXITCODE)." }
        } finally {
            $desktopShell.UndoMinimizeALL()
        }
    }
    if ($Package) {
        New-Item -ItemType Directory -Force -Path 'dist' | Out-Null
        Compress-Archive -Path 'build\HtmlWallpaper.exe', 'examples', 'assets', 'README.md', 'THIRD-PARTY-NOTICES.md' -DestinationPath 'dist\HtmlWallpaper-win-x64.zip' -Force
    }
} finally {
    Pop-Location
}
