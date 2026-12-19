#include "Updater/Credentials.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace update;

// Exercise exact time boundaries without depending on the host clock or time zone.
void test_expiration()
{
    constexpr long long now = 1'800'000'000;
    for (const auto& [expires, expected] : std::vector<std::pair<long long, std::string>> { { 0, "Unknown" },
                                                                                            { -1, "Unknown" },
                                                                                            { now * 1000, "Unknown" },
                                                                                            { now - 1, "Expired" },
                                                                                            { now, "Expired" },
                                                                                            { now + 86399, "Less than 1 day" },
                                                                                            { now + 86400, "1 day" },
                                                                                            { now + 259199, "2 days" } }) {
        auto status = describe_cdk(expires, now);
        if (status.description.find("Remaining: " + expected + "\n") == std::string::npos || status.expired != (expected == "Expired")) {
            throw std::runtime_error("Incorrect CDK expiration");
        }
    }
}

// Redirect credential files to a disposable user profile in this process only.
int main(int argc, char** argv)
{
    constexpr auto variable = "MAAPICLI_MIRRORCHYAN_CDK";
    if (argc == 2 && std::string_view(argv[1]) == "--child") {
        return std::getenv(variable) ? 1 : 0;
    }
    const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto tmp = fs::temp_directory_path() / ("pi-credentials-" + unique);
#ifdef _WIN32
    if (_wputenv_s(L"LOCALAPPDATA", tmp.c_str()) || _putenv_s(variable, "temporary")) {
        return 1;
    }
#else
    if (setenv("XDG_CONFIG_HOME", tmp.c_str(), 1) || setenv(variable, "temporary", 1)) {
        return 1;
    }
#endif
    const Project project { "fixture-" + unique, "v1.0.0", "", "Demo", false };
    Credentials saved(project, { });
    try {
        test_expiration();
        saved.store("sample-value");
        Credentials current(project, take_environment_key());
        if (std::getenv(variable) || current.get() != "temporary" || saved.get() != "sample-value") {
            throw std::runtime_error("Credential priority or environment cleanup failed");
        }
        if (current.source() != "Environment variable" || saved.source() != "Saved securely") {
            throw std::runtime_error("Credential source not reported");
        }
        current.use_session("session-value");
        if (current.get() != "session-value" || current.source() != "Session only" || Credentials(project, { }).get() != "sample-value") {
            throw std::runtime_error("Session credential persisted or did not take priority");
        }
        if (run_process(executable(), { "--child" }, fs::current_path(), true) != 0) {
            throw std::runtime_error("Child inherited a CDK");
        }
        auto other = project;
        other.rid = "Different";
        if (Credentials(other, { }).available()) {
            throw std::runtime_error("Credential shared between resources");
        }
        for (const auto& item : fs::directory_iterator(tmp / "MaaPiCli/credentials")) {
            const auto content = read_file(item.path());
            if (content.find("sample-value") != std::string::npos || content.find("session-value") != std::string::npos) {
                throw std::runtime_error("Credential written in plaintext");
            }
        }
        current.clear();
        if (current.source() != "Not configured" || current.available() || saved.available() || !saved.get().empty()) {
            throw std::runtime_error("Credential was not cleared");
        }
        {
            Credentials transient(project, { });
            transient.use_session("only-in-memory");
            if (!transient.available() || transient.get() != "only-in-memory") {
                throw std::runtime_error("Session-only key unavailable");
            }
        }
        if (Credentials(project, { }).available()) {
            throw std::runtime_error("Session-only key survived restart");
        }
        fs::remove_all(tmp);
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        saved.clear();
        fs::remove_all(tmp);
        return 1;
    }
}
