#pragma once

// The key files on this PC a server's login can use (ADD-SERVER.md 5.2): whether grab can log in with
// one, looked at here before anything is asked of a server, and which files of a folder are keys.
// Everything stays on this PC: a private key's text is read, judged and wiped, and nothing of it is kept,
// logged or shown.

#include <cstddef>
#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace grab::key_file {

enum class State {
    opens,             // a key grab can log in with, opened with the passphrase given when it has one
    unreadable,        // the system won't give it (Look::reason)
    public_key,        // the public half: a .pub, or a public key's line
    security_key,      // a FIDO key ("sk-..."): the file alone signs nothing
    not_a_key,         // nothing libssh2 reads as a private key: a PuTTY .ppk, a DSA key, any other file
    passphrase_needed, // protected, and no passphrase was given
    passphrase_wrong,  // protected, and the one given doesn't open it
};

struct Look {
    State state = State::not_a_key;
    std::string reason; // unreadable: the system's sentence, without its last period
    std::string detail; // libssh2's code and words, for grab.log and the window's Details
    // opens: its public half as a .pub's line ("ssh-ed25519 AAAA..."), which spares the login one decoding
    // of a protected key, and the SHA-256 of the text it came from (the login reads the file again).
    std::string public_line;
    std::string hash;
};

// Whether a login can use `file` with `passphrase` ("" for none). The judge is libssh2 itself, on a
// session that never connects, by the very call a login makes: a key that logs in is never turned down
// here. Only when that fails does the file's header say why. At most the first 1 MiB is read, and only
// the start of a file that can't be a key's text.
[[nodiscard]] Look look(const std::filesystem::path& file, const std::string& passphrase);
// The same for a key's own text (the one kept in grab's store).
[[nodiscard]] Look look_in(std::string_view text, const std::string& passphrase);

// A private key's text, wiped with the object.
struct Text {
    Text() = default;
    ~Text();
    Text(const Text&) = delete;
    Text& operator=(const Text&) = delete;
    Text(Text&& other) noexcept = default;
    Text& operator=(Text&&) = delete;
    std::string bytes;
};
// `file` for a login, as look() reads it; else the system's sentence.
[[nodiscard]] std::expected<Text, std::string> read(const std::filesystem::path& file);

// The blob of the public key that goes with `file`: <file>.pub's, or `file`'s own when it is a .pub.
// nullopt when there is none, or it holds no public key's line. A private key is never opened for it.
[[nodiscard]] std::optional<std::string> public_blob(const std::filesystem::path& file);

// The private keys in `folder` (not in its subfolders), id_ed25519 first, then the others named id_*,
// then the rest, by name: each file whose first line is a private key's header. At most `most_read` files
// are opened, for their first line only. FIDO keys are left out (id_*_sk, or an "sk-..." .pub beside the
// file): the file can't log in without its device, which ssh-agent talks to.
inline constexpr std::size_t most_read = 20;
[[nodiscard]] std::vector<std::filesystem::path> find_keys(const std::filesystem::path& folder);
// Where a person's keys usually are: %USERPROFILE%\.ssh; empty when that isn't set.
[[nodiscard]] std::filesystem::path usual_folder();

} // namespace grab::key_file
