#include "Update.h"

#include <algorithm>
#include <archive.h>
#include <archive_entry.h>
#include <array>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace update
{
namespace
{
// Resolve archive names as portable paths before touching the destination.
Path relative_name(const char* raw)
{
    if (!raw || !*raw) {
        throw std::runtime_error("Missing archive filename");
    }
    std::string name(raw);
    if (name.find_first_of("\\:") != std::string::npos) {
        throw std::runtime_error("Invalid archive filename");
    }
    auto p = path(name);
    if (p.has_root_path()) {
        throw std::runtime_error("Absolute archive path");
    }
    for (const auto& part : p) {
        if (part == "..") {
            throw std::runtime_error("Archive path traversal");
        }
#ifdef _WIN32
        if (part != "." && (part.native().ends_with(L' ') || part.native().ends_with(L'.'))) {
            throw std::runtime_error("Ambiguous Windows path");
        }
#endif
    }
    return p.lexically_normal();
}

// Accept either a flat package or one containing a single outer directory.
Path project_root(const Path& stage)
{
    if (fs::is_regular_file(stage / "interface.json")) {
        return stage;
    }
    fs::directory_iterator it(stage);
    if (it != fs::directory_iterator() && it->is_directory()) {
        Path root = it->path();
        if (++it == fs::directory_iterator() && fs::is_regular_file(root / "interface.json")) {
            return root;
        }
    }
    throw std::runtime_error("Expected one project root with interface.json");
}
}

// Materialize ordinary files first. No archive links exist during file writes.
Path extract(const Path& file, const Path& stage, const Cancel& cancel)
{
    if (!fs::create_directory(stage)) {
        throw std::runtime_error("Staging directory already exists");
    }
    std::unique_ptr<archive, decltype(&archive_read_free)> reader(archive_read_new(), archive_read_free);
    auto* ar = reader.get();
    archive_read_support_filter_gzip(ar);
    archive_read_support_format_tar(ar);
    archive_read_support_format_zip(ar);
#ifdef _WIN32
    int status = archive_read_open_filename_w(ar, file.c_str(), 65536);
#else
    int status = archive_read_open_filename(ar, file.c_str(), 65536);
#endif
    if (status != ARCHIVE_OK) {
        throw std::runtime_error("Cannot open update archive");
    }
    const auto output = tree_path(stage);
    std::vector<std::pair<Path, Path>> links;
    archive_entry* entry = nullptr;
    std::array<char, 65536> buffer { };
    while ((status = archive_read_next_header(ar, &entry)) == ARCHIVE_OK) {
        if (cancel()) {
            throw std::runtime_error("Extraction cancelled");
        }
        const char* raw = archive_entry_pathname_utf8(entry);
        auto rel = relative_name(raw ? raw : archive_entry_pathname(entry));
        const auto dest = output / rel;
        const auto type = archive_entry_filetype(entry);
        if (archive_entry_hardlink(entry)) {
            throw std::runtime_error("Archive hard links are not supported");
        }
        if (type == AE_IFDIR) {
            fs::create_directories(dest);
            continue;
        }
        if (fs::exists(fs::symlink_status(dest))) {
            throw std::runtime_error("Conflicting archive entries");
        }
        fs::create_directories(dest.parent_path());
#ifndef _WIN32
        if (type == AE_IFLNK) {
            auto* target = archive_entry_symlink(entry);
            if (!target || path(target).has_root_path()) {
                throw std::runtime_error("Invalid link");
            }
            links.emplace_back(dest, path(target));
            continue;
        }
#endif
        if (type != AE_IFREG) {
            throw std::runtime_error("Unsupported special archive entry");
        }
        std::ofstream out;
        out.exceptions(std::ios::failbit | std::ios::badbit);
        out.open(dest, std::ios::binary);
        for (;;) {
            auto size = archive_read_data(ar, buffer.data(), buffer.size());
            if (size < 0) {
                throw std::runtime_error("Corrupt update archive");
            }
            if (!size) {
                break;
            }
            if (cancel()) {
                throw std::runtime_error("Extraction cancelled");
            }
            out.write(buffer.data(), size);
        }
        out.close();
#ifndef _WIN32
        if (archive_entry_perm(entry) & 0111) {
            fs::permissions(dest, fs::perms::owner_exec, fs::perm_options::add);
        }
#endif
    }
    if (status != ARCHIVE_EOF || archive_read_close(ar) != ARCHIVE_OK) {
        throw std::runtime_error("Incomplete update archive");
    }
    const Path root = project_root(stage);
    for (const auto& [dest, target] : links) {
        const auto relative = dest.lexically_relative(root);
        if (relative.empty() || *relative.begin() == "..") {
            throw std::runtime_error("Archive link outside the project");
        }
        if (fs::exists(fs::symlink_status(dest))) {
            throw std::runtime_error("Duplicate link");
        }
        fs::create_symlink(target, dest);
    }
    const auto canonical_root = fs::canonical(root);
    for (const auto& [dest, target] : links) {
        // A link that leaves and re-enters the wrapper breaks when we rename the project.
        auto resolved = dest.parent_path();
        for (const auto& component : target) {
            resolved = fs::canonical(resolved / component);
            const auto relative = resolved.lexically_relative(canonical_root);
            if (relative.empty() || *relative.begin() == "..") {
                throw std::runtime_error("Archive link escapes the project");
            }
        }
    }
    return root;
}
}
