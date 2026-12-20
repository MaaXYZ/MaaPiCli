#include "Update.h"

#include <chrono>
#include <fstream>
#include <meojson/json.hpp>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace update
{
namespace
{
// Reject symlinks and Windows junctions on both sides of a migration.
bool linked(const Path& p)
{
#ifdef _WIN32
    DWORD attrs = GetFileAttributesW(p.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    return fs::is_symlink(fs::symlink_status(p));
#endif
}

// Copy into the new package without deleting newly shipped defaults.
void copy_data(const Path& old, const Path& dest)
{
    if (linked(old) || linked(dest)) {
        throw std::runtime_error("Linked user data cannot be migrated");
    }
    if (fs::is_directory(old)) {
        fs::create_directories(dest);
        for (const auto& item : fs::directory_iterator(old)) {
            copy_data(item.path(), dest / item.path().filename());
        }
    }
    else if (fs::is_regular_file(old)) {
        fs::create_directories(dest.parent_path());
        fs::copy_file(old, dest, fs::copy_options::overwrite_existing);
    }
    else {
        throw std::runtime_error("Unsupported user data");
    }
}

// Confirm the release identity without executing the candidate.
void identity(const Path& root, const std::string& project, const std::string& tag)
{
    const auto file = root / "interface.json";
    if (project.empty() || linked(root) || linked(file)) {
        throw std::runtime_error("Unsafe project layout");
    }
    auto value = json::parse(read_file(file));
    if (!value || value->get("name", "") != project || value->get("version", "") != tag) {
        throw std::runtime_error("Project name or version does not match");
    }
}

// Roll back only when the old directory can be positively identified.
void restore(const Plan& p)
{
    identity(p.backup(), p.project, p.current);
    try {
        p.save("restoring");
    }
    catch (const std::exception&) {
        // A full disk can prevent journal writes. The previous phase and backup
        // still identify the interrupted transaction, so restore the files first.
    }
    if (fs::exists(p.root)) {
        identity(p.root, p.project, p.target);
        fs::rename(p.root, p.work() / ("failed-" + p.transaction));
    }
    fs::rename(p.backup(), p.root);
    p.save("rolled_back");
}
}

// Only caller-approved paths can be migrated. No undeclared PI fields are consumed.
void migrate(const Path& from, const Path& to, const std::vector<Path>& files)
{
    for (const auto& rel : files) {
        if (rel.empty() || rel.has_root_path() || rel == "interface.json" || rel == helper
            || rel.has_extension() && rel.extension() == ".exe") {
            throw std::runtime_error("Invalid migration path");
        }
        Path old = tree_path(from), dest = tree_path(to);
        for (const auto& part : rel) {
            if (part.empty() || part == "." || part == ".." || utf8(part).find_first_of("*?:\\") != std::string::npos) {
                throw std::runtime_error("Invalid migration path");
            }
            old /= part;
            dest /= part;
            if (linked(old) || linked(dest)) {
                throw std::runtime_error("Unsafe migration path");
            }
        }
        if (fs::exists(old)) {
            copy_data(old, dest);
        }
    }
}

// Derive paths instead of trusting arbitrary locations in saved state.
Path Plan::work() const
{
    return work_dir(root);
}

// Keep a unique complete snapshot for each installation attempt.
Path Plan::backup() const
{
    return work() / "backup" / (current + "-" + transaction);
}

// Never reuse a partially migrated candidate for another transaction.
Path Plan::stage() const
{
    return work() / ("stage-" + transaction);
}

// Record file-switch intentions before making any changes.
void Plan::save(const std::string& phase) const
{
    json::value state =
        json::object { { "root", utf8(root) }, { "entry", utf8(entry) },       { "project", project }, { "current", current },
                       { "target", target },   { "transaction", transaction }, { "restart", restart }, { "phase", phase } };
    write_file(work() / "state.json", state.format());
    std::ofstream(work() / "update.log", std::ios::app) << transaction << ' ' << phase << '\n';
}

// A helper must never follow an arbitrary root, filename or path from a state file.
Plan read_plan(const Path& work, std::string& phase)
{
    auto data = json::parse(read_file(work / "state.json"));
    if (!data) {
        throw std::runtime_error("Invalid transaction file");
    }
    Plan p { path(data->get("root", "")), path(data->get("entry", "")), data->get("project", ""),   data->get("current", ""),
             data->get("target", ""),     data->get("transaction", ""), data->get("restart", false) };
    phase = data->get("phase", "");
    if (p.entry.empty() || p.entry != p.entry.filename() || p.entry == "." || p.entry == ".." || p.root != p.root.lexically_normal()
        || p.work() != work || fs::weakly_canonical(work) != work || p.transaction.empty()
        || p.transaction.find_first_not_of("0123456789") != std::string::npos || !version(p.current) || !version(p.target)
        || *version(p.target) <= *version(p.current)) {
        throw std::runtime_error("Invalid transaction paths or versions");
    }
    return p;
}

// A renamed PiCLI must have the same entry point and ship the next updater.
void validate_package(const Plan& p, const Path& candidate)
{
    identity(candidate, p.project, p.target);
    for (const auto& file : { candidate / p.entry, candidate / helper }) {
        if (linked(file) || !fs::is_regular_file(file)) {
            throw std::runtime_error("Missing project CLI or updater");
        }
#ifndef _WIN32
        fs::permissions(file, fs::perms::owner_exec, fs::perm_options::add);
#endif
    }
}

// Resume conservatively after interruption. Once verified, never revert a valid newer version.
void recover(const Path& work)
{
    if (!fs::exists(work / "state.json")) {
        return;
    }
    std::string phase;
    const auto p = read_plan(work, phase);
    if (phase == "completed" || phase == "rolled_back" || phase == "cancelled") {
        return;
    }
    if (phase == "verified") {
        identity(p.root, p.project, p.target);
        p.save("completed");
        return;
    }
    if (fs::exists(p.backup())) {
        restore(p);
    }
    else {
        identity(p.root, p.project, p.current);
        p.save("cancelled");
    }
}

// Switch entire directories on the same volume, with an intact backup at every destructive step.
void install(const Plan& p, const Verify& verify)
{
    identity(p.root, p.project, p.current);
    validate_package(p, p.stage());
    fs::create_directories(p.backup().parent_path());
    if (fs::exists(p.backup())) {
        throw std::runtime_error("Backup already exists");
    }
    p.save("backing_up");
    fs::rename(p.root, p.backup());
    try {
        p.save("backed_up");
        migrate(p.backup(), p.stage());
        p.save("migrated");
        fs::rename(p.stage(), p.root);
        p.save("installed");
        if (!verify(p.root / p.entry)) {
            throw std::runtime_error("New CLI verification failed");
        }
        p.save("verified");
    }
    catch (...) {
        restore(p);
        throw;
    }
    p.save("completed");
}
}
