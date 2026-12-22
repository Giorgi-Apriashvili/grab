// Key files looked at on this PC (ADD-SERVER.md 5.2): a key of every type and form ssh-keygen makes opens
// exactly when a login with it works, everything else is told apart, and nothing of a private key shows.
// The logins go to the test rclone's `serve sftp` on 127.0.0.1; those cases are skipped without it or
// Windows' ssh-keygen. Every key is made for the run.

#include "key_file.hpp"
#include "ssh.hpp"
#include "ssh_pool.hpp"
#include "util.hpp"

#include "scoped_env.hpp"
#include "test_tools.hpp"
#include "throwaway_key.hpp"

#include <doctest/doctest.h>

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include "rclone_serve.hpp"

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)
#endif

using namespace grab;
namespace fs = std::filesystem;
using key_file::State;

namespace {

// A folder of its own under the temp folder, its name with a space and characters that aren't ASCII.
struct Folder {
    explicit Folder(const std::string& name) : dir(fs::temp_directory_path() / util::path_from_utf8(name + " მისი ключ é")) {
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir);
    }
    ~Folder() {
        try {
            std::error_code ec;
            fs::remove_all(dir, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("a test folder wasn't removed\n", stderr);
        }
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
    Folder(Folder&&) = delete;
    Folder& operator=(Folder&&) = delete;
    // `name` in it, holding `text`.
    [[nodiscard]] fs::path file(const std::string& name, std::string_view text) const {
        const auto path = dir / util::path_from_utf8(name);
        REQUIRE(util::write_file_atomic(path, text));
        return path;
    }
    fs::path dir;
};

void put(std::string& out, std::string_view s) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<char>((s.size() >> shift) & 0xFF));
    out.append(s);
}

// An OpenSSH private key's text as its header says: protected with `cipher` ("none"), of `type`, its
// private part made up.
struct Says {
    std::string_view cipher;
    std::string_view type;
};
std::string openssh_text(const Says& says) {
    const auto [cipher, type] = says;
    std::string blob;
    put(blob, type);
    put(blob, std::string(32, 'p'));
    std::string bytes("openssh-key-v1\0", 15);
    put(bytes, cipher);
    put(bytes, cipher == "none" ? "none" : "bcrypt");
    put(bytes, cipher == "none" ? std::string() : std::string(24, 's'));
    bytes += std::string("\0\0\0\1", 4);
    put(bytes, blob);
    put(bytes, std::string(160, 'x'));
    std::string out = "-----BEGIN OPENSSH PRIVATE KEY-----\n";
    const std::string base64 = util::base64_encode(bytes);
    for (std::size_t at = 0; at < base64.size(); at += 70) out += base64.substr(at, 70) + "\n";
    return out + "-----END OPENSSH PRIVATE KEY-----\n";
}

std::string public_line(std::string_view type) {
    std::string blob;
    put(blob, type);
    put(blob, std::string(32, 'p'));
    return std::format("{} {} me@pc\n", type, util::base64_encode(blob));
}

} // namespace

TEST_CASE("key files: what isn't a private key grab can read is told apart, whatever passphrase is given (ADD-SERVER.md 5.2)") {
    const Folder in("grab-test-key-kinds");
    struct Case {
        std::string name;
        std::string text;
        State state;
    };
    const std::vector<Case> cases{
        {.name = "id_ed25519.pub", .text = public_line("ssh-ed25519"), .state = State::public_key},
        {.name = "no ending", .text = "\r\n" + public_line("ssh-rsa"), .state = State::public_key},
        {.name = "id_sk.pub", .text = public_line("sk-ssh-ed25519@openssh.com"), .state = State::public_key},
        {.name = "pem.pub", .text = "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEA\n-----END PUBLIC KEY-----\n", .state = State::public_key},
        {.name = "putty.pub", .text = "---- BEGIN SSH2 PUBLIC KEY ----\nAAAA\n---- END SSH2 PUBLIC KEY ----\n", .state = State::public_key},
        {.name = "key.ppk",
         .text = "PuTTY-User-Key-File-3: ssh-ed25519\r\nEncryption: none\r\nComment: made up\r\nPublic-Lines: 1\r\nAAAA\r\n",
         .state = State::not_a_key},
        {.name = "notes.txt", .text = "the server's password is on the fridge\n", .state = State::not_a_key},
        {.name = "empty", .text = "", .state = State::not_a_key},
        {.name = "picture.png", .text = std::string("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16), .state = State::not_a_key},
        {.name = "certificate.pem", .text = "-----BEGIN CERTIFICATE-----\nMIIB\n-----END CERTIFICATE-----\n", .state = State::not_a_key},
        {.name = "cut off", .text = test::throwaway_key().substr(0, 60), .state = State::not_a_key},
        {.name = "id_ed25519_sk", .text = openssh_text({.cipher = "none", .type = "sk-ssh-ed25519@openssh.com"}), .state = State::security_key},
        {.name = "id_ecdsa_sk", .text = openssh_text({.cipher = "aes256-ctr", .type = "sk-ecdsa-sha2-nistp256@openssh.com"}), .state = State::security_key},
        {.name = "made up", .text = openssh_text({.cipher = "none", .type = "ssh-ed25519"}), .state = State::not_a_key},
        {.name = "unknown cipher", .text = openssh_text({.cipher = "rot13", .type = "ssh-ed25519"}), .state = State::not_a_key},
    };
    for (const auto& c : cases) {
        CAPTURE(c.name);
        const auto file = in.file(c.name, c.text);
        for (const std::string passphrase : {"", "fake-phrase"}) {
            const auto look = key_file::look(file, passphrase);
            CHECK(static_cast<int>(look.state) == static_cast<int>(c.state));
            CHECK(look.reason.empty());
            CHECK(look.public_line.empty());
            CHECK_FALSE(look.detail.contains("fake-phrase"));
        }
    }
    const auto plain = key_file::look(in.file("a key", test::throwaway_key()), "");
    CHECK(static_cast<int>(plain.state) == static_cast<int>(State::opens));
    CHECK(plain.public_line.starts_with("ssh-ed25519 AAAA"));
    // A passphrase given to a key that has none does no harm, as a login takes it.
    CHECK(static_cast<int>(key_file::look_in(test::throwaway_key(), "fake-phrase").state) == static_cast<int>(State::opens));
}

TEST_CASE("key files: a wrong passphrase of a PEM key is told as that however it fails to decrypt, a cipher grab doesn't have isn't") {
    const std::string locked = test::locked_pem_key("fake-right");
    const auto state = [](std::string_view text, const std::string& passphrase) {
        return static_cast<int>(key_file::look_in(text, passphrase).state);
    };
    CHECK(state(locked, "fake-right") == static_cast<int>(State::opens));
    CHECK(state(locked, "") == static_cast<int>(State::passphrase_needed));
    // About one wrong passphrase in 300 decrypts to something that ends as it should and is no key.
    int other = 0;
    for (int i = 0; i < 1500; ++i) other += state(locked, std::format("fake-wrong-{}", i)) == static_cast<int>(State::passphrase_wrong) ? 0 : 1;
    CHECK(other == 0);
    // An old key's cipher, which no passphrase opens here.
    std::string old = locked;
    const auto at = old.find("AES-128-CBC");
    REQUIRE(at != std::string::npos);
    CHECK(state(old.replace(at, 11, "DES-CBC"), "fake-right") == static_cast<int>(State::not_a_key));
    CHECK(state(old.replace(at, 7, "ROT-13"), "fake-right") == static_cast<int>(State::not_a_key));
}

TEST_CASE("key files: one the system won't give says its reason, a sentence without its period") {
    const Folder in("grab-test-key-unreadable");
    const auto gone = key_file::look(in.dir / "gone", "");
    CHECK(static_cast<int>(gone.state) == static_cast<int>(State::unreadable));
    CHECK_FALSE(gone.reason.empty());
    CHECK_FALSE(gone.reason.ends_with('.'));
    const auto folder = key_file::look(in.dir, "");
    CHECK(static_cast<int>(folder.state) == static_cast<int>(State::unreadable));
    CHECK_FALSE(folder.reason.empty());
#ifdef _WIN32
    CHECK(gone.reason + "." == util::error_message(ERROR_FILE_NOT_FOUND));
    // Held by a program that shares it with nobody.
    const auto file = in.file("held", test::throwaway_key());
    const HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    REQUIRE(held != INVALID_HANDLE_VALUE);
    const auto busy = key_file::look(file, "");
    CloseHandle(held);
    CHECK(static_cast<int>(busy.state) == static_cast<int>(State::unreadable));
    CHECK(util::error_message(ERROR_SHARING_VIOLATION).starts_with(busy.reason));
    CHECK(static_cast<int>(key_file::look(file, "").state) == static_cast<int>(State::opens));
#endif
}

TEST_CASE("key files: only the start of a file that can't be a key is read, at most 1 MiB of one that could") {
    const Folder in("grab-test-key-read");
    CHECK(key_file::read(in.file("zeros", std::string(std::size_t{2} << 20U, '\0')))->bytes.size() == 4096);
    CHECK(key_file::read(in.file("ppk", "PuTTY-User-Key-File-2: ssh-rsa\r\n" + std::string(9000, 'x')))->bytes.size() == 4096);
    CHECK(key_file::read(in.file("text", std::string(std::size_t{2} << 20U, 'x')))->bytes.size() == std::size_t{1} << 20U);
    CHECK(key_file::read(in.file("a key", test::throwaway_key()))->bytes == test::throwaway_key());
    // A key behind a long comment, which a login has always found.
    const std::string late = std::string(5000, '#') + "\n" + test::throwaway_key();
    CHECK(key_file::read(in.file("late", late))->bytes == late);
}

#ifdef _WIN32
TEST_CASE("key files: a key of every type and form ssh-keygen makes opens, and logs in, or says what its passphrase needs (rclone serve sftp)") {
    const auto keygen = test::ssh_keygen();
    if (!keygen) {
        MESSAGE("no ssh-keygen.exe; skipped");
        return;
    }
    const Folder in("grab-test-key-forms");
    const auto plain = fs::temp_directory_path() / "grab-test-key-forms-made"; // ssh-keygen takes ASCII paths surely
    std::error_code ec;
    fs::remove_all(plain, ec);
    fs::create_directories(plain);
    struct Key {
        std::string name;
        std::vector<std::string> how;
        bool any_cipher = false; // one libssh2 may not know: then it is no key grab can read
    };
    std::vector<Key> keys;
    const std::vector<std::pair<std::string, std::vector<std::string>>> types{{"ed25519", {"-t", "ed25519"}},
                                                                             {"rsa", {"-t", "rsa", "-b", "2048"}},
                                                                             {"ecdsa256", {"-t", "ecdsa", "-b", "256"}},
                                                                             {"ecdsa384", {"-t", "ecdsa", "-b", "384"}},
                                                                             {"ecdsa521", {"-t", "ecdsa", "-b", "521"}}};
    for (const auto& [name, type] : types) {
        for (const std::string form : {"", "PEM", "PKCS8"}) {
            auto how = type;
            if (!form.empty()) how.insert(how.end(), {"-m", form});
            keys.push_back({.name = name + form, .how = how});
        }
    }
    for (const std::string cipher : {"aes256-ctr", "aes128-cbc", "3des-cbc", "aes256-gcm@openssh.com", "chacha20-poly1305@openssh.com"}) {
        keys.push_back({.name = "cipher " + cipher, .how = {"-t", "ed25519", "-Z", cipher}, .any_cipher = true});
    }
    const std::string phrase = "fake phrase; $1 \"x";
    std::string authorized;
    struct Made {
        std::string name;
        fs::path file;
        bool locked = false;
        bool any_cipher = false;
    };
    std::vector<Made> made;
    for (const auto& k : keys) {
        for (const bool locked : {false, true}) {
            if (k.any_cipher && !locked) continue;
            const std::string name = k.name + (locked ? " locked" : "");
            const auto file = plain / std::format("k{}", made.size());
            auto how = k.how;
            if (locked && made.size() > 6) how.insert(how.end(), {"-a", "1"}); // the first as it comes; bcrypt is slow
            test::make_key(*keygen, file, how, locked ? phrase : "");
            authorized += util::read_file(file.string() + ".pub").value_or("");
            const std::string text = util::read_file(file).value_or("");
            REQUIRE_FALSE(text.empty());
            made.push_back({.name = name, .file = in.file(name, text), .locked = locked, .any_cipher = k.any_cipher});
            // As other programs save it: CR LF line ends, blank lines after it.
            std::string crlf;
            for (const char c : text) crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
            made.push_back({.name = name + " crlf", .file = in.file(name + " crlf", crlf), .locked = locked, .any_cipher = k.any_cipher});
            made.push_back({.name = name + " blank", .file = in.file(name + " blank", text + "\n\n"), .locked = locked, .any_cipher = k.any_cipher});
        }
    }
    fs::remove_all(plain, ec);
    const test::SftpServe serve("grab-test-key-forms-serve", {.user = "tester", .password = {}, .authorized = authorized});
    if (!serve.here()) MESSAGE(test::no_test_rclone << ": no logins");
    // Whether a login gives libssh2 this key and passphrase and gets in: by the call grab has always made.
    const auto logs_in = [&](const fs::path& file, const std::string& passphrase) {
        auto target = serve.target();
        target.key_file = file;
        target.key_passphrase = passphrase;
        try {
            return ssh::open_session(target) != nullptr;
        } catch (const ssh::Error& e) {
            CHECK_FALSE(std::string(e.what()).contains("fake"));
            return false;
        }
    };
    for (const auto& k : made) {
        CAPTURE(k.name);
        const auto right = key_file::look(k.file, k.locked ? phrase : "");
        CAPTURE(right.detail);
        const bool opens = right.state == State::opens;
        // Its public half as ssh-keygen wrote it, which the login then needn't decode the key for.
        if (opens) CHECK(authorized.contains(right.public_line + " "));
        if (opens) CHECK(right.hash == util::sha256_hex(util::read_file(k.file).value_or("")));
        if (k.any_cipher && !opens) {
            MESSAGE(k.name << ": libssh2 can't undo this cipher (" << right.detail << ")");
            CHECK(static_cast<int>(right.state) == static_cast<int>(State::not_a_key));
        } else {
            CHECK(opens);
        }
        const int offered = serve.here() ? serve.key_attempts() : 0;
        if (serve.here()) CHECK(logs_in(k.file, k.locked ? phrase : "") == opens);
        if (!k.locked || !opens) continue;
        CHECK(static_cast<int>(key_file::look(k.file, "").state) == static_cast<int>(State::passphrase_needed));
        CHECK(static_cast<int>(key_file::look(k.file, "fake-wrong").state) == static_cast<int>(State::passphrase_wrong));
        if (serve.here() && k.name.ends_with(" locked")) {
            const int right_ones = serve.key_attempts();
            CHECK(right_ones > offered);
            CHECK_FALSE(logs_in(k.file, ""));
            CHECK_FALSE(logs_in(k.file, "fake-wrong"));
            CHECK(serve.key_attempts() == right_ones); // nothing was offered for the others
        }
    }
}
#endif

TEST_CASE("key files: a folder's keys, id_ed25519 first, by their first line; FIDO keys and public halves left out") {
    const Folder in("grab-test-key-find");
    const std::string key = "-----BEGIN OPENSSH PRIVATE KEY-----\nmade up\n-----END OPENSSH PRIVATE KEY-----\n";
    for (const std::string name : {"id_rsa", "id_ed25519", "work", "ID_ecdsa", "id_ed25519_sk", "device", "id_rsa.pub", "config",
                                   "known_hosts", "known_hosts.old", "authorized_keys"}) {
        (void)in.file(name, key);
    }
    (void)in.file("pem", "\r\n-----BEGIN RSA PRIVATE KEY-----\r\nmade up\r\n");
    (void)in.file("device.pub", public_line("sk-ssh-ed25519@openssh.com"));
    (void)in.file("work.pub", public_line("ssh-ed25519"));
    (void)in.file("notes.txt", "see -----BEGIN OPENSSH PRIVATE KEY-----\n");
    fs::create_directories(in.dir / "id_folder");
    CHECK(key_file::find_keys(in.dir) ==
          std::vector<fs::path>{in.dir / "id_ed25519", in.dir / "ID_ecdsa", in.dir / "id_rsa", in.dir / "pem", in.dir / "work"});
    CHECK(key_file::find_keys(in.dir / "gone").empty());
    CHECK(key_file::find_keys({}).empty());

    // At most 20 files are opened: a folder of downloads isn't read through.
    const Folder many("grab-test-key-many");
    for (int i = 0; i < 30; ++i) (void)many.file(std::format("a{:02}", i), "no key\n");
    (void)many.file("z", key);
    (void)many.file("a05", key);
    CHECK(key_file::find_keys(many.dir) == std::vector<fs::path>{many.dir / "a05"});
    (void)many.file("id_z", key);
    CHECK(key_file::find_keys(many.dir) == std::vector<fs::path>{many.dir / "id_z", many.dir / "a05"});
}

TEST_CASE("key files: the public half beside a key, or a .pub itself; a private key is never taken for one") {
    const Folder in("grab-test-key-public");
    std::string blob;
    put(blob, "ssh-ed25519");
    put(blob, std::string(32, 'p'));
    const auto key = in.file("id", test::throwaway_key());
    CHECK_FALSE(key_file::public_blob(key).has_value());
    CHECK_FALSE(key_file::public_blob(in.file("odd.pub", test::throwaway_key())).has_value());
    const auto pub = in.file("id.pub", public_line("ssh-ed25519"));
    CHECK(key_file::public_blob(key) == blob);
    CHECK(key_file::public_blob(pub) == blob);
    CHECK(key_file::public_blob(in.file("ID2.PUB", public_line("ssh-ed25519"))) == blob);
    // A line whose type isn't the key's own.
    auto line = public_line("ssh-ed25519");
    CHECK_FALSE(key_file::public_blob(in.file("no.pub", "ssh-rsa" + line.substr(line.find(' ')))).has_value());
}

TEST_CASE("key files: the person's usual folder is .ssh in their profile") {
#ifdef _WIN32
    const char* const name = "USERPROFILE";
#else
    const char* const name = "HOME";
#endif
    const test::ScopedEnv home(name, "C:/Users/made up");
    CHECK(key_file::usual_folder() == fs::path("C:/Users/made up") / ".ssh");
    const test::ScopedEnv none(name, nullptr);
    CHECK(key_file::usual_folder().empty());
}
