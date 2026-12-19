#include "Credentials.h"
#include "Impl/SecretStore.h"
#include <cstdlib>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace update
{
using MAA_PROJECT_INTERFACE_NS::SecretStore;

// Strip the temporary CDK even when the process will run tasks directly.
std::string take_environment_key()
{
    constexpr auto name = "MAAPICLI_MIRRORCHYAN_CDK";
    const char* key = std::getenv(name);
    if (!key) {
        return { };
    }
    std::string result(key);
#ifdef _WIN32
    _putenv_s(name, "");
    SetEnvironmentVariableW(L"MAAPICLI_MIRRORCHYAN_CDK", nullptr);
#else
    unsetenv(name);
#endif
    return result;
}

// Keep encrypted credentials outside version snapshots and bind them to project and RID.
Credentials::Credentials(const Project& project, std::string override_key)
    : context_("MirrorChyan/" + std::to_string(project.name.size()) + "/" + project.name + "/" + project.rid)
    , override_(std::move(override_key))
{
    Path base;
#ifdef _WIN32
    if (auto* home = _wgetenv(L"LOCALAPPDATA")) {
        base = home;
    }
#else
    if (auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = xdg;
    }
    else if (auto* home = std::getenv("HOME")) {
        base = Path(home) / ".config";
    }
#endif
    if (base.is_absolute()) {
        file_ = base / "MaaPiCli/credentials" / id(context_);
    }
}

// Checking versions should never unlock the keychain.
bool Credentials::available() const
{
    return !override_.empty() || (!file_.empty() && fs::is_regular_file(file_));
}

// Do not silently accept a plaintext legacy password in updater settings.
std::string Credentials::get() const
{
    if (!override_.empty()) {
        return override_;
    }
    if (!available()) {
        return { };
    }
    const auto stored = read_file(file_);
    if (!stored.starts_with("dpapi:") && !stored.starts_with("keychain:") && !stored.starts_with("gcm:")) {
        throw std::runtime_error("Invalid stored CDK");
    }
    return SecretStore::decrypt(context_, stored);
}

// The system secret store must succeed before persistence is attempted.
void Credentials::store(const std::string& value)
{
    if (file_.empty() || value.empty()) {
        throw std::runtime_error("Cannot save CDK");
    }
    auto encrypted = SecretStore::encrypt(context_, value);
    if (encrypted.empty()) {
        throw std::runtime_error("CDK encryption failed");
    }
    write_file(file_, encrypted);
}

// Delete both the keychain entry and any local encrypted reference.
void Credentials::clear()
{
    override_.clear();
    if (!SecretStore::erase(context_)) {
        throw std::runtime_error("Cannot remove CDK from keychain");
    }
    if (!file_.empty()) {
        fs::remove(file_);
    }
}
}
