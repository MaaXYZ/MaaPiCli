#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace
{
template <typename Char>
int fake_hdc(int argc, Char* argv[])
{
    using namespace std::literals;

    // The test copies the executable to its sandbox, beside these control files.
    const auto root = std::filesystem::path(argv[0]).parent_path();
    auto matches = [&](int index, std::string_view value) {
        const std::basic_string_view<Char> arg(argv[index]);
        return std::ranges::equal(arg, value);
    };
    if (argc == 3 && matches(1, "list") && matches(2, "targets")) {
        std::ofstream(root / "listed-targets") << "auto-device\n";
        std::cout << "auto-device\n";
        return 0;
    }
    if (argc != 5 || !matches(1, "-t") || !matches(3, "shell") || (!matches(2, "configured-device") && !matches(2, "auto-device"))) {
        return 1;
    }
    if (matches(4, "echo maa-ok")) {
        std::cout << "maa-ok\n";
        return 0;
    }
    if (matches(4, "cat")) {
#ifdef _WIN32
        const auto pid = _getpid();
#else
        const auto pid = getpid();
#endif
        std::ofstream(root / "monitor.pid") << pid << '\n';
        std::this_thread::sleep_for(50s);
        return 0;
    }
    if (matches(4, "uitest uiInput keyEvent 2")) {
        std::ofstream(root / "last-key") << (matches(2, "configured-device") ? "configured-device" : "auto-device");
        if (std::filesystem::exists(root / "fail-key")) {
            return 1;
        }
        std::cout << "No Error\n";
        return 0;
    }
    // Geometry lookup is optional for this DirectHit + ClickKey pipeline.
    return 1;
}
}

#ifdef _WIN32
int wmain(int argc, wchar_t* argv[])
#else
int main(int argc, char* argv[])
#endif
{
    return fake_hdc(argc, argv);
}
