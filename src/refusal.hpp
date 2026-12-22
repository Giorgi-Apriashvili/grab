#pragma once

// What grab says once a server refused its login (ADD-SERVER.md 5.9, decision 2). The refusal is
// remembered for every caller (ssh::Pool::Remembered), so the rest of the queue, and the command's
// other picks, make no login of their own: they say they weren't tried, and what to do. The window
// tells one item's end from another's here (Said), so a queue of 20 gives one real error and one
// notification.

#include "conn_budget.hpp"
#include "ssh.hpp"

#include <chrono>
#include <cstddef>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>

namespace grab::ssh {
class Pool;
} // namespace grab::ssh

namespace grab::refusal {

// "19:37": this PC's time.
[[nodiscard]] std::string clock_time(std::chrono::system_clock::time_point at);

// An item of `server` that wasn't tried because of `r`: "not tried: Box's login was refused at 19:37:
// Edit the server, then Retry". The refused login of the server's jump host is said in its own words,
// which name it: "not tried: the jump host Main: gate.example didn't accept this user name and password:
// Edit the jump host, then Retry". A changed host key, or one grab can't check: key_in_row's words after
// "not tried: ".
[[nodiscard]] std::string not_tried(std::string_view server, const ssh::Refused& r);
// A host key grab stopped at, short enough for a queue's row, and what to do: "Box's host key has changed:
// Host key… on its card in Settings, then Retry", "the jump host Main's host key has changed: Host key… on its
// card in Settings, then Retry"; "grab can't check Box's host key: ..." for a kind it doesn't know.
[[nodiscard]] std::string key_in_row(std::string_view server, const ssh::Refused& r);
// `error`, the own words of an item of `server` that `r` ended, as its row shows them: a host key's long
// sentence in key_in_row's ("3 files failed. a.bin: Box's host key has changed: ..."), or those after the
// item's; any other as it is.
[[nodiscard]] std::string in_row(std::string error, std::string_view server, const ssh::Refused& r);

// Whether a command's item that failed ends its run: by a login the server refused (`r`), with no
// connection of `pool` open that another item could still go over. Its other items are then not tried.
[[nodiscard]] bool ends_run(const std::optional<ssh::Refused>& r, const ssh::Pool& pool);
// What the command adds to the error that ends its run: "; the other 7 files were not tried", "" with
// none left. `noun`: "file" or "folder".
[[nodiscard]] std::string others_not_tried(std::size_t left, std::string_view noun);

// Why Browse can't list from the server, as its messages name it for the page (app.js puts it in
// words): "login" (its login was refused), "hostKeyChanged", "hostKey" (one grab can't check); "jump"
// (its jump host's login), "jumpKeyChanged" and "jumpKey" (its jump host's host key).
[[nodiscard]] std::string_view cause(const ssh::Refused& r);

// What to do about a login that failed for a preview or Play, after its words (". Edit the server in
// Settings to try again"): "" for one that may pass by itself. Never told by the words: a server's own
// can be quoted in them. A refused login is Edit's to
// put right; Test would only be one more failed login. One that failed on this PC (the agent, a key
// file) was never refused: Test tries it again. `kind`, `problem` and `from`: the login's (ssh::Error);
// a jump host's is put right by editing that server, not the one behind it. A host key that changed gets its
// own hint ("Check it with Host key… on its card in Settings, or `grab server trust Box`").
[[nodiscard]] std::string advice(budget::Failure kind, const ssh::Problem& problem, budget::From from);
// Its part for a host key alone, for what else is said in one line (a change in Browse, an upload's check): the
// hint of a key that changed, that grab can't check, or that may be of another kind now; "" for any other failure.
[[nodiscard]] std::string key_advice(const ssh::Problem& problem);

// The folder Browse shows, as its last request left it.
struct Shown {
    std::string_view server;
    int asked = 0;          // the last request
    int answered = 0;       // the last one that got its answer
    bool unreached = false; // that answer: the folder couldn't be listed for want of a connection
};
// Whether that folder is listed once more by itself, now that `server` was saved by an Edit or its Test
// worked (5.3): only when it is that server's, its request over, and it was refused or out of reach;
// never while `refused`, a refusal of `server` that is still kept.
[[nodiscard]] bool ask_again(const Shown& shown, std::string_view server, bool refused);

// The refusals the window's queue has said already.
class Said {
public:
    struct End {
        std::optional<std::string> words; // instead of the item's own error; nullopt: its own stay
        bool notify = true;               // its end is told in a notification
    };
    // An item of `server` failed by `r`. The first one of each refusal keeps its own error and is
    // told; the others say they weren't tried, unless they `moved` something in this run (a transfer
    // cut off by it keeps its own words), and aren't told one by one.
    [[nodiscard]] End ended(const std::string& server, const ssh::Refused& r, bool moved);

private:
    std::set<std::pair<std::string, std::chrono::system_clock::time_point>> said_; // server, when: a few
};

} // namespace grab::refusal
