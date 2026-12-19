#include "UpdateInteractor.h"
#include "Impl/TerminalText.h"
#include "input.h"

#include <chrono>
#include <ctime>
#include <iostream>
#include <stdexcept>
#ifdef _WIN32
#include "MaaUtils/SafeWindows.hpp"
#else
#include <unistd.h>
#endif

namespace update
{
namespace
{
std::atomic<bool> downloading = false;
std::atomic<bool> cancelled = false;
static_assert(std::atomic<bool>::is_always_lock_free);

// Never open a separate console for a hidden credential when stdin is redirected.
bool can_prompt_key()
{
#ifdef _WIN32
    DWORD mode = 0;
    return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
#else
    return isatty(STDIN_FILENO) != 0;
#endif
}

// Collect an explicit affirmative answer. Closed input never implies consent.
bool confirm(const std::string& message)
{
    auto reply = read_line(message + " [y/N] ");
    return reply && (*reply == "y" || *reply == "Y");
}

// Mark only the cancellable portion of the update as interruptible.
struct DownloadScope
{
    // Reset cancellation before each attempt.
    DownloadScope()
    {
        cancelled = false;
        downloading = true;
    }

    // Do not intercept task cancellation while the updater is idle.
    ~DownloadScope() { downloading = false; }
};

// Let the desktop handle opening the backup without interpolating paths into commands.
void open_backup(const Path& dir)
{
    std::cout << "Backup directory: " << utf8(dir) << '\n';
    if (!fs::is_directory(dir)) {
        return;
    }
#ifdef _WIN32
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOW);
#elif defined(__APPLE__)
    run_process("/usr/bin/open", { utf8(dir) }, dir, true);
#else
    if (fs::exists("/usr/bin/xdg-open")) {
        run_process("/usr/bin/xdg-open", { utf8(dir) }, dir, true);
    }
#endif
}
}

// Start at most one automatic request, without reading the saved CDK.
UpdateInteractor::UpdateInteractor(Path root, Project project, Options options, std::string key)
    : root_(std::move(root))
    , project_(std::move(project))
    , options_(std::move(options))
    , settings_(load_settings(root_))
    , credentials_(project_, std::move(key))
{
    if (!options_.channel.empty()) {
        settings_.channel = options_.channel;
    }
    if (!options_.source.empty()) {
        settings_.source = options_.source;
    }
    if (!options_.install && !options_.check && !options_.check_cdk && !options_.direct && !options_.disable && settings_.startup
        && std::time(nullptr) - settings_.checked >= 86400) {
        pending_ = std::async(std::launch::async, [this] { return query(); });
    }
}

// Bound shutdown time when an automatic query is still running.
UpdateInteractor::~UpdateInteractor()
{
    stopping_ = true;
    if (pending_.valid()) {
        pending_.wait();
    }
}

// Signal handlers only update lock-free flags.
bool UpdateInteractor::interrupt()
{
    if (!downloading.load()) {
        return false;
    }
    cancelled.store(true);
    return true;
}

// Public release queries never carry credentials.
Release UpdateInteractor::query() const
{
    return check(project_, settings_.channel, [this](const auto& url) { return get_https(url, [this] { return stopping_.load(); }); });
}

// Only persist the normal channel, not temporary command-line overrides.
void UpdateInteractor::remember_check()
{
    if (!options_.channel.empty() || !options_.source.empty()) {
        return;
    }
    settings_.checked = std::time(nullptr);
    try {
        save_settings(root_, settings_);
    }
    catch (const std::exception& e) {
        std::cerr << "Cannot save update preferences: " << e.what() << '\n';
    }
}

// Read credentials from a non-echoing terminal, outside managed project files.
bool UpdateInteractor::prompt_key()
{
    if (project_.rid.empty() || options_.yes || !can_prompt_key()) {
        return false;
    }
    std::cout << "\nConfigure MirrorChyan CDK\n1. Use for this session only\n2. Save securely\n3. Cancel\n";
    auto choice = input(3);
    if (!choice || *choice == 3) {
        return false;
    }
    std::cout << "MirrorChyan CDK (hidden): " << std::flush;
    auto key = read_hidden_line();
    std::cout << '\n';
    if (!key || key->empty()) {
        return false;
    }
    if (*choice == 1) {
        credentials_.use_session(std::move(*key));
    }
    else {
        credentials_.store(*key);
    }
    return true;
}

// Keep every selection pinned to the release the user has seen.
bool UpdateInteractor::prepare(const Release& release, std::string source)
{
    if (executable().parent_path() != root_ || !fs::is_regular_file(root_ / helper)) {
        throw std::runtime_error("A bundled CLI and MaaPiCliUpdater are required. Please update manually.");
    }
    auto transaction = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    Plan plan { root_, executable().filename(), project_.name, project_.version, release.version, transaction, !options_.install };
    auto work = plan.work();
    fs::create_directories(work);
    if (fs::canonical(work) != work) {
        throw std::runtime_error("Unsafe update workspace");
    }
    Lock lock(work / "update.lock", true);
    if (fs::exists(work / "state.json")) {
        std::string phase;
        read_plan(work, phase);
        if (phase != "completed" && phase != "rolled_back" && phase != "cancelled") {
            throw std::runtime_error("Unfinished update. Close all instances and run " + utf8(work / helper) + " --recover");
        }
    }
    std::cout << "Installation: " << utf8(root_) << "\nBackup: " << utf8(plan.backup())
              << "\nMigrating config/ and debug/. Other personal files will remain in the backup.\n";
    if (!options_.yes && !confirm("Install this full package?")) {
        return false;
    }
    Path file;
    bool switched = false;
    for (;;) {
        try {
            std::string key;
            if (source == "mirrorchyan") {
                key = credentials_.get();
                if (key.empty() && settings_.source == "mirrorchyan" && !options_.yes) {
                    if (!prompt_key()) {
                        return false;
                    }
                    if (query().version != release.version) {
                        throw std::runtime_error("Release changed. Check again before installing.");
                    }
                    key = credentials_.get();
                }
            }
            DownloadScope scope;
            auto stop = [] {
                return cancelled.load();
            };
            auto list =
                assets(project_, settings_.channel, release.version, source, key, [&](const auto& url) { return get_https(url, stop); });
            size_t index = 0;
            if (list.size() > 1) {
                if (options_.yes) {
                    throw std::runtime_error("Multiple matching packages. Select one interactively.");
                }
                for (size_t i = 0; i < list.size(); ++i) {
                    std::cout << i + 1 << ". " << MaaPiCliTerminal::sanitize(list[i].name) << '\n';
                }
                auto selected = input(list.size(), "Select package");
                if (!selected) {
                    return false;
                }
                index = *selected - 1;
            }
            const auto& asset = list[index];
            if (source == "mirrorchyan") {
                std::cout << describe_cdk(asset.expires, std::time(nullptr)).description;
            }
            std::cout << "Downloading and checking SHA-256 from " << source << "...\n";
            file = download(asset, work / "downloads" / release.version, stop);
            break;
        }
        catch (const UpdateError& error) {
            if (switched || cancelled) {
                throw;
            }
            const auto alternate = fallback_source(project_, settings_.source, source, credentials_.available(), error.reason);
            if (!alternate) {
                throw;
            }
            source = *alternate;
            switched = true;
            std::cerr << error.what() << "\nAutomatically switching to " << (source == "github" ? "GitHub" : "MirrorChyan") << " for "
                      << release.version << "...\n";
        }
    }
    std::cout << "Extracting and validating package...\n";
    const auto unpack = work / ("unpack-" + transaction);
    try {
        DownloadScope scope;
        auto candidate = extract(file, unpack, [] { return cancelled.load(); });
        validate_package(plan, candidate);
        std::uintmax_t required = 0;
        for (auto dir : { "config", "debug" }) {
            if (!fs::is_directory(root_ / dir)) {
                continue;
            }
            for (const auto& item : fs::recursive_directory_iterator(tree_path(root_) / dir)) {
                if (item.is_regular_file()) {
                    required += item.file_size();
                }
            }
        }
        if (fs::space(work).available < required) {
            throw std::runtime_error("Insufficient space for user data");
        }
        if (cancelled) {
            throw std::runtime_error("Update cancelled");
        }
        fs::rename(candidate, plan.stage());
        if (candidate != unpack) {
            fs::remove(unpack);
        }
    }
    catch (...) {
        std::error_code ignored;
        fs::remove_all(tree_path(unpack), ignored);
        throw;
    }
    std::cout << "Waiting for installation. To monitor the final result run:\n\"" << utf8(work / helper) << "\" --wait " << transaction
              << '\n';
    handoff(plan);
    return true;
}

// Skip only automatic prompts. Explicit checks always show the current release.
bool UpdateInteractor::present(const Release& release, bool automatic, bool check_only)
{
    remember_check();
    if (!release.warning.empty()) {
        std::cerr << release.warning << '\n';
    }
    const auto current = version(project_.version);
    const auto target = version(release.version);
    if (automatic && ((current && target && *target <= *current) || settings_.skipped == release.version)) {
        return false;
    }
    const auto source = source_for(project_, settings_.source, credentials_.available());
    std::cout << "\nProject: " << MaaPiCliTerminal::sanitize(project_.name)
              << "\nCurrent version: " << MaaPiCliTerminal::sanitize(project_.version)
              << "\nLatest version: " << MaaPiCliTerminal::sanitize(release.version) << "\nChannel: " << settings_.channel
              << "\nVersion source: " << release.source << "\nDownload source: " << source << '\n';
    if (!current || !target || project_.name.empty()) {
        if (options_.install) {
            throw std::runtime_error("Missing project name or incomparable versions");
        }
        std::cout << "Missing project name or incomparable versions. Automatic installation disabled.\n";
        return false;
    }
    if (*target <= *current) {
        std::cout << "No newer version available.\n";
        return false;
    }
    std::cout << "Release notes:\n" << MaaPiCliTerminal::sanitize(release.notes, true) << '\n';
    if (options_.check || check_only) {
        return false;
    }
    if (automatic) {
        std::cout << "1. Update now\n2. Remind me later\n3. Skip this version\n4. Update settings\n";
        auto action = input(4, "Select action", 2);
        if (!action || *action == 2) {
            return false;
        }
        if (*action == 3) {
            settings_.skipped = release.version;
            save_settings(root_, settings_);
            return false;
        }
        if (*action == 4) {
            return menu();
        }
    }
    return prepare(release, source);
}

// Handle menu changes on the foreground thread only.
bool UpdateInteractor::menu()
{
    for (;;) {
        std::cout << "\n### Update management ###\nChannel: " << settings_.channel << "\nDownload source: " << settings_.source
                  << "\nCheck on startup: " << (settings_.startup ? "Enabled" : "Disabled")
                  << "\nMirrorChyan CDK: " << credentials_.source()
                  << "\n1. Check for updates\n2. Change channel\n3. Change download source\n4. Configure MirrorChyan CDK"
                     "\n5. Clear MirrorChyan CDK\n6. Toggle startup check\n7. Open backup directory\n8. Back\n";
        auto action = input(8);
        if (!action || *action == 8) {
            return false;
        }
        if (*action == 1) {
            return present(query(), false);
        }
        if (*action == 2) {
            auto choice = input(3, "1. Stable  2. Beta  3. Alpha");
            if (!choice) {
                return false;
            }
            settings_.channel = *choice == 1 ? "stable" : *choice == 2 ? "beta" : "alpha";
            settings_.checked = 0;
            settings_.skipped.clear();
        }
        if (*action == 3) {
            auto choice = input(3, "1. Auto  2. GitHub  3. MirrorChyan");
            if (!choice) {
                return false;
            }
            if ((*choice == 2 && project_.github.empty()) || (*choice == 3 && project_.rid.empty())) {
                std::cout << "This project does not declare that source.\n";
                continue;
            }
            settings_.source = *choice == 1 ? "auto" : *choice == 2 ? "github" : "mirrorchyan";
        }
        if (*action == 4) {
            if (prompt_key()) {
                present(query(), false, true);
            }
        }
        if (*action == 5) {
            credentials_.clear();
        }
        if (*action == 6) {
            settings_.startup = !settings_.startup;
        }
        if (*action == 7) {
            open_backup(work_dir(root_) / "backup");
        }
        if (*action == 2 || *action == 3 || *action == 6) {
            save_settings(root_, settings_);
        }
    }
}

// Never print a background result while a prompt or task is active.
bool UpdateInteractor::interact(bool automatic)
{
    using namespace std::chrono_literals;
    try {
        if (automatic) {
            if (!pending_.valid() || pending_.wait_for(0s) != std::future_status::ready) {
                return false;
            }
            return present(pending_.get(), true);
        }
        if (pending_.valid()) {
            stopping_ = true;
            pending_.wait();
            pending_ = { };
            stopping_ = false;
        }
        return menu();
    }
    catch (const std::exception& e) {
        std::cerr << "Update: " << e.what() << '\n';
        return false;
    }
}

// Only a dedicated, confirmed inquiry may request authorization outside a download.
int UpdateInteractor::check_cdk()
{
    if (project_.rid.empty() || !project_.multi.has_value()) {
        throw std::runtime_error("This project does not specify a MirrorChyan RID and platform policy.");
    }
    if (!credentials_.available() && (options_.yes || !can_prompt_key())) {
        throw std::runtime_error("No MirrorChyan CDK configured");
    }
    if (!options_.yes && !confirm("Checking CDK validity may consume one daily download quota.\nContinue?")) {
        return 1;
    }
    auto key = credentials_.get();
    if (key.empty() && !options_.yes && can_prompt_key()) {
        std::cout << "MirrorChyan CDK (hidden, this query only): " << std::flush;
        key = read_hidden_line().value_or("");
        std::cout << '\n';
    }
    const auto expires =
        cdk_expiration(project_, settings_.channel, key, [](const auto& url) { return get_https(url, [] { return false; }); });
    const auto status = describe_cdk(expires, std::time(nullptr));
    std::cout << status.description;
    return status.expired ? 1 : 0;
}

// A successful handoff is pending, not a confirmed installation.
int UpdateInteractor::command()
{
    if (options_.check_cdk) {
        return check_cdk();
    }
    return present(query(), false) ? 10 : 0;
}
}
