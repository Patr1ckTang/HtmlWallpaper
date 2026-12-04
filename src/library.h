#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace paper {

struct Entry {
    std::string id;
    std::wstring name;
    std::wstring file;
};

struct Settings {
    std::vector<Entry> entries;
    std::string shared;
    std::map<std::wstring, std::string, std::less<>> screens;

    const Entry* find(std::string_view id) const;
    std::string wallpaper_for(std::wstring_view screen) const;
    void assign_all(std::string id);
    void assign_screen(std::wstring screen, std::string id);
};

class Library {
public:
    explicit Library(std::filesystem::path root);
    Settings load() const;
    void save(const Settings& settings) const;
    Entry import(Settings& settings, const std::filesystem::path& source) const;
    std::optional<std::filesystem::path> resource(std::string_view id, std::wstring_view urlPath) const;

private:
    std::filesystem::path root_;
};

std::string utf8(std::wstring_view value);
std::wstring from_utf8(std::string_view value);
std::wstring encode_url_segment(std::wstring_view segment);

}
