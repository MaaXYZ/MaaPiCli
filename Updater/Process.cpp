#include "Update.h"
#include <chrono>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

namespace update
{
// Use the real executable path even if a project has renamed MaaPiCli.
Path executable()
{
#ifdef _WIN32
    std::wstring name(32768, L'\0');
    auto count = GetModuleFileNameW(nullptr, name.data(), static_cast<DWORD>(name.size()));
    if (!count || count == name.size()) {
        throw std::runtime_error("Cannot locate CLI");
    }
    name.resize(count);
    return fs::canonical(name);
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string name(size, '\0');
    if (_NSGetExecutablePath(name.data(), &size)) {
        throw std::runtime_error("Cannot locate CLI");
    }
    return fs::canonical(name.c_str());
#else
    return fs::canonical("/proc/self/exe");
#endif
}

// The shared lease locks a byte past EOF so read-only PI parsing still works on Windows.
Lock::Lock(const Path& file, bool exclusive, bool create)
{
#ifdef _WIN32
    HANDLE h = CreateFileW(
        file.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        create ? OPEN_ALWAYS : OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    OVERLAPPED ov { };
    ov.OffsetHigh = 1;
    if (h != INVALID_HANDLE_VALUE && LockFileEx(h, LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0), 0, 1, 0, &ov)) {
        handle_ = reinterpret_cast<std::intptr_t>(h);
        return;
    }
    if (h != INVALID_HANDLE_VALUE) {
        CloseHandle(h);
    }
#else
    int fd = open(file.c_str(), O_RDONLY | O_CLOEXEC | (create ? O_CREAT : 0), 0600);
    if (fd >= 0 && flock(fd, (exclusive ? LOCK_EX : LOCK_SH) | LOCK_NB) == 0) {
        handle_ = fd;
        return;
    }
    if (fd >= 0) {
        close(fd);
    }
#endif
    throw std::runtime_error("Cannot lock installation. Close other instances and check permissions.");
}

// System locks are automatically released on abnormal exit as well.
Lock::~Lock()
{
#ifdef _WIN32
    CloseHandle(reinterpret_cast<HANDLE>(handle_));
#else
    close(static_cast<int>(handle_));
#endif
}

// Launch only known local programs with separate arguments, never through a shell.
int run_process(const Path& program, const std::vector<std::string>& args, const Path& cwd, bool wait, bool timeout)
{
#ifdef _WIN32
    std::wstring cmd = L"\"" + program.wstring() + L"\"";
    for (const auto& arg : args) {
        if (arg.find('"') != std::string::npos) {
            throw std::runtime_error("Invalid process argument");
        }
        cmd += L" \"" + path(arg).wstring() + L"\"";
    }
    STARTUPINFOW startup { };
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process { };
    // Missing DLLs and invalid binaries must fail without a modal Windows error dialog.
    const DWORD mode = GetThreadErrorMode();
    SetThreadErrorMode(mode | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, nullptr);
    const BOOL launched = CreateProcessW(program.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, cwd.c_str(), &startup, &process);
    SetThreadErrorMode(mode, nullptr);
    if (!launched) {
        throw std::runtime_error("Cannot launch update process");
    }
    CloseHandle(process.hThread);
    DWORD code = 0;
    if (wait) {
        if (WaitForSingleObject(process.hProcess, timeout ? 30000 : INFINITE) == WAIT_TIMEOUT) {
            TerminateProcess(process.hProcess, 1);
            WaitForSingleObject(process.hProcess, INFINITE);
        }
        if (!GetExitCodeProcess(process.hProcess, &code)) {
            code = 1;
        }
    }
    CloseHandle(process.hProcess);
    return static_cast<int>(code);
#else
    std::vector<char*> argv { const_cast<char*>(program.c_str()) };
    for (const auto& arg : args) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);
    // Successful exec closes the writer. Report startup errors before waiting for a readiness file.
    int started[2];
    if (pipe(started) != 0) {
        throw std::runtime_error("Cannot monitor update process");
    }
    if (fcntl(started[1], F_SETFD, FD_CLOEXEC) < 0) {
        close(started[0]);
        close(started[1]);
        throw std::runtime_error("Cannot monitor update process");
    }
    auto pid = fork();
    if (pid < 0) {
        close(started[0]);
        close(started[1]);
        throw std::runtime_error("Cannot fork updater");
    }
    if (pid == 0) {
        close(started[0]);
        if (chdir(cwd.c_str()) == 0) {
            execv(program.c_str(), argv.data());
        }
        while (write(started[1], "!", 1) < 0 && errno == EINTR) {
        }
        _exit(127);
    }
    close(started[1]);
    char error;
    ssize_t count;
    do {
        count = read(started[0], &error, 1);
    } while (count < 0 && errno == EINTR);
    close(started[0]);
    if (count != 0) {
        if (count > 0) {
            while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {
            }
        }
        throw std::runtime_error("Cannot launch update process");
    }
    if (!wait) {
        return 0;
    }
    int status = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    for (;;) {
        auto result = waitpid(pid, &status, timeout ? WNOHANG : 0);
        if (result == pid) {
            return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        if (result < 0 && errno != EINTR) {
            return 1;
        }
        if (timeout && std::chrono::steady_clock::now() >= deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            return 1;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
#endif
}

// Run an external copy so neither the executable nor its working directory blocks replacement.
void handoff(const Plan& plan)
{
    const auto work = plan.work();
    const auto program = work / helper;
    if (fs::exists(fs::symlink_status(program))) {
        fs::remove(program);
    }
    fs::copy_file(plan.root / helper, program);
    plan.save("prepared");
#ifdef _WIN32
    auto pid = GetCurrentProcessId();
#else
    auto pid = getpid();
#endif
    try {
        run_process(program, { "--apply", std::to_string(pid), plan.transaction }, work, false);
    }
    catch (...) {
        plan.save("cancelled");
        throw;
    }
    auto ready = work / ("ready-" + plan.transaction);
    for (int i = 0; i < 150; ++i) {
        if (fs::exists(ready)) {
            fs::remove(ready);
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    plan.save("cancelled");
    throw std::runtime_error("Updater did not acknowledge the transaction");
}
}
