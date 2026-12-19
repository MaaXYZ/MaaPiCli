#include "Credentials.h"
#include "Impl/SecretStore.h"
#include <cstdlib>
#include <ctime>
#include <stdexcept>
#ifdef _WIN32
#include <windows.h>
#endif

namespace update
{
using MAA_PROJECT_INTERFACE_NS::SecretStore;

// Format the server's Unix seconds in local time, but count complete 24-hour periods.
CdkStatus describe_cdk(long long expires, long long now)
{
    const CdkStatus unknown { false, "MirrorChyan CDK\n  Status: Unknown\n  Expiration: Unknown\n  Remaining: Unknown\n" };
    if (expires <= 0 || expires > 253'402'300'799LL) {
        return unknown;
    }
    const auto timestamp = static_cast<std::time_t>(expires);
    std::tm local { };
#ifdef _WIN32
    if (localtime_s(&local, &timestamp) != 0) {
#else
    if (!localtime_r(&timestamp, &local)) {
#endif
        return unknown;
    }
    char date[32];
    if (!std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &local)) {
        return unknown;
    }
    const bool expired = expires <= now;
    const auto days = (expires - now) / 86400;
    std::string remaining = expired ? "Expired" : "Less than 1 day";
    if (days > 0) {
        remaining = std::to_string(days) + (days == 1 ? " day" : " days");
    }
    std::string description = "MirrorChyan CDK\n  Status: ";
    description += expired ? "Expired" : "Valid";
    description += std::string("\n  Expiration: ") + date + "\n  Remaining: " + remaining + "\n";
    return { expired, std::move(description) };
}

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
    return !session_.empty() || !override_.empty() || (!file_.empty() && fs::is_regular_file(file_));
}

// Describe the effective source without decrypting anything.
std::string_view Credentials::source() const
{
    if (!session_.empty()) {
        return "Session only";
    }
    if (!override_.empty()) {
        return "Environment variable";
    }
    return available() ? "Saved securely" : "Not configured";
}

// A session key shadows the environment and the persistent store for this process only.
void Credentials::use_session(std::string value)
{
    session_ = std::move(value);
}

// Do not silently accept a plaintext legacy password in updater settings.
std::string Credentials::get() const
{
    if (!session_.empty()) {
        return session_;
    }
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
    session_.clear();
}

// Delete both the keychain entry and any local encrypted reference.
void Credentials::clear()
{
    session_.clear();
    override_.clear();
    if (!SecretStore::erase(context_)) {
        throw std::runtime_error("Cannot remove CDK from keychain");
    }
    if (!file_.empty()) {
        fs::remove(file_);
    }
}
}
