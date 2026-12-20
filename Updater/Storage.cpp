#include "Update.h"
#include <chrono>
#include <fstream>
#include <meojson/json.hpp>
#include <sstream>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace update
{
// Bridge UTF-8 metadata and native filesystem paths.
std::string utf8(const Path& p)
{
    auto text = p.u8string();
    return { reinterpret_cast<const char*>(text.data()), text.size() };
}

// Decode paths written by the CLI even when the helper uses another locale.
Path path(const std::string& s)
{
    return Path(std::u8string(s.begin(), s.end()));
}

// Allow deeply nested files under a trusted root without changing stored installation paths.
Path tree_path(const Path& root)
{
#ifdef _WIN32
    const auto full = fs::absolute(root).lexically_normal().make_preferred().native();
    if (full.starts_with(LR"(\\?\)")) {
        return full;
    }
    if (full.starts_with(LR"(\\)")) {
        return LR"(\\?\UNC\)" + full.substr(2);
    }
    return LR"(\\?\)" + full;
#else
    return root;
#endif
}

// Read a complete metadata file before parsing it.
std::string read_file(const Path& file)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) {
        throw std::runtime_error("Cannot open " + utf8(file));
    }
    return std::string(std::istreambuf_iterator<char>(in), { });
}

// Publish a flushed file by replacement, preserving the last good transaction on failure.
void write_file(const Path& file, const std::string& content)
{
    fs::create_directories(file.parent_path());
    auto tmp = file;
    tmp += "." + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".tmp";
    if (fs::exists(fs::symlink_status(tmp))) {
        throw std::runtime_error("Temporary metadata file already exists");
    }
    std::ofstream out;
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.open(tmp, std::ios::binary);
    out << content;
    out.close();
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(tmp);
        throw std::runtime_error("Cannot replace metadata file");
    }
#else
    int fd = open(tmp.c_str(), O_RDONLY);
    if (fd < 0) {
        throw std::runtime_error("Cannot flush metadata");
    }
    int result = fsync(fd);
    close(fd);
    if (result != 0) {
        throw std::runtime_error("Cannot flush metadata");
    }
    fs::rename(tmp, file);
    fd = open(file.parent_path().c_str(), O_RDONLY);
    if (fd >= 0) {
        fsync(fd);
        close(fd);
    }
#endif
}

// A stable directory identifier, never used to authenticate a package.
std::string id(const std::string& value)
{
    std::uint64_t h = 14'695'981'039'346'656'037ULL;
    for (unsigned char c : value) {
        h = (h ^ c) * 1'099'511'628'211ULL;
    }
    return std::to_string(h);
}

// Keep all staging files on the installation volume and outside the replaced directory.
Path work_dir(const Path& root)
{
    if (!root.is_absolute() || root == root.root_path() || root.filename() == ".maapicli-update") {
        throw std::runtime_error("Invalid installation directory");
    }
    return root.parent_path() / ".maapicli-update" / id(utf8(root));
}

// Keep task preferences independent from update settings.
Settings load_settings(const Path& root)
{
    auto file = root / "config/maa_pi_update.json";
    if (!fs::exists(file)) {
        return { };
    }
    auto value = json::parse(read_file(file));
    if (!value || !value->is_object()) {
        throw std::runtime_error("Invalid maa_pi_update.json");
    }
    Settings s { value->get("check_on_startup", true),
                 value->get("channel", "stable"),
                 value->get("download_source", "auto"),
                 value->get("last_check_time", 0LL),
                 value->get("skipped_version", "") };
    if (s.channel != "stable" && s.channel != "beta" && s.channel != "alpha") {
        s.channel = "stable";
    }
    if (s.source != "auto" && s.source != "mirrorchyan" && s.source != "github") {
        s.source = "auto";
    }
    return s;
}

// Never include the CDK or temporary download URLs in project settings.
void save_settings(const Path& root, const Settings& s)
{
    json::value value = json::object { { "check_on_startup", s.startup },
                                       { "channel", s.channel },
                                       { "download_source", s.source },
                                       { "last_check_time", s.checked },
                                       { "skipped_version", s.skipped } };
    write_file(root / "config/maa_pi_update.json", value.format());
}
}
