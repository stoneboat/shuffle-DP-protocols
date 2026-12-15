#pragma once

#include <emp-tool/io/net_io_channel.h>
#include <omp.h>
#include <poll.h>
#include <sys/socket.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <exception>
#include <memory>
#include <stdexcept>
#include <vector>

namespace secure_shuffler::integration {

// Exceptions must leave the OpenMP region on the calling thread.
template<class F>
void parallelFor(size_t count, F work, int workers = omp_get_max_threads()) {
    if (!count) return;
    std::exception_ptr error;
    std::atomic<bool> failed{false};
    const int threads = std::min<size_t>(count, workers);
    #pragma omp parallel for num_threads(threads) schedule(static)
    for (size_t i = 0; i < count; ++i) {
        if (failed.load(std::memory_order_relaxed)) continue;
        try {
            work(i);
        } catch (...) {
            if (!failed.exchange(true)) error = std::current_exception();
        }
    }
    if (error) std::rethrow_exception(error);
}

class ClientSockets {
    std::vector<std::unique_ptr<emp::NetIO>> sockets_;

public:
    const int workers;
    ClientSockets(int clients, int port)
        : sockets_(clients), workers(std::min({clients, omp_get_max_threads(), 4})) {
        parallelFor(clients, [&](size_t c) {
            sockets_[c] = std::make_unique<emp::NetIO>(nullptr, port + c, true);
        }, workers);
    }

    // Each worker owns disjoint sockets. Drain whichever client is ready on
    // either server, even when the other server is reading a different client.
    // Use recv exclusively on these input sockets, never buffered stdio reads.
    template<class F>
    void drain(F consume) {
        std::atomic<bool> stop{false};
        parallelFor(workers, [&](size_t worker) {
            std::vector<pollfd> fds;
            for (size_t c = worker; c < sockets_.size(); c += workers)
                fds.push_back({sockets_[c]->consocket, POLLIN, 0});
            std::vector<unsigned char> buffer(128 * 1024);
            size_t pending = fds.size();
            try {
                while (pending && !stop.load()) {
                    if (poll(fds.data(), fds.size(), 100) < 0) {
                        if (errno == EINTR) continue;
                        throw std::runtime_error("Cannot poll client sockets");
                    }
                    for (size_t i = 0; i < fds.size(); ++i) {
                        auto& fd = fds[i];
                        if (!fd.revents) continue;
                        auto n = recv(fd.fd, buffer.data(), buffer.size(), MSG_DONTWAIT);
                        if (n < 0) {
                            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                            throw std::runtime_error("Client upload failed");
                        }
                        consume(worker, worker + i * workers, buffer.data(), size_t(n));
                        if (!n) {
                            fd.fd = -1;
                            --pending;
                        }
                    }
                }
            } catch (...) {
                stop.store(true);
                throw;
            }
        }, workers);
    }
};

} // namespace secure_shuffler::integration
