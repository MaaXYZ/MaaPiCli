#pragma once

#include <atomic>
#include <compare>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace update
{
namespace fs = std::filesystem;
using Path = fs::path;

struct HttpResponse
{
    long status;
    std::string body;
};

enum class Failure
{
    Network,
    Service,
    Credential,
    Unavailable,
    Cancelled,
    Configuration
};

struct UpdateError : std::runtime_error
{
    // Preserve status codes without exposing request URLs or response bodies.
    UpdateError(Failure reason, const std::string& message, long status = 0, std::optional<int> code = { })
        : std::runtime_error(message)
        , reason(reason)
        , status(status)
        , code(code)
    {
    }

    Failure reason;
    long status;
    std::optional<int> code;
};

using Get = std::function<HttpResponse(const std::string&)>;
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
    bool check = false, check_cdk = false, install = false, yes = false, disable = false, direct = false;
    std::string channel, source;
};

std::optional<Version> version(const std::string& tag);
Options options(int argc, char** argv);
long long cdk_expiration(const Project& project, const std::string& channel, const std::string& cdk, const Get& get);
Release check(const Project& project, const std::string& channel, const Get& get);
std::vector<Asset> assets(
    const Project& project,
    const std::string& channel,
    const std::string& target,
    const std::string& source,
    const std::string& cdk,
    const Get& get);
std::string source_for(const Project& project, const std::string& preference, bool has_key);
std::optional<std::string>
    fallback_source(const Project& project, const std::string& preference, const std::string& source, bool has_key, Failure reason);
HttpResponse get_https(const std::string& url, const Cancel& cancel);
Path download(const Asset& asset, const Path& cache, const Cancel& cancel);
std::string sha256(const Path& file);
Path extract(const Path& file, const Path& stage, const Cancel& cancel);
Settings load_settings(const Path& root);
void save_settings(const Path& root, const Settings& settings);
std::string utf8(const Path& path);
Path path(const std::string& text);
Path tree_path(const Path& root);
std::string read_file(const Path& file);
void write_file(const Path& file, const std::string& content);
std::string id(const std::string& value);
Path work_dir(const Path& root);
Path executable();
#ifdef _WIN32
inline constexpr auto helper = "MaaPiCliUpdater.exe";
#else
inline constexpr auto helper = "MaaPiCliUpdater";
#endif

// Hold a cross-process lease while accessing the installation or its update transaction.
class Lock
{
public:
    Lock(const Path& file, bool exclusive, bool create = true);
    ~Lock();
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

private:
    std::intptr_t handle_ = -1;
};

struct Plan
{
    Path root;
    Path entry;
    std::string project;
    std::string current;
    std::string target;
    std::string transaction;
    bool restart = false;

    Path work() const;
    Path backup() const;
    Path stage() const;
    void save(const std::string& phase) const;
};

using Verify = std::function<bool(const Path&)>;
void validate_package(const Plan& plan, const Path& candidate);
void migrate(const Path& from, const Path& to, const std::vector<Path>& files = { "config", "debug" });
void install(const Plan& plan, const Verify& verify);
void recover(const Path& work);
Plan read_plan(const Path& work, std::string& phase);
int run_process(const Path& program, const std::vector<std::string>& args, const Path& cwd, bool wait, bool timeout = false);
void handoff(const Plan& plan);
}
