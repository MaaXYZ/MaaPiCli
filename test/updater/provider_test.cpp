#include "Updater/Update.h"
#include <iostream>
#include <stdexcept>

namespace
{
// Keep assertions active in release builds.
void require(bool ok, const char* message)
{
    if (!ok) {
        throw std::runtime_error(message);
    }
}

// Exercise the same argument parsing used before any network or task startup.
void test_options()
{
    auto parse = [](std::vector<std::string> arguments) {
        std::vector<char*> argv;
        for (auto& argument : arguments) {
            argv.push_back(argument.data());
        }
        return update::options(static_cast<int>(argv.size()), argv.data());
    };
    const auto direct = parse({ "cli", "-d" });
    require(direct.direct && !direct.check && !direct.install, "direct task mode");
    const auto install = parse({ "cli", "--update", "--yes", "--channel", "beta", "--source", "github" });
    require(install.install && install.yes && install.channel == "beta" && install.source == "github", "unattended update");
    require(parse({ "cli", "--no-update-check" }).disable, "disable the startup check");
    const auto inquiry = parse({ "cli", "--check-cdk", "--yes" });
    require(inquiry.check_cdk && inquiry.yes && !inquiry.install && !inquiry.check, "separate CDK command");
    for (auto flag : { "--check-update", "--update", "-d", "--source" }) {
        std::vector<std::string> args { "cli", "--check-cdk", flag };
        if (std::string_view(flag) == "--source") {
            args.push_back("github");
        }
        try {
            parse(args);
            throw std::logic_error("Conflicting CDK arguments accepted");
        }
        catch (const std::runtime_error&) {
        }
    }
    for (auto flag : { "--check-update", "--update", "--yes", "--channel", "--source" }) {
        try {
            parse({ "cli", "-d", flag });
            throw std::logic_error("Conflicting or incomplete update arguments accepted");
        }
        catch (const std::runtime_error&) {
        }
    }
}

// Keep API errors distinguishable even when the HTTP layer reports a failure.
void test_mirror_errors()
{
    using namespace update;
    const Project project { "Demo", "v1.0.0", "", "Demo", false };
    for (const auto& [code, hint] : std::vector<std::pair<int, std::string>> { { -2, "Internal" },
                                                                               { 1, "Unknown" },
                                                                               { 1001, "parameters" },
                                                                               { 7001, "expired" },
                                                                               { 7002, "Invalid CDK" },
                                                                               { 7003, "quota" },
                                                                               { 7004, "cover" },
                                                                               { 7005, "banned" },
                                                                               { 8001, "No release" },
                                                                               { 8002, "operating system" },
                                                                               { 8003, "architecture" },
                                                                               { 8004, "channel" },
                                                                               { 8009, "Test CDK" },
                                                                               { 9999, "Unrecognized" } }) {
        try {
            assets(project, "stable", "v2.0.0", "mirrorchyan", "secret", [&](const auto&) {
                return HttpResponse { 403, R"({"msg":"https://example.org/?cdk=secret","code":)" + std::to_string(code) + "}" };
            });
            throw std::logic_error("Accepted service error");
        }
        catch (const UpdateError& e) {
            const std::string message = e.what();
            require(e.code == code && e.status == 403 && message.find(hint) != std::string::npos, "error details");
            require(message.find("secret") == std::string::npos && message.find("https") == std::string::npos, "redacted errors");
        }
    }
    for (auto body : { "not JSON", R"({"data":{"version_name":"v2.0.0"}})", R"({"code":0,"data":{"version_name":"v2.0.0"}})" }) {
        try {
            check(project, "stable", [&](const auto&) { return HttpResponse { 503, body }; });
            throw std::logic_error("Accepted invalid HTTP response");
        }
        catch (const UpdateError& e) {
            require(e.status == 503 && !e.code, "malformed response");
        }
    }
}

// Never switch a pinned source, prompt for a missing key, or bypass a cancellation.
void test_failover()
{
    using namespace update;
    Project p { "Demo", "v1.0.0", "https://github.com/example/demo", "Demo", true };
    for (auto reason : { Failure::Network, Failure::Service, Failure::Unavailable, Failure::Credential }) {
        require(fallback_source(p, "auto", "mirrorchyan", true, reason) == "github", "automatic fallback");
        require(fallback_source(p, "auto", "github", true, reason) == "mirrorchyan", "authenticated alternative");
        require(!fallback_source(p, "auto", "github", false, reason), "no implicit credential prompt");
        require(!fallback_source(p, "github", "github", true, reason), "fixed GitHub");
        require(!fallback_source(p, "mirrorchyan", "mirrorchyan", true, reason), "fixed MirrorChyan");
    }
    require(!fallback_source(p, "auto", "mirrorchyan", true, Failure::Cancelled), "download cancelled");
    require(!fallback_source(p, "auto", "mirrorchyan", true, Failure::Configuration), "invalid configuration");
    p.multi.reset();
    require(!fallback_source(p, "auto", "github", true, Failure::Service), "undeclared platform policy");
    p.github.clear();
    require(!fallback_source(p, "auto", "mirrorchyan", true, Failure::Network), "no GitHub project");
}

// Verify discovery and asset selection without a network connection or real CDK.
void test_providers()
{
    using namespace update;
    Project project { "Example", "v1.0.0", "https://github.com/example/demo", "Demo", true };
    int calls = 0;
    auto query = [&](const std::string& url) -> HttpResponse {
        ++calls;
        require(url.starts_with("https://mirrorchyan.com/api/resources/Demo/latest?"), "MirrorChyan must be first");
        require(url.find("cdk=") == std::string::npos && url.find("current_version=") == std::string::npos, "public check only");
        require((url.find("&arch=") != std::string::npos) == *project.multi, "platform routing");
        return HttpResponse { 200, R"({"code":0,"data":{"version_name":"v1.0.0","release_note":"note"}})" };
    };
    require(check(project, "stable", query).version == "v1.0.0" && calls == 1, "no redundant GitHub check");
    project.multi = false;
    require(check(project, "stable", query).notes == "note" && calls == 2, "universal resource");
    auto fallback = check(project, "stable", [](const std::string& url) -> HttpResponse {
        if (url.starts_with("https://mirrorchyan.com")) {
            return HttpResponse { 200, R"({"code":1})" };
        }
        require(url == "https://api.github.com/repos/example/demo/releases/latest", "fallback endpoint");
        return HttpResponse { 200, R"({"tag_name":"v2.0.0"})" };
    });
    require(fallback.source == "github" && !fallback.warning.empty(), "fallback after API failure");
    require(source_for(project, "auto", false) == "github" && source_for(project, "auto", true) == "mirrorchyan", "download preference");
    auto incomplete = project;
    incomplete.multi.reset();
    auto result = check(incomplete, "stable", [](const std::string& url) -> HttpResponse {
        require(url.starts_with("https://api.github.com/"), "do not guess a missing platform policy");
        return HttpResponse { 200, R"({"tag_name":"v2.0.0"})" };
    });
    require(!result.warning.empty() && source_for(incomplete, "auto", true) == "github", "skip an unusable mirror even with a CDK");
    auto full = assets(project, "stable", "v2.0.0", "mirrorchyan", "abc+123", [](const std::string& url) -> HttpResponse {
        require(url.ends_with("&cdk=abc%2B123"), "key encoding");
        return HttpResponse {
            200,
            R"({"code":0,"data":{"version_name":"v2.0.0","update_type":"full","url":"https://example.org/file","filesize":123}})"
        };
    });
    require(full.size() == 1 && full.front().size == 123, "full package");
    for (auto invalid : { R"({"code":0,"data":{"version_name":"v3.0.0","update_type":"full","url":"https://example.org/a"}})",
                          R"({"code":0,"data":{"version_name":"v2.0.0","update_type":"incremental","url":"https://example.org/a"}})",
                          R"({"code":403,"msg":"secret"})" }) {
        bool rejected = false;
        try {
            assets(project, "stable", "v2.0.0", "mirrorchyan", "secret", [&](const auto&) { return HttpResponse { 200, invalid }; });
        }
        catch (const std::runtime_error& e) {
            rejected = std::string(e.what()).find("secret") == std::string::npos;
        }
        require(rejected, "reject mismatched, partial and unauthorized downloads without leaking credentials");
    }
    require(
        cdk_expiration(
            project,
            "stable",
            "test-only",
            [](const std::string& url) {
                require(url.ends_with("&cdk=test-only"), "manual check needs authorization");
                return HttpResponse { 200, R"({"code":0,"data":{"cdk_expired_time":1800000000}})" };
            })
            == 1'800'000'000,
        "inquiry needs no URL or version");
    project.rid.clear();
    auto list = [](const auto&) {
        return HttpResponse {
            200,
            R"([{"tag_name":"v2.0.0-alpha.1","draft":false},{"tag_name":"v1.4.0","draft":true},{"tag_name":"v1.3.0-rc.1","draft":false}])"
        };
    };
    require(check(project, "beta", list).version == "v1.3.0-rc.1", "beta filtering");
    require(check(project, "alpha", list).version == "v2.0.0-alpha.1", "alpha filtering");
#if defined(_WIN32)
    std::string platform = "win";
#elif defined(__APPLE__)
    std::string platform = "macos";
#else
    std::string platform = "linux";
#endif
#if defined(__aarch64__) || defined(_M_ARM64)
    platform += "-aarch64";
#else
    platform += "-x86_64";
#endif
    auto packages = assets(project, "stable", "v1.1.0", "github", "", [&](const std::string& url) {
        require(url.ends_with("/tags/v1.1.0"), "pin the confirmed tag");
        return HttpResponse { 200,
                              R"({"tag_name":"v1.1.0","draft":false,"assets":[{"name":")" + platform + R"(-MFAA.zip"},{"name":")" + platform
                                  + R"(-PiCLI.tar.gz"},{"name":")" + platform + R"(-other.zip"}]})" };
    });
    require(packages.size() == 1 && packages[0].name.ends_with("-PiCLI.tar.gz"), "select correct client");
}
}

// Exercise version ordering, invalid tags and provider contracts.
int main()
{
    using namespace update;
    try {
        require(version("v1.0.10") > version("1.0.9"), "compare numerically");
        require(version("1.0.0") > version("1.0.0-rc.2") && version("1.0.0-beta.10") > version("1.0.0-alpha.99"), "stage order");
        require(version("v1.0.0+abc") == version("1.0.0") && !version("v1/../2") && !version("2.0.0-nightly"), "version metadata");
        test_options();
        test_providers();
        test_mirror_errors();
        test_failover();
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
