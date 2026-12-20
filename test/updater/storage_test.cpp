#include "Updater/Update.h"
#include <chrono>
#include <iostream>

using namespace update;

// Check settings defaults, atomic replacement and separation from task data.
int main()
{
    const auto root =
        fs::temp_directory_path() / ("pi-settings-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        auto original = load_settings(root);
        if (!original.startup || original.channel != "stable" || original.source != "auto") {
            return 1;
        }
        write_file(root / "config/maa_pi_config.json", "existing");
        save_settings(root, original);
        save_settings(root, { false, "beta", "github", 123456, "v1.2.3" });
        auto s = load_settings(root);
        if (s.startup || s.channel != "beta" || s.source != "github" || s.checked != 123456 || s.skipped != "v1.2.3"
            || read_file(root / "config/maa_pi_config.json") != "existing") {
            return 1;
        }
        fs::remove_all(root);
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
