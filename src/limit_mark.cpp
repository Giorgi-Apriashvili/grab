#include "limit_mark.hpp"

#include "conn_budget.hpp"
#include "util.hpp"

#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

namespace grab::limit_mark {

std::string address(std::string_view host, int port) {
    std::string h = util::to_lower(util::trim(host));
    if (budget::is_storage_box(h)) {
        // "u123-sub1.your-storagebox.de" is u123's sub-account: the account's own name, no port.
        const auto dot = h.find('.');
        if (const auto sub = h.rfind("-sub", dot); sub != std::string::npos && sub + 4 < dot) {
            bool digits = true;
            for (auto i = sub + 4; i < dot; ++i) digits = digits && h[i] >= '0' && h[i] <= '9';
            if (digits) h.erase(sub, dot - sub);
        }
        return h;
    }
    return std::format("{}:{}", h, port);
}

std::filesystem::path file_for(const std::filesystem::path& limits_file) {
    return limits_file.parent_path() / "limits.lock";
}

namespace {

// Where `address`'s bytes start in the lock file: FNV-1a (32 bits) of it, times the places, so two
// addresses share bytes only when their digests collide (then they count as one: no save, never a
// wrong one).
std::uint64_t base_of(const std::string& address) {
    std::uint32_t h = 2166136261U;
    for (const char c : address) {
        h ^= static_cast<unsigned char>(c);
        h *= 16777619U;
    }
    return static_cast<std::uint64_t>(h) * static_cast<std::uint64_t>(Marks::places);
}

} // namespace

Marks::Marks(std::filesystem::path file) : file_(std::move(file)) {}

Marks::~Marks() {
#ifdef _WIN32
    // Closing the file drops every mark it holds.
    if (handle_ != nullptr) CloseHandle(static_cast<HANDLE>(handle_));
#endif
}

bool Marks::opened() {
    if (handle_ != nullptr) return true;
    if (unusable_) return false;
#ifdef _WIN32
    std::error_code ec;
    if (file_.has_parent_path()) std::filesystem::create_directories(file_.parent_path(), ec);
    const HANDLE h = CreateFileW(file_.c_str(), GENERIC_READ | GENERIC_WRITE,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        handle_ = h;
        return true;
    }
#endif
    unusable_ = true;
    return false;
}

bool Marks::lock(const std::string& address, int place, bool exclusive) {
#ifdef _WIN32
    const std::uint64_t at = base_of(address) + static_cast<std::uint64_t>(place);
    OVERLAPPED o{};
    o.Offset = static_cast<DWORD>(at & 0xFFFFFFFFU);
    o.OffsetHigh = static_cast<DWORD>(at >> 32);
    // A byte past the file's end is fine: the file stays empty.
    const DWORD flags = LOCKFILE_FAIL_IMMEDIATELY | (exclusive ? LOCKFILE_EXCLUSIVE_LOCK : 0);
    return LockFileEx(static_cast<HANDLE>(handle_), flags, 0, 1, 0, &o) != 0;
#else
    (void)address;
    (void)place;
    (void)exclusive;
    return false;
#endif
}

void Marks::unlock(const std::string& address, int place) {
#ifdef _WIN32
    const std::uint64_t at = base_of(address) + static_cast<std::uint64_t>(place);
    OVERLAPPED o{};
    o.Offset = static_cast<DWORD>(at & 0xFFFFFFFFU);
    o.OffsetHigh = static_cast<DWORD>(at >> 32);
    if (!UnlockFileEx(static_cast<HANDLE>(handle_), 0, 1, 0, &o)) {
        // Not locked here: nothing to drop.
    }
#else
    (void)address;
    (void)place;
#endif
}

void Marks::connected(const Place& place, bool busy) {
    const std::string& address = place.address;
    std::scoped_lock guard(mutex_);
    Held& held = held_[address];
    int& pools = held.servers[place.server];
    pools += busy ? 1 : -1;
    if (pools <= 0) held.servers.erase(place.server);
    if (!held.servers.empty() && held.place < 0 && opened()) {
        // The first free byte: one another program looks at (a shared lock of its own) is skipped too.
        for (int at = 0; at < places && held.place < 0; ++at) {
            if (lock(address, at, true)) held.place = at;
        }
    } else if (held.servers.empty() && held.place >= 0) {
        unlock(address, held.place);
        held.place = -1;
    }
    if (held.servers.empty() && held.place < 0) held_.erase(address);
}

bool Marks::others(const Place& place) {
    const std::string& address = place.address;
    std::scoped_lock guard(mutex_);
    int own = -1;
    if (const auto it = held_.find(address); it != held_.end()) {
        for (const auto& [name, pools] : it->second.servers) {
            if (name != place.server && pools > 0) return true;
        }
        own = it->second.place;
    }
    if (!opened()) return false;
    // Another program's mark is an exclusive lock: a shared one can't be had beside it.
    for (int at = 0; at < places; ++at) {
        if (at == own) continue;
        if (!lock(address, at, false)) return true;
        unlock(address, at);
    }
    return false;
}

bool Marks::holds(const std::string& address) {
    std::scoped_lock guard(mutex_);
    const auto it = held_.find(address);
    return it != held_.end() && it->second.place >= 0;
}

} // namespace grab::limit_mark
