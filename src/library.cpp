#include "library.h"

#include <windows.h>
#include <objbase.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>
#include <stdexcept>

namespace paper {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

bool valid_id(std::string_view id) {
    return id.size() == 32 && id.find_first_not_of("0123456789abcdef") == id.npos;
}

std::string new_id() {
    GUID guid{};
    wchar_t text[39]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, 39))
        throw std::runtime_error("无法创建壁纸 ID。");
    std::string id;
    for (const auto ch : text) {
        if (ch >= L'0' && ch <= L'9') id.push_back(static_cast<char>(ch));
        if (ch >= L'A' && ch <= L'F') id.push_back(static_cast<char>(ch - L'A' + 'a'));
        if (ch >= L'a' && ch <= L'f') id.push_back(static_cast<char>(ch));
    }
    return id;
}

bool safe_component(std::wstring_view name) {
    if (name.empty() || name.back() == L'.' || name.back() == L' ' ||
        name.find_first_of(L"<>:\"/\\|?*") != name.npos ||
        std::ranges::any_of(name, [](wchar_t ch) { return ch < 32; })) return false;
    std::wstring base(name.substr(0, name.find(L'.')));
    while (!base.empty() && base.back() == L' ') base.pop_back();
    if (!base.empty()) CharUpperBuffW(base.data(), static_cast<DWORD>(base.size()));
    if (base == L"CON" || base == L"PRN" || base == L"AUX" || base == L"NUL" ||
        base == L"CONIN$" || base == L"CONOUT$") return false;
    return !(base.size() == 4 && (base.starts_with(L"COM") || base.starts_with(L"LPT")) &&
        std::wstring_view(L"123456789¹²³").find(base.back()) != base.npos);
}

DWORD checked_attributes(const fs::path& path) {
    const auto attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        throw std::runtime_error("无法读取文件，或目录包含链接。");
    return attributes;
}

bool html_extension(const fs::path& path) {
    const auto extension = path.extension().wstring();
    return _wcsicmp(extension.c_str(), L".html") == 0 || _wcsicmp(extension.c_str(), L".htm") == 0;
}

bool contains_directory(const fs::path& parent, const fs::path& other) {
    auto current = other.begin();
    for (const auto& component : parent) {
        if (current == other.end() || _wcsicmp(component.c_str(), current->c_str()) != 0)
            return false;
        ++current;
    }
    return true;
}

int unhex(char ch) {
    constexpr std::string_view lower = "0123456789abcdef";
    if (ch >= 'A' && ch <= 'F') ch = static_cast<char>(ch - 'A' + 'a');
    const auto position = lower.find(ch);
    return position == lower.npos ? -1 : static_cast<int>(position);
}

std::optional<std::wstring> decode_path(std::wstring_view path) {
    const auto encoded = utf8(path.substr(0, path.find_first_of(L"?#")));
    std::string decoded;
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] != '%') {
            decoded.push_back(encoded[i]);
            continue;
        }
        if (i + 2 >= encoded.size()) return std::nullopt;
        const int high = unhex(encoded[i + 1]), low = unhex(encoded[i + 2]);
        if (high < 0 || low < 0) return std::nullopt;
        const auto ch = static_cast<char>(high * 16 + low);
        if (ch == '/' || ch == '\\') return std::nullopt;
        decoded.push_back(ch);
        i += 2;
    }
    try { return from_utf8(decoded); }
    catch (const std::runtime_error&) { return std::nullopt; }
}

}

std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const auto size = static_cast<int>(value.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), size, nullptr, 0, nullptr, nullptr);
    if (!count) throw std::runtime_error("文件名不是有效的 Unicode。");
    std::string result(count, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), size, result.data(), count, nullptr, nullptr);
    return result;
}

std::wstring from_utf8(std::string_view value) {
    if (value.empty()) return {};
    const auto size = static_cast<int>(value.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), size, nullptr, 0);
    if (!count) throw std::runtime_error("无效的 UTF-8。");
    std::wstring result(count, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), size, result.data(), count);
    return result;
}

std::wstring encode_url_segment(std::wstring_view segment) {
    constexpr wchar_t hex[] = L"0123456789ABCDEF";
    std::wstring result;
    for (const unsigned char ch : utf8(segment)) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            result.push_back(ch);
        } else {
            result += {L'%', hex[ch >> 4], hex[ch & 15]};
        }
    }
    return result;
}

const Entry* Settings::find(std::string_view id) const {
    const auto it = std::ranges::find(entries, id, &Entry::id);
    return it == entries.end() ? nullptr : &*it;
}

std::string Settings::wallpaper_for(std::wstring_view screen) const {
    const auto it = screens.find(screen);
    return it == screens.end() ? shared : it->second;
}

void Settings::assign_all(std::string id) {
    shared = std::move(id);
    screens.clear();
}

void Settings::assign_screen(std::wstring screen, std::string id) {
    screens.insert_or_assign(std::move(screen), std::move(id));
}

Library::Library(fs::path root) : root_(std::move(root)) {}

Settings Library::load() const {
    const auto config = root_ / L"settings.json";
    if (!fs::exists(config)) return {};
    std::ifstream input(config, std::ios::binary);
    const auto document = json::parse(input);
    if (!document.is_object() || document.value("version", 0) != 1)
        throw std::runtime_error("壁纸库配置版本无法读取。");
    Settings settings;
    for (const auto& item : document.at("wallpapers")) {
        Entry entry{item.at("id").get<std::string>(),
            from_utf8(item.at("name").get<std::string>()),
            from_utf8(item.at("file").get<std::string>())};
        if (valid_id(entry.id) && safe_component(entry.file) && html_extension(entry.file) &&
            !settings.find(entry.id)) settings.entries.push_back(std::move(entry));
    }
    const auto shared = document.value("shared", std::string{});
    if (settings.find(shared)) settings.shared = shared;
    for (const auto& [screen, value] : document.at("screens").items()) {
        const auto id = value.get<std::string>();
        if (id.empty() || settings.find(id)) settings.screens.emplace(from_utf8(screen), id);
    }
    return settings;
}

void Library::save(const Settings& settings) const {
    json entries = json::array();
    json screens = json::object();
    for (const auto& entry : settings.entries) {
        entries.push_back({{"id", entry.id}, {"name", utf8(entry.name)}, {"file", utf8(entry.file)}});
    }
    for (const auto& [screen, id] : settings.screens) screens[utf8(screen)] = id;
    const json document = {{"version", 1}, {"wallpapers", entries}, {"shared", settings.shared}, {"screens", screens}};
    fs::create_directories(root_);
    const auto pending = root_ / L"settings.tmp";
    const auto target = root_ / L"settings.json";
    {
        std::ofstream output;
        output.exceptions(std::ios::failbit | std::ios::badbit);
        output.open(pending, std::ios::binary | std::ios::trunc);
        output << document.dump(2) << '\n';
        output.close();
    }
    if (!MoveFileExW(pending.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        throw std::runtime_error("无法保存壁纸库配置。");
}

Entry Library::import(Settings& settings, const fs::path& source) const {
    const auto input = fs::absolute(source).lexically_normal();
    const auto drive = GetDriveTypeW(input.root_path().c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_CDROM && drive != DRIVE_RAMDISK)
        throw std::runtime_error("请选择本地壁纸文件或目录。");
    const bool folder = (checked_attributes(input) & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const auto html = folder ? input / L"index.html" : input;
    if (!html_extension(html) || (checked_attributes(html) & FILE_ATTRIBUTE_DIRECTORY))
        throw std::runtime_error("请选择 HTML 文件，或包含 index.html 的目录。");
    if (folder && contains_directory(fs::canonical(input), fs::weakly_canonical(root_)))
        throw std::runtime_error("请选择壁纸库目录之外的资源目录。");

    const Entry entry{new_id(), folder ? input.filename().wstring() : html.stem().wstring(), html.filename().wstring()};
    const auto wallpapers = root_ / L"Wallpapers";
    const auto destination = wallpapers / entry.id;
    const auto staging = wallpapers / (".import-" + entry.id);
    fs::create_directories(staging);
    bool moved = false;
    try {
        if (folder) {
            for (const auto& item : fs::recursive_directory_iterator(input)) {
                const auto attributes = checked_attributes(item.path());
                const auto output = staging / item.path().lexically_relative(input);
                if (attributes & FILE_ATTRIBUTE_DIRECTORY) fs::create_directory(output);
                else fs::copy_file(item.path(), output);
            }
        } else {
            fs::copy_file(html, staging / entry.file);
        }
        auto next = settings;
        next.entries.push_back(entry);
        fs::rename(staging, destination);
        moved = true;
        save(next);
        settings = std::move(next);
    } catch (...) {
        std::error_code ignored;
        fs::remove_all(moved ? destination : staging, ignored);
        throw;
    }
    return entry;
}

std::optional<fs::path> Library::resource(std::string_view id, std::wstring_view urlPath) const {
    if (!valid_id(id) || !urlPath.starts_with(L'/')) return std::nullopt;
    const auto decoded = decode_path(urlPath.substr(1));
    if (!decoded || decoded->empty()) return std::nullopt;
    auto path = root_ / L"Wallpapers" / id;
    try {
        if (!(checked_attributes(path) & FILE_ATTRIBUTE_DIRECTORY)) return std::nullopt;
        std::wstring_view remaining(*decoded);
        while (!remaining.empty()) {
            const auto separator = remaining.find(L'/');
            const auto name = remaining.substr(0, separator);
            if (!safe_component(name)) return std::nullopt;
            path /= name;
            const bool directory = (checked_attributes(path) & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (separator == remaining.npos) return directory ? std::nullopt : std::optional(path);
            if (!directory) return std::nullopt;
            remaining.remove_prefix(separator + 1);
        }
    } catch (const std::runtime_error&) {}
    return std::nullopt;
}

}
