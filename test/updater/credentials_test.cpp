#include "Updater/Credentials.h"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <stdexcept>

using namespace update;

// Redirect credential files to a disposable user profile in this process only.
int main()
{
    const auto unique = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto tmp = fs::temp_directory_path() / ("pi-credentials-" + unique);
    constexpr auto variable = "MAAPICLI_MIRRORCHYAN_CDK";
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
        saved.store("sample-value");
        Credentials current(project, take_environment_key());
        if (std::getenv(variable) || current.get() != "temporary" || saved.get() != "sample-value") {
            throw std::runtime_error("Credential priority or environment cleanup failed");
        }
        auto other = project;
        other.rid = "Different";
        if (Credentials(other, { }).available()) {
            throw std::runtime_error("Credential shared between resources");
        }
        for (const auto& item : fs::directory_iterator(tmp / "MaaPiCli/credentials")) {
            if (read_file(item.path()).find("sample-value") != std::string::npos) {
                throw std::runtime_error("Credential written in plaintext");
            }
        }
        current.clear();
        if (current.available() || saved.available() || !saved.get().empty()) {
            throw std::runtime_error("Credential was not cleared");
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
