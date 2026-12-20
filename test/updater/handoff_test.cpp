#include "Updater/Update.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#ifdef __linux__
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#endif

using namespace update;

// Simulate a caller that waits for inherited output pipes to close before reaping the CLI.
bool prepare(const Plan& plan, const Path& cwd)
{
    auto entry = plan.root / plan.entry;
#ifdef __linux__
    const auto pid = fork();
    if (pid < 0) {
        return false;
    }
    if (pid == 0) {
        execl(entry.c_str(), entry.c_str(), "--prepare", nullptr);
        _exit(127);
    }
    siginfo_t status { };
    if (waitid(P_PID, pid, &status, WEXITED | WNOWAIT) != 0) {
        return false;
    }
    std::string phase;
    for (int i = 0; i < 100 && status.si_status == 0; ++i) {
        read_plan(plan.work(), phase);
        if (phase == "completed" || phase == "rolled_back") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    waitpid(pid, nullptr, 0);
    return phase == "completed" || phase == "rolled_back";
#else
    return run_process(entry, { "--prepare" }, cwd, true) == 0;
#endif
}

// Run a real helper against a disposable renamed CLI, from handoff through verification.
int main(int argc, char** argv)
{
    try {
        auto self = executable();
        auto root = self.parent_path();
        if (argc == 3 && std::string_view(argv[1]) == "--verify-update") {
            std::string phase;
            auto plan = read_plan(work_dir(root), phase);
            if (phase != "installed" || plan.transaction != argv[2] || fs::exists(root / "broken")) {
                return 1;
            }
            write_file(plan.work() / ("verified-" + plan.transaction), plan.transaction);
            return 0;
        }
        if (argc == 2 && std::string_view(argv[1]) == "--prepare") {
            Plan plan { root, self.filename(), "sample", "1.0.0", "2.0.0", "12345" };
            Lock lease(root / "interface.json", false, false);
            Lock lock(plan.work() / "update.lock", true);
            handoff(plan);
            return 0;
        }
        if (argc != 2) {
            return 2;
        }
        auto tmp = fs::canonical(fs::temp_directory_path())
                   / ("pi-process-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Plan unavailable { tmp / "unavailable", self.filename(), "sample", "1.0.0", "2.0.0", "12345" };
        write_file(unavailable.root / helper, "invalid executable");
#ifndef _WIN32
        fs::permissions(unavailable.root / helper, fs::perms::owner_exec, fs::perm_options::add);
#endif
        fs::create_directories(unavailable.work());
        const auto started = std::chrono::steady_clock::now();
        try {
            handoff(unavailable);
            return 1;
        }
        catch (const std::runtime_error&) {
            std::string phase;
            read_plan(unavailable.work(), phase);
            if (phase != "cancelled" || std::chrono::steady_clock::now() - started > std::chrono::seconds(5)) {
                return 1;
            }
        }
        for (bool broken : { false, true }) {
            Plan plan { tmp / (broken ? "invalid" : "valid"), self.filename(), "sample", "1.0.0", "2.0.0", "12345" };
            write_file(plan.root / "interface.json", R"({"name":"sample","version":"1.0.0"})");
            write_file(plan.stage() / "interface.json", R"({"name":"sample","version":"2.0.0"})");
            if (broken) {
                write_file(plan.stage() / "broken", "1");
            }
            for (const auto& dir : { plan.root, plan.stage() }) {
                fs::copy_file(self, dir / self.filename());
                fs::copy_file(fs::absolute(argv[1]), dir / helper);
            }
            if (!prepare(plan, tmp)) {
                return 1;
            }
            auto result = run_process(plan.work() / helper, { "--wait", plan.transaction }, tmp, true, true);
            if (result != (broken ? 1 : 0)) {
                return 1;
            }
            std::string phase;
            read_plan(plan.work(), phase);
            if (phase != (broken ? "rolled_back" : "completed")) {
                return 1;
            }
        }
        fs::remove_all(tmp);
        return 0;
    }
    catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
