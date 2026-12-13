#pragma once

#include <cstdint>
#include <ctime>
#include <stdexcept>

// Sum CPU time across all client threads. A descheduled process accrues no time.
// Use the same clock for nested encryption and socket-write deductions.
class ClientTimer {
    static std::int64_t now() {
        timespec ts{};
        if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) != 0)
            throw std::runtime_error("Cannot read client CPU clock");
        return std::int64_t(ts.tv_sec) * 1000000000 + ts.tv_nsec;
    }

    double& us_;
    const std::int64_t start_ = now();
public:
    explicit ClientTimer(double& us) : us_(us) {}
    ~ClientTimer() { us_ += (now() - start_) / 1000.0; }
};
