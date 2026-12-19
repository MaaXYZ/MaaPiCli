#include "Updater/Update.h"
#include <chrono>
#include <iostream>
#include <stdexcept>

using namespace update;

namespace
{
// Construct a project with a renamed executable, defaults and real user data.
void fixture(const Plan& p)
{
    write_file(p.root / "interface.json", R"({"name":"test","version":"v1.0.0"})");
    write_file(p.root / "config/user", "user");
    write_file(p.root / "debug/log", "log");
    write_file(p.root / "obsolete", "old");
    write_file(p.stage() / "interface.json", R"({"name":"test","version":"v2.0.0"})");
    write_file(p.stage() / p.entry, "cli");
    write_file(p.stage() / helper, "updater");
    write_file(p.stage() / "config/user", "default");
    write_file(p.stage() / "config/new", "new");
    p.save("prepared");
}

// Ensure old data survives the complete failure path.
void original(const Plan& p)
{
    if (read_file(p.root / "config/user") != "user" || read_file(p.root / "obsolete") != "old" || fs::exists(p.root / "config/new")) {
        throw std::runtime_error("Original installation was not restored");
    }
}
}

// Simulate process loss on both sides of the directory switch.
int main()
{
    const auto tmp = fs::canonical(fs::temp_directory_path())
                     / ("pi-transaction-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        for (int i = 0; i < 6; ++i) {
            Plan p { tmp / path("example 项目 " + std::to_string(i)), "Renamed", "test", "v1.0.0", "v2.0.0", std::to_string(i) };
            fixture(p);
            std::string phase;
            if (read_plan(p.work(), phase).root != p.root || phase != "prepared") {
                return 1;
            }
            if (i == 0) {
                const std::string folder(90, 'd');
                const auto deep = Path("config") / folder / folder / folder / "user.ini";
                write_file(tree_path(p.root) / deep, "user settings");
                install(p, [](const auto&) { return true; });
                recover(p.work());
                if (read_file(tree_path(p.root) / deep) != "user settings" || read_file(tree_path(p.backup()) / deep) != "user settings") {
                    return 1;
                }
                if (read_file(p.root / "config/user") != "user" || read_file(p.root / "config/new") != "new"
                    || read_file(p.root / "debug/log") != "log" || fs::exists(p.root / "obsolete")
                    || !fs::exists(p.backup() / "obsolete")) {
                    return 1;
                }
                continue;
            }
            if (i == 1 || i == 2 || i == 5) {
                if (i == 2) {
                    write_file(p.stage() / "interface.json", R"({"name":"wrong","version":"v2.0.0"})");
                }
                try {
                    install(p, [&](const auto&) {
                        if (i == 5) {
                            // Force a journal write error while the new version is installed.
                            fs::remove(p.work() / "state.json");
                            fs::create_directory(p.work() / "state.json");
                        }
                        return false;
                    });
                    return 1;
                }
                catch (const std::runtime_error&) {
                    original(p);
                }
            }
            else {
                fs::create_directories(p.backup().parent_path());
                p.save("backing_up");
                fs::rename(p.root, p.backup());
                if (i == 4) {
                    p.save("migrated");
                    fs::rename(p.stage(), p.root);
                }
                recover(p.work());
                recover(p.work());
                original(p);
            }
        }
        fs::remove_all(tree_path(tmp));
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
