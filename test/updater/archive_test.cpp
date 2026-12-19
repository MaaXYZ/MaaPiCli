#include "Updater/Update.h"
#include <archive.h>
#include <archive_entry.h>
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace update;

namespace
{
// Write a real archive, including a traversal fixture, without ever extracting through a shell.
void package(const Path& file, bool zip, const std::string& name, bool include_interface = false, const char* link = nullptr)
{
    std::unique_ptr<archive, decltype(&archive_write_free)> writer(archive_write_new(), archive_write_free);
    auto* ar = writer.get();
    if (zip) {
        archive_write_set_format_zip(ar);
    }
    else {
        archive_write_set_format_pax_restricted(ar);
        archive_write_add_filter_gzip(ar);
    }
#ifdef _WIN32
    auto result = archive_write_open_filename_w(ar, file.c_str());
#else
    auto result = archive_write_open_filename(ar, file.c_str());
#endif
    if (result != ARCHIVE_OK) {
        throw std::runtime_error("Cannot create fixture");
    }
    std::vector<std::string> names { name };
    if (include_interface) {
        names.emplace_back("interface.json");
    }
    if (link) {
        names.emplace_back("outer/bin/tool");
    }
    for (const auto& item : names) {
        std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
        archive_entry_set_pathname(entry.get(), item.c_str());
        archive_entry_set_filetype(entry.get(), AE_IFREG);
        archive_entry_set_perm(entry.get(), item == "outer/bin/tool" ? 0755 : 0644);
        archive_entry_set_size(entry.get(), 2);
        if (archive_write_header(ar, entry.get()) != ARCHIVE_OK || archive_write_data(ar, "{}", 2) != 2) {
            throw std::runtime_error("Fixture write failed");
        }
    }
    if (link) {
        std::unique_ptr<archive_entry, decltype(&archive_entry_free)> entry(archive_entry_new(), archive_entry_free);
        archive_entry_set_pathname(entry.get(), "outer/bin/current");
        archive_entry_set_filetype(entry.get(), AE_IFLNK);
        archive_entry_set_symlink(entry.get(), link);
        archive_entry_set_size(entry.get(), 0);
        if (archive_write_header(ar, entry.get()) != ARCHIVE_OK) {
            throw std::runtime_error("Cannot write symbolic link");
        }
    }
    if (archive_write_close(ar) != ARCHIVE_OK) {
        throw std::runtime_error("Fixture close failed");
    }
}
}

// Check both package layouts, SHA-256, offline cache reuse and extraction boundaries.
int main()
{
    auto tmp = fs::temp_directory_path() / ("pi-archive-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        const auto file = tmp / "package";
        write_file(file, "abc");
        const auto hash = sha256(file);
        if (hash != "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") {
            return 1;
        }
        fs::rename(file, tmp / hash);
        auto active = [] {
            return false;
        };
        if (download({ "asset", "", hash, 3 }, tmp, active) != tmp / hash) {
            return 1;
        }
        package(file, true, "interface.json");
        if (extract(file, tmp / "zip", active) != tmp / "zip") {
            return 1;
        }
        package(file, false, "outer/interface.json");
        if (extract(file, tmp / "tar", active) != tmp / "tar/outer") {
            return 1;
        }
#ifndef _WIN32
        package(file, false, "outer/interface.json", false, "../bin/tool");
        fs::rename(extract(file, tmp / "links", active), tmp / "installed");
        const auto executable = tmp / "installed/bin/current";
        if (!fs::is_symlink(executable) || read_file(executable) != "{}"
            || (fs::status(executable).permissions() & fs::perms::owner_exec) == fs::perms::none) {
            return 1;
        }
        for (auto target : { "/outside", "../../../package", "missing", "../../outer/bin/tool" }) {
            package(file, false, "outer/interface.json", false, target);
            try {
                extract(file, tmp / "invalid", active);
                std::cerr << "Accepted non-portable link: " << target << '\n';
                return 1;
            }
            catch (const std::runtime_error&) {
                fs::remove_all(tmp / "invalid");
            }
        }
#endif
        const std::string segment(90, 'a');
        const auto deep = segment + "/" + segment + "/" + segment + "/license.txt";
        package(file, true, deep, true);
        auto root = extract(file, tmp / "deep", active);
        if (read_file(tree_path(root) / path(deep).make_preferred()) != "{}") {
            return 1;
        }
        fs::remove_all(tree_path(root));
        package(file, true, "../escaped");
        try {
            extract(file, tmp / "attack", active);
            return 1;
        }
        catch (const std::runtime_error&) {
            if (fs::exists(tmp / "escaped")) {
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
