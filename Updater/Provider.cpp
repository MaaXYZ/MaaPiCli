#include "Update.h"
#include <algorithm>
#include <charconv>
#include <meojson/json.hpp>
#include <regex>
#include <stdexcept>

namespace update
{
namespace
{
#if defined(_WIN32)
constexpr auto os = "windows";
constexpr auto os_pattern = "win|win32|windows";
#elif defined(__APPLE__)
constexpr auto os = "darwin";
constexpr auto os_pattern = "darwin|macos|osx";
#else
constexpr auto os = "linux";
constexpr auto os_pattern = "linux";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
constexpr auto arch = "arm64";
constexpr auto arch_pattern = "arm64|aarch64";
#else
constexpr auto arch = "amd64";
constexpr auto arch_pattern = "amd64|x64|x86_64";
#endif

// Encode untrusted path segments and query values without building a shell command.
std::string encode(const std::string& value)
{
    constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
            result += c;
        }
        else {
            result += '%';
            result += hex[c >> 4];
            result += hex[c & 15];
        }
    }
    return result;
}

// Parse API data without including sensitive request URLs or response bodies in errors.
json::value fetch(const Get& get, const std::string& url)
{
    const auto response = get(url);
    if (response.status < 200 || response.status >= 300) {
        throw UpdateError(Failure::Service, "Release request failed (HTTP " + std::to_string(response.status) + ")", response.status);
    }
    auto data = json::parse(response.body);
    if (!data) {
        throw UpdateError(Failure::Service, "Invalid release metadata", response.status);
    }
    return std::move(*data);
}

// Map published service codes locally. The server message may contain the CDK or a signed URL.
UpdateError mirror_error(long status, int code)
{
    const auto prefix = "MirrorChyan error (" + std::to_string(code) + "): ";
    auto error = [&](Failure reason, const char* hint) {
        return UpdateError(reason, prefix + hint, status, code);
    };
    switch (code) {
    case 1:
        return error(Failure::Service, "Unknown service error.");
    case 1001:
        return error(Failure::Configuration, "Invalid request parameters.");
    case 7001:
        return error(Failure::Credential, "CDK expired.");
    case 7002:
        return error(Failure::Credential, "Invalid CDK.");
    case 7003:
        return error(Failure::Credential, "Daily download quota exceeded.");
    case 7004:
        return error(Failure::Credential, "CDK does not cover this resource.");
    case 7005:
        return error(Failure::Credential, "CDK banned.");
    case 8001:
        return error(Failure::Unavailable, "No release for this platform or channel.");
    case 8002:
        return error(Failure::Configuration, "Invalid operating system.");
    case 8003:
        return error(Failure::Configuration, "Invalid architecture.");
    case 8004:
        return error(Failure::Configuration, "Invalid channel.");
    case 8009:
        return error(Failure::Credential, "Test CDK cannot download packages.");
    default:
        return error(Failure::Service, code < 0 ? "Internal service error." : "Unrecognized error.");
    }
}

// Reject fractional or overflowing values instead of silently truncating codes or expiry times.
template <typename T>
std::optional<T> integer_field(const json::value& data, const char* field)
{
    if (!data.contains(field) || !data.at(field).is_number()) {
        return { };
    }
    const auto text = data.at(field).to_string();
    const auto end = text.data() + text.size();
    T value { };
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc() || parsed.ptr != end) {
        return { };
    }
    return value;
}

// Only explicitly declared platform policies can be applied until PI defines the default.
json::value mirror(const Project& p, const std::string& channel, const std::string& key, const Get& get)
{
    if (!p.multi.has_value()) {
        throw std::runtime_error("PI does not specify mirrorchyan_multiplatform");
    }
    if (p.rid.empty() || p.rid == "." || p.rid == "..") {
        throw std::runtime_error("Missing MirrorChyan RID");
    }
    auto url = "https://mirrorchyan.com/api/resources/" + encode(p.rid) + "/latest?user_agent=MaaPiCli&channel=" + channel;
    if (*p.multi) {
        url += std::string("&os=") + os + "&arch=" + arch;
    }
    if (!key.empty()) {
        url += "&cdk=" + encode(key);
    }
    const auto response = get(url);
    auto result = json::parse(response.body);
    const auto code = result ? integer_field<int>(*result, "code") : std::nullopt;
    if (code && *code != 0) {
        throw mirror_error(response.status, *code);
    }
    if (code && response.status >= 200 && response.status < 300 && result->contains("data") && result->at("data").is_object()) {
        return std::move(result->at("data"));
    }
    throw UpdateError(Failure::Service, "Invalid MirrorChyan response (HTTP " + std::to_string(response.status) + ")", response.status);
}

// Restrict GitHub API requests to the project repository declared by PI.
std::string github(const Project& p)
{
    static const std::regex repository(R"(^https://github\.com/([a-zA-Z0-9_.-]+/[a-zA-Z0-9_.-]+)/?$)", std::regex::icase);
    std::smatch match;
    if (!std::regex_match(p.github, match, repository)) {
        throw std::runtime_error("No valid GitHub project URL");
    }
    std::string repo = match[1];
    if (repo.ends_with(".git")) {
        repo.resize(repo.size() - 4);
    }
    return "https://api.github.com/repos/" + repo + "/releases";
}

// Compare complete filename tokens so unrelated tools cannot win a substring match.
bool token(const std::string& name, const std::string& alternatives)
{
    return std::regex_search(name, std::regex("(^|[-_. ])(" + alternatives + ")([-_. ]|$)", std::regex::icase));
}

// Prefer explicit PiCLI packages over neutral candidates for the same target.
std::vector<Asset> github_assets(const Project& p, const std::string& target, const Get& get)
{
    auto release = fetch(get, github(p) + "/tags/" + encode(target));
    if (release.get("tag_name", "") != target || release.get("draft", true) || !release.contains("assets")
        || !release.at("assets").is_array()) {
        throw UpdateError(Failure::Unavailable, "GitHub does not have the confirmed release");
    }
    std::vector<Asset> preferred, generic;
    for (const auto& asset : release.at("assets").as_array()) {
        auto name = asset.get("name", "");
        if ((!name.ends_with(".zip") && !name.ends_with(".tar.gz")) || !token(name, os_pattern) || !token(name, arch_pattern)
            || token(name, "sdk|debug|symbols?|pdb|src|source|mxu|mfa|mfaa|mfaavalonia|mfw|gui")) {
            continue;
        }
        auto hash = asset.get("digest", "");
        auto& list = token(name, "picli|maapicli") ? preferred : generic;
        list.push_back(
            { name, asset.get("browser_download_url", ""), hash.starts_with("sha256:") ? hash.substr(7) : "", asset.get("size", 0LL) });
    }
    if (preferred.empty() && generic.empty()) {
        throw UpdateError(Failure::Unavailable, "No matching project package for this platform");
    }
    return preferred.empty() ? generic : preferred;
}
}

// Recognize supported semantic versions only. Unknown labels must never trigger installation.
std::optional<Version> version(const std::string& tag)
{
    static const std::regex pattern(
        R"(^v?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-(alpha|beta|rc)(?:\.(0|[1-9][0-9]*))?)?(?:\+[a-zA-Z0-9-]+(?:\.[a-zA-Z0-9-]+)*)?$)");
    std::smatch m;
    if (tag.size() > 128 || !std::regex_match(tag, m, pattern)) {
        return { };
    }
    Version result { };
    result.stage = m[4] == "alpha" ? 0 : m[4] == "beta" ? 1 : m[4] == "rc" ? 2 : 3;
    auto number = [&](int i, unsigned& out) {
        auto s = m[i].str();
        return s.empty() || std::from_chars(s.data(), s.data() + s.size(), out).ec == std::errc();
    };
    if (!number(1, result.major) || !number(2, result.minor) || !number(3, result.patch) || !number(5, result.sequence)) {
        return { };
    }
    return result;
}

// A manual inquiry may issue a signed URL. Return only expiry metadata and never fetch the package.
long long cdk_expiration(const Project& project, const std::string& channel, const std::string& cdk, const Get& get)
{
    if (cdk.empty()) {
        throw std::runtime_error("No MirrorChyan CDK configured");
    }
    const auto data = mirror(project, channel, cdk, get);
    return integer_field<long long>(data, "cdk_expired_time").value_or(0);
}

// Keep discovery independent of the user's download preference and credentials.
Release check(const Project& p, const std::string& channel, const Get& get)
{
    std::string warning;
    if (!p.rid.empty()) {
        try {
            const auto data = mirror(p, channel, "", get);
            const auto tag = data.get("version_name", "");
            if (tag.empty()) {
                throw UpdateError(Failure::Service, "Missing MirrorChyan version");
            }
            return { tag, data.get("release_note", ""), "mirrorchyan", { } };
        }
        catch (const std::exception& e) {
            if (p.github.empty()) {
                throw;
            }
            warning = std::string(e.what()) + " Trying GitHub.";
        }
    }
    const auto base = github(p);
    if (channel == "stable") {
        const auto data = fetch(get, base + "/latest");
        const auto tag = data.get("tag_name", "");
        if (tag.empty() || data.get("draft", false) || data.get("prerelease", false) || (version(tag) && version(tag)->stage != 3)) {
            throw std::runtime_error("Invalid GitHub stable release");
        }
        return { tag, data.get("body", ""), "github", warning };
    }
    Release best;
    for (int page = 1;; ++page) {
        auto releases = fetch(get, base + "?per_page=100&page=" + std::to_string(page));
        if (!releases.is_array()) {
            throw std::runtime_error("Invalid GitHub releases");
        }
        for (const auto& item : releases.as_array()) {
            const auto tag = item.get("tag_name", "");
            const auto v = version(tag);
            if (!v || item.get("draft", true) || (channel == "beta" && v->stage == 0)) {
                continue;
            }
            if (best.version.empty() || *v > *version(best.version)) {
                best = { tag, item.get("body", ""), "github", warning };
            }
        }
        if (releases.as_array().size() < 100) {
            break;
        }
    }
    if (best.version.empty()) {
        throw std::runtime_error("No comparable GitHub release");
    }
    return best;
}

// Bind download authorization to the exact version that the user confirmed.
std::vector<Asset> assets(
    const Project& p,
    const std::string& channel,
    const std::string& target,
    const std::string& source,
    const std::string& cdk,
    const Get& get)
{
    if (source == "github") {
        return github_assets(p, target, get);
    }
    if (cdk.empty()) {
        throw std::runtime_error("MirrorChyan requires a CDK for downloads");
    }
    auto data = mirror(p, channel, cdk, get);
    if (data.get("version_name", "") != target) {
        throw UpdateError(Failure::Unavailable, "MirrorChyan release changed. Check again before installing.");
    }
    if (data.get("update_type", "") != "full" || data.get("url", "").empty()) {
        throw UpdateError(Failure::Unavailable, "MirrorChyan did not supply a full package. Check your CDK.");
    }
    return { { "MirrorChyan",
               data.get("url", ""),
               data.get("sha256", ""),
               data.get("filesize", 0LL),
               integer_field<long long>(data, "cdk_expired_time").value_or(0) } };
}

// Resolve only the download source, never the metadata request.
std::string source_for(const Project& p, const std::string& preference, bool has_key)
{
    if (preference != "auto") {
        return preference;
    }
    return !p.rid.empty() && p.multi.has_value() && (has_key || p.github.empty()) ? "mirrorchyan" : "github";
}

// Only source-specific failures can switch providers. Local and integrity errors never reach this path.
std::optional<std::string>
    fallback_source(const Project& project, const std::string& preference, const std::string& source, bool has_key, Failure reason)
{
    if (preference != "auto"
        || (reason != Failure::Network && reason != Failure::Service && reason != Failure::Credential && reason != Failure::Unavailable)) {
        return { };
    }
    if (source == "mirrorchyan" && !project.github.empty()) {
        return "github";
    }
    if (source == "github" && has_key && !project.rid.empty() && project.multi.has_value()) {
        return "mirrorchyan";
    }
    return { };
}

// Reject contradictory update modes before initializing project tasks.
Options options(int argc, char** argv)
{
    Options o;
    for (int i = 1; i < argc; ++i) {
        std::string_view a = argv[i];
        if (a == "-d") {
            o.direct = true;
        }
        else if (a == "--update") {
            o.install = true;
        }
        else if (a == "--check-update") {
            o.check = true;
        }
        else if (a == "--check-cdk") {
            o.check_cdk = true;
        }
        else if (a == "--no-update-check") {
            o.disable = true;
        }
        else if (a == "--yes") {
            o.yes = true;
        }
        else if (a == "--channel" || a == "--source") {
            if (++i >= argc) {
                throw std::runtime_error("Missing update option value");
            }
            (a == "--channel" ? o.channel : o.source) = argv[i];
        }
        else {
            throw std::runtime_error("Unknown argument");
        }
    }
    if (o.direct + o.check + o.install + o.check_cdk > 1 || (!o.install && !o.source.empty()) || (o.yes && !o.install && !o.check_cdk)
        || (!o.install && !o.check && !o.check_cdk && !o.channel.empty())
        || (!o.channel.empty() && o.channel != "alpha" && o.channel != "beta" && o.channel != "stable")
        || (!o.source.empty() && o.source != "auto" && o.source != "github" && o.source != "mirrorchyan")) {
        throw std::runtime_error("Invalid update arguments");
    }
    return o;
}
}
