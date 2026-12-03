#pragma once

// The two programs' mark (LIMITS.md decision 5, 3.8). While a grab program (the window, a command)
// has connections open to a server, it holds a mark for the address that server's connection cap
// belongs to: a byte of its own in a lock file beside limits.json, locked with LockFileEx, which
// Windows drops with the process however it ends, so a mark never sticks. Another program then sees
// that one is connected there: while it is, a refusal lowers only the program's own live limit and
// saves nothing, and no try at one more starts or is judged, as what is left beside the other's
// connections isn't the server's limit. Two grab.conf files don't share limits.json, nor marks.

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

namespace grab::limit_mark {

// The address a server's connection cap belongs to: "host:port", the host in lower case; a Storage
// Box's account with its sub-accounts, on any port ("u123-sub1.your-storagebox.de" and
// "u123.your-storagebox.de", on 22 or 23: "u123.your-storagebox.de"), which share one cap.
[[nodiscard]] std::string address(std::string_view host, int port);
// The lock file beside limits.json `limits_file`.
[[nodiscard]] std::filesystem::path file_for(const std::filesystem::path& limits_file);

// A saved server of the program, and the address its cap belongs to (address()).
struct Place {
    std::string address;
    std::string server;
};

// One program's marks. Thread-safe.
class Marks {
public:
    // Programs one address can have marks of: a byte each, a program taking the first free one.
    static constexpr int places = 64;

    explicit Marks(std::filesystem::path file);
    ~Marks();
    Marks(const Marks&) = delete;
    Marks& operator=(const Marks&) = delete;

    // One of this program's pools of the place's server has connections now (true) or none any more
    // (false): the program holds its mark for the address while any of them has.
    void connected(const Place& place, bool busy);
    // Whether another is connected to the place's address than this program's server there: another
    // grab program holding its mark there, or another server of this program with connections there
    // (Box and Box.Guest, one account). Only this program's own when the lock file can't be opened.
    [[nodiscard]] bool others(const Place& place);
    // Whether this program holds its mark for `address` now.
    [[nodiscard]] bool holds(const std::string& address);

private:
    struct Held {
        std::map<std::string, int> servers; // server -> its pools with connections
        int place = -1;                     // the byte this program locked (-1: none)
    };
    // The lock file, opened at the first use; false when it can't be. Under the lock.
    [[nodiscard]] bool opened();
    // Locks byte `place` of `address`'s range (exclusive: a mark; else shared: a look at another's),
    // without waiting. Under the lock.
    [[nodiscard]] bool lock(const std::string& address, int place, bool exclusive);
    void unlock(const std::string& address, int place);

    std::filesystem::path file_;
    std::mutex mutex_;
    void* handle_ = nullptr; // the lock file
    bool unusable_ = false;  // it couldn't be opened: no marks of other programs
    std::map<std::string, Held> held_;
};

} // namespace grab::limit_mark
