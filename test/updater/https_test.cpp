#include "Updater/Update.h"
#include <iostream>

using namespace update;

// Exercise curl against a real loopback TLS server without any live repository or CDK.
int main(int argc, char** argv)
{
    if (argc != 2) {
        return 2;
    }
    try {
        const std::string base = argv[1];
        const auto cache = fs::current_path() / "cache";
        auto active = [] {
            return false;
        };
        const Project p { "test", "v1.0.0", "https://github.com/example/test", "Demo", true };
        const auto get = [&](const std::string& url) {
            return get_https(base + url.substr(url.find('/', 8)), active);
        };
        const auto denied = get_https(base + "/denied", active);
        if (denied.status != 403 || denied.body != R"({"code":7003})") {
            return 1;
        }
        auto release = check(p, "stable", get);
        if (release.version != "v2.0.0" || release.source != "mirrorchyan") {
            return 1;
        }
        auto file = assets(p, "stable", release.version, "mirrorchyan", "test-only", get).at(0);
        write_file(cache / (file.hash + ".part"), "ab");
        if (read_file(download(file, cache, active)) != "abc") {
            return 1;
        }
        file.hash = std::string(64, '0');
        try {
            download(file, cache, active);
            return 1;
        }
        catch (const std::runtime_error&) {
            if (fs::exists(cache / (file.hash + ".part"))) {
                return 1;
            }
        }
        try {
            get_https(base + "/redirect", active);
            return 1;
        }
        catch (const std::runtime_error&) {
            return 0;
        }
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
