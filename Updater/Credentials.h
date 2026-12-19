#pragma once
#include "Update.h"

namespace update
{
// Capture the override once, then remove it before any children can inherit it.
std::string take_environment_key();

struct CdkStatus
{
    bool expired;
    std::string description;
};

CdkStatus describe_cdk(long long expires, long long now);

class Credentials
{
public:
    Credentials(const Project& project, std::string override_key);
    bool available() const;
    std::string_view source() const;
    void use_session(std::string value);
    std::string get() const;
    void store(const std::string& value);
    void clear();

private:
    std::string context_;
    std::string session_;
    std::string override_;
    Path file_;
};
}
