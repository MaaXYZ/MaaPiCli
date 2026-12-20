#pragma once
#include "Updater/Credentials.h"
#include <future>

namespace update
{
// The CLI owns discovery and input. The installer only sees a version-pinned local plan.
class UpdateInteractor
{
public:
    UpdateInteractor(Path root, Project project, Options options, std::string key);
    ~UpdateInteractor();
    bool interact(bool automatic);
    int command();
    static bool interrupt();

private:
    Release query() const;
    bool present(const Release& release, bool automatic, bool check_only = false);
    bool menu();
    bool prepare(const Release& release, std::string source);
    bool prompt_key();
    int check_cdk();
    void remember_check();

    Path root_;
    Project project_;
    Options options_;
    Settings settings_;
    Credentials credentials_;
    std::future<Release> pending_;
    std::atomic<bool> stopping_ = false;
};
}
