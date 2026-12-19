#include "Update.h"
#include <chrono>
#include <iostream>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace
{
// Wait only for the initiating process and never terminate another CLI instance.
void await_exit(const update::Plan& plan, unsigned long pid)
{
#ifdef _WIN32
    HANDLE parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!parent) {
        throw std::runtime_error("Cannot monitor original CLI");
    }
#else
    if (getppid() != static_cast<pid_t>(pid)) {
        throw std::runtime_error("Update must be launched by the original CLI");
    }
#endif
    update::write_file(plan.work() / ("ready-" + plan.transaction), "ready");
#ifdef _WIN32
    auto result = WaitForSingleObject(parent, 60000);
    CloseHandle(parent);
    if (result == WAIT_OBJECT_0) {
        return;
    }
#else
    for (int i = 0; i < 600; ++i) {
        // The child is reparented on exit, even if a pipeline has not reaped the old CLI yet.
        if (getppid() != static_cast<pid_t>(pid)) {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
#endif
    throw std::runtime_error("Original CLI is still running");
}

// A script can wait on the external helper after the old CLI returns the pending code.
int wait_for_result(const update::Path& work, const std::string& transaction)
{
    for (int i = 0; i < 3600; ++i) {
        std::string phase;
        auto plan = update::read_plan(work, phase);
        if (plan.transaction != transaction) {
            return 1;
        }
        if (phase == "completed") {
            return 0;
        }
        if (phase == "rolled_back" || phase == "cancelled") {
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return 1;
}
}

// This executable does not load MaaFramework and performs no network requests.
int main(int argc, char** argv)
{
    using namespace update;
    try {
        const auto work = executable().parent_path();
        if (argc == 3 && std::string_view(argv[1]) == "--wait") {
            return wait_for_result(work, argv[2]);
        }
        if (argc == 2 && std::string_view(argv[1]) == "--recover") {
            Lock lock(work / "update.lock", true);
            std::string phase;
            auto plan = read_plan(work, phase);
            if (fs::exists(plan.root)) {
                Lock lease(plan.root / "interface.json", true, false);
            }
            recover(work);
            std::cout << "Recovery completed.\n";
            return 0;
        }
        if (argc != 4 || std::string_view(argv[1]) != "--apply") {
            std::cerr << "Run the external helper with --recover or --wait <transaction>.\n";
            return 2;
        }
        std::string phase;
        auto p = read_plan(work, phase);
        if (phase != "prepared" || p.transaction != argv[3]) {
            throw std::runtime_error("No matching update");
        }
        await_exit(p, std::stoul(argv[2]));
        Lock lock(work / "update.lock", true);
        if (read_plan(work, phase).transaction != p.transaction || phase != "prepared") {
            throw std::runtime_error("Transaction changed");
        }
        try {
            // Windows refuses directory moves while files underneath are open.
            // The external transaction lock excludes new instances during the switch.
            {
                Lock lease(p.root / "interface.json", true, false);
            }
            std::cout << "Backing up and installing...\n";
            install(p, [&](const Path& entry) {
                std::cout << "Verifying installation...\n";
                return run_process(entry, { "--verify-update", p.transaction }, p.root, true, true) == 0
                       && read_file(work / ("verified-" + p.transaction)) == p.transaction;
            });
        }
        catch (...) {
            if (!fs::exists(p.backup()) && fs::exists(p.stage())) {
                p.save("cancelled");
            }
            throw;
        }
        std::cout << "Updated to " << p.target << ". Backup: " << utf8(p.backup()) << '\n';
        if (p.restart) {
            return run_process(p.root / p.entry, { "--no-update-check" }, p.root, false);
        }
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << "Update failed: " << e.what()
                  << "\nCheck update.log and state.json beside the external updater. Use --recover if necessary.\n";
        return 1;
    }
}
