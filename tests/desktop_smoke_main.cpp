// Run the production window and wallpaper code with a temporary wallpaper library.
#define wWinMain paper_production_entrypoint
#include "../src/app.cpp"
#undef wWinMain

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    std::wstring path(32768, L'\0');
    const auto length = GetEnvironmentVariableW(L"PAPER_TEST_PROFILE", path.data(), static_cast<DWORD>(path.size()));
    if (length == 0 || length >= path.size()) return 2;
    path.resize(length);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 3;
    int result{};
    {
        paper::App app(path);
        result = app.run(true);
    }
    CoUninitialize();
    return result;
}
