#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace update
{
namespace fs = std::filesystem;
using Path = fs::path;
using Get = std::function<std::string(const std::string&)>;
using Cancel = std::function<bool()>;

struct Project
{
    std::string name;
    std::string version;
    std::string github;
    std::string rid;
    std::optional<bool> multi;
};

struct Settings
{
    bool startup = true;
    std::string channel = "stable";
    std::string source = "auto";
    long long checked = 0;
    std::string skipped;
};

struct Release
{
    std::string version;
    std::string notes;
    std::string source;
    std::string warning;
};

struct Asset
{
    std::string name;
    std::string url;
    std::string hash;
    long long size = 0;
    long long expires = 0;
};

struct Version
{
    unsigned major, minor, patch, stage, sequence;
    auto operator<=>(const Version&) const = default;
};

struct Options
{
    bool check = false, install = false, yes = false, disable = false, direct = false;
    std::string channel, source;
};

std::optional<Version> version(const std::string& tag);
Options options(int argc, char** argv);
Release check(const Project& project, const std::string& channel, const Get& get);
std::vector<Asset> assets(
    const Project& project,
    const std::string& channel,
    const std::string& target,
    const std::string& source,
    const std::string& cdk,
    const Get& get);
std::string source_for(const Project& project, const std::string& preference, bool has_key);
std::string get_https(const std::string& url, const Cancel& cancel);
Path download(const Asset& asset, const Path& cache, const Cancel& cancel);
std::string sha256(const Path& file);
Path extract(const Path& file, const Path& stage, const Cancel& cancel);
Settings load_settings(const Path& root);
void save_settings(const Path& root, const Settings& settings);
std::string utf8(const Path& path);
Path path(const std::string& text);
std::string read_file(const Path& file);
void write_file(const Path& file, const std::string& content);
std::string id(const std::string& value);
Path work_dir(const Path& root);
}
