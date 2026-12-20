#include <csignal>
#include <cstdlib>
#include <iostream>
#include <string_view>

#include "MaaToolkit/MaaToolkitAPI.h"

#include "MaaUtils/Platform.h"
#include "MaaUtils/Runtime.h"

#include "interactor.h"
#ifdef MAAPICLI_UPDATER
#include "ProjectInterface/Parser.h"
#include "UpdateInteractor.h"
#endif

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
#ifdef MAAPICLI_UPDATER
    if (event == CTRL_C_EVENT && update::UpdateInteractor::interrupt()) {
        return TRUE;
    }
#endif
    return event == CTRL_C_EVENT && cancellation.request(130);
}
#else
extern "C" void sig_handler(int sig)
{
#ifdef MAAPICLI_UPDATER
    if (update::UpdateInteractor::interrupt()) {
        return;
    }
#endif
    if (!cancellation.request(128 + sig)) {
        std::_Exit(128 + sig);
    }
}
#endif

#ifdef MAAPICLI_UPDATER
// Verify the installed project without configuring devices, starting agents or writing task data.
int verify_update(const update::Path& root, const std::string& transaction)
{
    const auto work = update::work_dir(root);
    std::string phase;
    auto plan = update::read_plan(work, phase);
    if (phase != "installed" || transaction != plan.transaction || update::executable() != root / plan.entry) {
        return 1;
    }
    MAA_PROJECT_INTERFACE_NS::Configurator config;
    if (!config.load(root, root) || config.interface_data().name != plan.project || config.interface_data().version != plan.target
        || (config.is_first_time_use() && std::filesystem::exists(root / "config/maa_pi_config.json"))) {
        return 1;
    }
    for (const auto& resource : config.interface_data().resource) {
        if (resource.path.empty()) {
            return 1;
        }
        for (const auto& item : resource.path) {
            if (!std::filesystem::exists(root / MAA_NS::path(item))) {
                return 1;
            }
        }
    }
    update::write_file(work / ("verified-" + transaction), transaction);
    return 0;
}

// Build an immutable snapshot for the background checker.
update::Project update_project(const MAA_PROJECT_INTERFACE_NS::InterfaceData& data)
{
    return { data.name, data.version, data.github, data.mirrorchyan_rid, data.mirrorchyan_multiplatform };
}
#endif

// Dispatch update-only modes before initializing task interaction.
int main(int argc, char** argv)
try {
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

#ifdef MAAPICLI_UPDATER
    auto key = update::take_environment_key();
    auto root = std::filesystem::canonical(MAA_NS::library_dir());
    if (argc == 3 && std::string_view(argv[1]) == "--verify-update") {
        return verify_update(root, argv[2]);
    }
    auto args = update::options(argc, argv);
    bool directly = args.direct;
    std::optional<update::Lock> lease;
    if (std::filesystem::is_regular_file(root / "interface.json")) {
        lease.emplace(root / "interface.json", false, false);
        if (root != root.root_path()) {
            auto work = update::work_dir(root);
            if (std::filesystem::exists(work / "state.json")) {
                std::string phase;
                update::read_plan(work, phase);
                if (phase != "completed" && phase != "rolled_back" && phase != "cancelled") {
                    std::cerr << "Pending project update. If interrupted, close all instances and run \""
                              << update::utf8(work / update::helper) << "\" --recover\n";
                    return 1;
                }
            }
        }
    }
    if (args.check || args.install || args.check_cdk) {
        auto data = MAA_PROJECT_INTERFACE_NS::Parser::parse_interface(root / "interface.json");
        if (!data) {
            return 1;
        }
        update::UpdateInteractor updater(root, update_project(*data), args, std::move(key));
        return updater.command();
    }
#else
    bool directly = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        directly |= arg == "-d";
        if (arg.starts_with("--")) {
            std::cerr << "Update support is disabled in this build.\n";
            return 1;
        }
    }
#endif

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

#ifdef MAAPICLI_UPDATER
    std::optional<update::UpdateInteractor> updater;
    const auto project = update_project(interactor.project());
    if (!project.github.empty() || !project.rid.empty()) {
        try {
            updater.emplace(root, project, args, std::move(key));
            interactor.set_update_action([&](bool automatic) { return updater->interact(automatic); });
        }
        catch (const std::exception& e) {
            std::cerr << "Update settings unavailable: " << e.what() << '\n';
        }
    }
#endif
    const bool result = interactor.interact();
    const int exit_code = cancellation.exit_code();
    return exit_code ? exit_code : (result ? 0 : -1);
}
catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
