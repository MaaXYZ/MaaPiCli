#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string_view>

#include "MaaToolkit/MaaToolkitAPI.h"

#include "MaaUtils/Platform.h"
#include "MaaUtils/Runtime.h"

#include "interactor.h"

#ifdef _WIN32
#include "MaaUtils/SafeWindows.hpp"
#endif

namespace
{
constinit MAA_PROJECT_INTERFACE_NS::RunCancellation cancellation;
}

void request_windows_emulate_vt100()
{
    // copy from https://github.com/ArthurSonzogni/FTXUI/commit/22afacc28badb35680e7fe03461680c52acbe507
#if defined(_WIN32)

    // Enable VT processing on stdout and stdin
    auto stdout_handle = GetStdHandle(STD_OUTPUT_HANDLE);

    DWORD out_mode = 0;
    GetConsoleMode(stdout_handle, &out_mode);

    // https://learn.microsoft.com/en-us/windows/console/setconsolemode
    const int enable_virtual_terminal_processing = 0x0004;
    const int disable_newline_auto_return = 0x0008;
    out_mode |= enable_virtual_terminal_processing;
    out_mode |= disable_newline_auto_return;

    SetConsoleMode(stdout_handle, out_mode);
#endif
}

#ifdef _WIN32
BOOL WINAPI console_handler(DWORD event)
{
    return event == CTRL_C_EVENT && cancellation.request(130);
}
#else
extern "C" void sig_handler(int sig)
{
    if (!cancellation.request(128 + sig)) {
        std::_Exit(128 + sig);
    }
}
#endif

int main(int argc, char** argv)
{
#ifdef _WIN32
    SetConsoleCtrlHandler(console_handler, TRUE);
#else
    struct sigaction action { };
    action.sa_handler = sig_handler;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTERM, &action, nullptr);
    sigaction(SIGINT, &action, nullptr);
#endif

    request_windows_emulate_vt100();

    bool directly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        directly |= arg == "-d";
    }

    std::string user_path = MAA_NS::path_to_utf8_string(MAA_NS::library_dir());
    std::string resource_path = MAA_NS::path_to_utf8_string(MAA_NS::library_dir());

    MaaToolkitConfigInitOption(user_path.c_str(), "{}");

    Interactor interactor(user_path, &cancellation);

    if (!interactor.load(resource_path)) {
        return -1;
    }
    if (directly) {
        interactor.print_config();
        const bool result = interactor.run();
        // Note: run() returning true may also mean an elevated instance was started;
        // in either case, we exit the current process gracefully.
        const int exit_code = cancellation.exit_code();
        return exit_code ? exit_code : (result ? 0 : -1);
    }

    const bool result = interactor.interact();
    const int exit_code = cancellation.exit_code();
    return exit_code ? exit_code : (result ? 0 : -1);
}
