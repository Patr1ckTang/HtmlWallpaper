#include "library.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

using namespace paper;

void expect(bool condition, const char* detail) {
    if (!condition) throw std::runtime_error(detail);
}

struct ScratchFolder {
    std::filesystem::path path = std::filesystem::absolute("build/test-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ScratchFolder() { std::filesystem::create_directories(path); }
    ~ScratchFolder() { std::error_code ignored; std::filesystem::remove_all(path, ignored); }
};

int main() try {
    ScratchFolder scratch;
    const auto source = scratch.path / L"wallpaper source";
    std::filesystem::create_directories(source / L"assets");
    std::ofstream(source / L"index.html") << "<script src='assets/main.js'></script>";
    std::ofstream(source / L"assets" / L"main.js") << "console.log('local');";
    std::ofstream(scratch.path / L"solo.HTM") << "<h1>Solo</h1>";
    std::ofstream(scratch.path / L"outside.txt") << "outside";

    Library library(scratch.path / L"library");
    auto settings = library.load();
    const auto folder = library.import(settings, source);
    const auto solo = library.import(settings, scratch.path / L"solo.HTM");
    expect(settings.entries.size() == 2 && folder.id != solo.id, "Independent imports must create two entries");
    std::filesystem::remove(source / L"assets" / L"main.js");
    expect(library.resource(folder.id, L"/assets/main.js").has_value(), "Pack assets must survive removal of the source");
    expect(library.resource(solo.id, L"/solo.HTM").has_value(), "A standalone HTML file must keep its entry name");
    expect(!library.resource(folder.id, L"/../../outside.txt"), "A resource cannot escape its wallpaper directory");
    expect(!library.resource(folder.id, L"/assets%5cmain.js"), "Encoded backslashes must not act as separators");
    expect(!library.resource(folder.id, L"/index.html::$DATA"), "Alternate file streams must be rejected");

    settings.assign_all(folder.id);
    settings.assign_screen(L"panel-B", solo.id);
    library.save(settings);
    const auto restored = library.load();
    expect(restored.wallpaper_for(L"panel-B") == solo.id, "The second screen must restore its own wallpaper");
    expect(restored.wallpaper_for(L"panel-A") == folder.id, "Changing one screen must preserve the other");
    settings.assign_all(solo.id);
    expect(settings.wallpaper_for(L"panel-A") == solo.id && settings.wallpaper_for(L"panel-B") == solo.id,
        "Applying to all screens must override individual selections");
    settings.assign_all("");
    expect(settings.wallpaper_for(L"panel-A").empty() && settings.wallpaper_for(L"panel-B").empty(),
        "Stopping must clear all active assignments");
    bool rejected = false;
    try { library.import(settings, scratch.path / L"outside.txt"); }
    catch (const std::exception&) { rejected = true; }
    expect(rejected && settings.entries.size() == 2, "Invalid imports must leave the library intact");
    std::cout << "All library and display assignment checks passed.\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
