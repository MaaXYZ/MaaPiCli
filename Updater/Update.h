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
}
