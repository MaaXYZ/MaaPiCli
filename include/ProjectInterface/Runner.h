#pragma once

#include <atomic>

#include "Types.h"

#include "ProjectInterface/Conf.h"

MAA_PROJECT_INTERFACE_NS_BEGIN

class RunCancellation
{
public:
    // Called by the signal handler. A request only applies to an active run.
    bool request(int exit_code) noexcept
    {
        if (exit_code <= 0) {
            return false;
        }
        int expected = active;
        return state_.compare_exchange_strong(expected, exit_code) || expected > 0;
    }

    int exit_code() const noexcept
    {
        const int state = state_.load();
        return state > 0 ? state : 0;
    }

private:
    friend class Runner;
    static constexpr int active = -1;
    static_assert(std::atomic<int>::is_always_lock_free);
    std::atomic<int> state_ { 0 };
};

class Runner
{
public:
    static bool run_pretasks(const std::vector<RuntimeParam::Pretask>& pretasks);
    static bool run(const RuntimeParam& param);
    static bool run(const RuntimeParam& param, RunCancellation* cancellation);
};

MAA_PROJECT_INTERFACE_NS_END
