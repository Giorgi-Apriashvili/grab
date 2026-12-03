#pragma once

// A program's refusal hook that takes its time over a limit the pool learned, and the seats a
// transfer holds above that limit afterwards (LIMITS.md 3.3): streams back from their rest
// meanwhile take seats under the old budget (fetch::Connections follows the drop only in the hook),
// and none may be held waiting in the pool above the new limit (ssh::Pool::acquire's `seated`).

#include "fetch.hpp"
#include "ssh_pool.hpp"

#include <atomic>
#include <chrono>
#include <stop_token>
#include <string>
#include <thread>
#include <utility>

namespace grab::test {

struct LateHook {
    // Sets `pool`'s hook: each refusal passed on to `connections` as a program's ssh::Pools hook
    // does, a lowered limit only after `late`. Then `id`'s seats on `server` are sampled every 10 ms
    // for 400 ms, from 100 ms after the limit was passed on.
    LateHook(ssh::Pool& pool, fetch::Connections& c, std::string s, int i, std::chrono::milliseconds late)
        : connections(c), server(std::move(s)), id(i) {
        pool.on_refusal([this, late](const ssh::Report& r) {
            if (r.verdict.lowered) std::this_thread::sleep_for(late);
            connections.refused(server, r.verdict);
            if (r.verdict.lowered) learned = r.verdict.limit;
        });
        watching = std::jthread([this](const std::stop_token& stop) {
            while (learned == 0) {
                if (stop.stop_requested()) return;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            for (int k = 0; k < 40 && !stop.stop_requested(); ++k) {
                ++samples;
                if (connections.active(server, id) > learned) ++over;
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
    }
    ~LateHook() = default;
    LateHook(const LateHook&) = delete;
    LateHook& operator=(const LateHook&) = delete;
    LateHook(LateHook&&) = delete;
    LateHook& operator=(LateHook&&) = delete;

    fetch::Connections& connections;
    std::string server;
    int id;
    std::atomic<int> learned{0}; // the limit, once passed on
    std::atomic<int> samples{0};
    std::atomic<int> over{0}; // samples with more seats than `learned`
    std::jthread watching;    // last: stopped and joined first
};

} // namespace grab::test
