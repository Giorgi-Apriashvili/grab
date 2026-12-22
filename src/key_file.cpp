#include "key_file.hpp"

#include "ssh.hpp"
#include "util.hpp"

#ifdef _WIN32
#include <winsock2.h> // IWYU pragma: keep (before windows.h)

#include <windows.h> // IWYU pragma: keep (CreateFileW, ReadFile)
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <libssh2.h>
#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

namespace grab::key_file {

namespace {

constexpr std::size_t head_size = 4096;
constexpr std::size_t most_text = std::size_t{1024} * 1024;

constexpr std::string_view openssh_begin = "-----BEGIN OPENSSH PRIVATE KEY-----";
constexpr std::string_view putty_begin = "PuTTY-User-Key-File-";

std::string part_of(std::string text) {
    while (text.ends_with('.')) text.pop_back();
    return text;
}

// A file open for reading, closed with the object. Another program may go on writing, renaming or
// deleting it meanwhile.
class File {
public:
#ifdef _WIN32
    explicit File(const std::filesystem::path& path)
        : handle_(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (handle_ == INVALID_HANDLE_VALUE) error_ = GetLastError();
        else if (GetFileType(handle_) != FILE_TYPE_DISK) error_ = ERROR_BAD_FILE_TYPE; // a device, such as CON, waits
    }
    ~File() {
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
    }
    // Up to `into`'s size of what comes next; fewer only at the file's end or on an error.
    std::size_t read(std::span<char> into) {
        std::size_t got = 0;
        while (error_ == 0 && got < into.size()) {
            DWORD n = 0;
            if (!ReadFile(handle_, into.data() + got, static_cast<DWORD>(into.size() - got), &n, nullptr)) error_ = GetLastError();
            if (n == 0) break;
            got += n;
        }
        return got;
    }
#else
    explicit File(const std::filesystem::path& path) : handle_(::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)) {
        struct stat at{};
        if (handle_ < 0) error_ = static_cast<unsigned long>(errno);
        else if (fstat(handle_, &at) == 0 && !S_ISREG(at.st_mode)) error_ = S_ISDIR(at.st_mode) ? EISDIR : EINVAL;
    }
    ~File() {
        if (handle_ >= 0) ::close(handle_);
    }
    std::size_t read(std::span<char> into) {
        std::size_t got = 0;
        while (error_ == 0 && got < into.size()) {
            const auto n = ::read(handle_, into.data() + got, into.size() - got);
            if (n < 0) error_ = static_cast<unsigned long>(errno);
            if (n <= 0) break;
            got += static_cast<std::size_t>(n);
        }
        return got;
    }
#endif
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    File(File&&) = delete;
    File& operator=(File&&) = delete;
    // Why it couldn't be opened or read; "" when it could.
    [[nodiscard]] std::string why() const { return error_ == 0 ? std::string() : part_of(util::error_message(error_)); }

private:
#ifdef _WIN32
    HANDLE handle_;
#else
    int handle_;
#endif
    unsigned long error_ = 0;
};

std::string_view without_bom(std::string_view text) {
    if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
    return text;
}

// The first line of `text` that holds anything, without the white space around it.
std::string_view first_line(std::string_view text) {
    text = util::trim(without_bom(text));
    return util::trim(text.substr(0, text.find_first_of("\r\n")));
}

// The blob of a public key's line ("ssh-ed25519 AAAA... comment"); nullopt for anything else.
std::optional<std::string> blob_of_line(std::string_view line) {
    const auto type_end = line.find_first_of(" \t");
    if (type_end == std::string_view::npos) return std::nullopt;
    const auto rest = util::trim(line.substr(type_end));
    auto blob = util::base64_decode(rest.substr(0, rest.find_first_of(" \t")));
    if (!blob || ssh::key_type(*blob) != line.substr(0, type_end)) return std::nullopt;
    return blob;
}

// Whether `text` is a public key: OpenSSH's line, or one of the forms other programs save.
bool is_public(std::string_view text) {
    const auto line = first_line(text);
    return blob_of_line(line).has_value() || line == "-----BEGIN PUBLIC KEY-----" || line == "-----BEGIN RSA PUBLIC KEY-----" ||
           line == "---- BEGIN SSH2 PUBLIC KEY ----";
}

// A part of what may be a private key's text, wiped with the object. Given all its room at once, so that no
// copy of a part is left behind as it grows.
template <class Bytes>
struct Wiped {
    Bytes bytes{};
    Wiped() = default;
    ~Wiped() { OPENSSL_cleanse(bytes.data(), bytes.size()); }
    Wiped(const Wiped&) = delete;
    Wiped& operator=(const Wiped&) = delete;
    Wiped(Wiped&&) = delete;
    Wiped& operator=(Wiped&&) = delete;
};

// What an OpenSSH private key says before its private part, which nothing protects.
struct Header {
    std::string cipher; // "none": not protected
    std::string type;   // its public half's: "ssh-ed25519", "sk-ssh-ed25519@openssh.com"
};
std::optional<Header> openssh_header(std::string_view text) {
    const auto at = text.find(openssh_begin);
    if (at == std::string_view::npos) return std::nullopt;
    // The start is enough: the cipher, its salt and the public key's type. An unprotected key's private part
    // can be in it.
    Wiped<std::array<char, 1024>> base64;
    std::size_t length = 0;
    for (const char c : text.substr(at + openssh_begin.size())) {
        if (c == '-' || length == base64.bytes.size()) break;
        if (c != '\r' && c != '\n' && c != ' ' && c != '\t') base64.bytes[length++] = c;
    }
    Wiped<std::array<unsigned char, 768>> decoded;
    std::string_view digits(base64.bytes.data(), length);
    while (digits.ends_with('=')) digits.remove_suffix(1);
    digits = digits.substr(0, digits.size() / 4 * 4); // whole groups: a header is far shorter than its key
    const int size = EVP_DecodeBlock(decoded.bytes.data(), reinterpret_cast<const unsigned char*>(digits.data()),
                                     static_cast<int>(digits.size()));
    constexpr std::string_view magic{"openssh-key-v1\0", 15};
    if (size <= 0) return std::nullopt;
    std::string_view in(reinterpret_cast<const char*>(decoded.bytes.data()), static_cast<std::size_t>(size));
    if (!in.starts_with(magic)) return std::nullopt;
    in.remove_prefix(magic.size());
    const auto cipher = ssh::take_string(in);
    if (!cipher || !ssh::take_string(in) || !ssh::take_string(in) || in.size() < 8) return std::nullopt; // the kdf, its salt
    in.remove_prefix(8); // how many keys (1), and the public half's length: the start of it is enough
    return Header{.cipher = std::string(*cipher), .type = std::string(ssh::take_string(in).value_or(""))};
}

// Whether libssh2 can undo `cipher`, the one an OpenSSH key is protected with (ssh-keygen -Z).
bool knows_cipher(LIBSSH2_SESSION* session, std::string_view cipher) {
    const char** names = nullptr;
    const int n = libssh2_session_supported_algs(session, LIBSSH2_METHOD_CRYPT_CS, &names);
    bool found = false;
    for (int i = 0; i < n; ++i) found = found || cipher == names[i];
    if (names != nullptr) libssh2_free(session, static_cast<void*>(names));
    return found;
}

// Whether it is `passphrase` that doesn't open the protected PEM key `text`, rather than a cipher this
// OpenSSL no longer has (DES) or a damaged file. libssh2 looks at one of OpenSSL's errors only, and a wrong
// passphrase gives others about once in 300: what it decrypts to ends as a right one's would, and then isn't
// a key.
bool wrong_for_pem(std::string_view text, const std::string& passphrase) {
    ERR_clear_error();
    const std::unique_ptr<BIO, decltype(&BIO_free)> in(BIO_new_mem_buf(text.data(), static_cast<int>(text.size())), &BIO_free);
    std::string given = passphrase; // OpenSSL takes it as not const
    const std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)> key(
        in ? PEM_read_bio_PrivateKey(in.get(), nullptr, nullptr, given.data()) : nullptr, &EVP_PKEY_free);
    OPENSSL_cleanse(given.data(), given.size());
    bool decrypted = false; // or not, for its passphrase
    bool unknown = false;
    while (const unsigned long e = ERR_get_error()) {
        decrypted = decrypted || ERR_GET_LIB(e) == ERR_LIB_PROV || ERR_GET_LIB(e) == ERR_LIB_ASN1;
        unknown = unknown || ERR_GET_LIB(e) == ERR_LIB_EVP;
    }
    return !key && decrypted && !unknown;
}

// A session with no connection: what libssh2 would send is taken here instead, and it is told the send
// failed, so nothing it was asked for goes on.
struct Taken {
    std::string packet;
    // NOLINTNEXTLINE(bugprone-easily-swappable-parameters): libssh2's
    static LIBSSH2_SEND_FUNC(send) {
        (void)socket, (void)flags;
        static_cast<Taken*>(*abstract)->packet.append(static_cast<const char*>(buffer), length);
        return -1;
    }
    static LIBSSH2_RECV_FUNC(recv) {
        (void)socket, (void)buffer, (void)length, (void)flags, (void)abstract;
        return -1;
    }
};

// The public key in the login request of `packet`, as libssh2 writes it before any cipher is agreed: its
// length and its padding's, then the request (RFC 4252, 7): the user, the service, "publickey", no
// signature, the algorithm, the key.
std::string asked_with(std::string_view packet) {
    if (packet.size() < 6) return {};
    std::string_view in = packet.substr(6);
    if (!ssh::take_string(in) || !ssh::take_string(in) || ssh::take_string(in) != "publickey" || in.empty()) return {};
    in.remove_prefix(1);
    if (!ssh::take_string(in)) return {};
    return std::string(ssh::take_string(in).value_or(""));
}

Look judge(std::string_view text, const std::string& passphrase) {
    Look out;
    ssh::start_library();
    Taken taken;
    const std::unique_ptr<LIBSSH2_SESSION, decltype(&libssh2_session_free)> session(
        libssh2_session_init_ex(nullptr, nullptr, nullptr, &taken), &libssh2_session_free);
    if (!session) {
        out.detail = "libssh2: no session";
        return out;
    }
    libssh2_session_callback_set2(session.get(), LIBSSH2_CALLBACK_SEND, reinterpret_cast<libssh2_cb_generic*>(&Taken::send));
    libssh2_session_callback_set2(session.get(), LIBSSH2_CALLBACK_RECV, reinterpret_cast<libssh2_cb_generic*>(&Taken::recv));
    libssh2_session_set_blocking(session.get(), 0);
    ERR_clear_error(); // libssh2 would take one left behind for this key's
    // As Connection::log_in asks it: the key is decoded first, then the request is sent.
    const int rc = libssh2_userauth_publickey_frommemory(session.get(), "grab", 4, nullptr, 0, text.data(), text.size(),
                                                         passphrase.empty() ? nullptr : passphrase.c_str());
    const std::string blob = asked_with(taken.packet);
    const std::string type = ssh::key_type(blob);
    if (rc == LIBSSH2_ERROR_SOCKET_SEND && !type.empty()) {
        if (type.starts_with("sk-")) {
            out.state = State::security_key;
            return out;
        }
        out.state = State::opens;
        out.public_line = std::format("{} {}", type, util::base64_encode(blob));
        out.hash = util::sha256_hex(text);
        return out;
    }
    char* words = nullptr;
    libssh2_session_last_error(session.get(), &words, nullptr, 0);
    out.detail = std::format("libssh2 {}: {}", rc, words != nullptr ? words : "no text");
    // Why not, from its header: libssh2 says the same of most of these.
    if (const auto header = openssh_header(text)) {
        if (header->type.starts_with("sk-")) out.state = State::security_key;
        else if (header->cipher == "none" || !knows_cipher(session.get(), header->cipher)) out.state = State::not_a_key;
        else out.state = passphrase.empty() ? State::passphrase_needed : State::passphrase_wrong;
    } else if (text.contains("-----BEGIN ENCRYPTED PRIVATE KEY-----") || text.contains("Proc-Type: 4,ENCRYPTED")) {
        out.state = passphrase.empty()                  ? State::passphrase_needed
                    : wrong_for_pem(text, passphrase) ? State::passphrase_wrong
                                                      : State::not_a_key;
    } else if (is_public(text)) {
        out.state = State::public_key;
    }
    return out;
}

} // namespace

Text::~Text() { OPENSSL_cleanse(bytes.data(), bytes.size()); }

std::expected<Text, std::string> read(const std::filesystem::path& file) {
    File in(file);
    std::array<char, head_size> head{};
    const std::size_t got = in.read(head);
    // No key is binary, and none of PuTTY's is one grab reads: the rest stays unread.
    const std::string_view start(head.data(), got);
    const bool whole = got == head.size() && !start.contains('\0') && !first_line(start).starts_with(putty_begin);
    Text out;
    // Its whole room at once, so that no copy of a part is left behind as it grows.
    out.bytes.resize(whole ? most_text : got);
    std::ranges::copy(start, out.bytes.begin());
    const std::size_t more = whole ? in.read(std::span(out.bytes).subspan(got)) : 0;
    out.bytes.resize(got + more);
    OPENSSL_cleanse(head.data(), head.size());
    if (auto why = in.why(); !why.empty()) return std::unexpected(std::move(why));
    return out;
}

Look look(const std::filesystem::path& file, const std::string& passphrase) {
    const auto text = read(file);
    if (!text) return Look{.state = State::unreadable, .reason = text.error(), .detail = {}, .public_line = {}, .hash = {}};
    return judge(text->bytes, passphrase);
}

Look look_in(std::string_view text, const std::string& passphrase) { return judge(text, passphrase); }

std::optional<std::string> public_blob(const std::filesystem::path& file) {
    std::filesystem::path pub = file;
    if (util::to_lower(util::path_to_utf8(file.extension())) != ".pub") pub += ".pub";
    Wiped<std::array<char, 4 * head_size>> head; // a certificate's line is longer than a key's
    File in(pub);
    const std::size_t got = in.read(head.bytes); // a private key's, for one that is misnamed
    return blob_of_line(first_line(std::string_view(head.bytes.data(), got)));
}

std::vector<std::filesystem::path> find_keys(const std::filesystem::path& folder) {
    struct Named {
        int rank;
        std::string name;
        std::filesystem::path path;
    };
    std::vector<Named> files;
    std::error_code ec;
    if (folder.empty()) return {};
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code gone;
        if (!it->is_regular_file(gone)) continue;
        std::string name = util::to_lower(util::path_to_utf8(it->path().filename()));
        // OpenSSH's own files, which hold no key; a public one is looked at beside its key only.
        if (name.ends_with(".pub") || name.starts_with("known_hosts") || name.starts_with("authorized_keys") || name == "config") {
            continue;
        }
        const int rank = name == "id_ed25519" ? 0 : name.starts_with("id_") ? 1 : 2;
        files.push_back(Named{.rank = rank, .name = std::move(name), .path = it->path()});
    }
    std::ranges::sort(files, {}, [](const Named& f) { return std::tie(f.rank, f.name); });

    std::size_t opened = 0;
    // Whether `is` holds for the first line of `file`. What was read with it can be a whole short key.
    const auto line_of = [&opened](const std::filesystem::path& file, auto is) {
        ++opened;
        Wiped<std::array<char, 128>> head;
        File in(file);
        const std::size_t got = in.read(head.bytes);
        return static_cast<bool>(is(first_line(std::string_view(head.bytes.data(), got))));
    };
    const auto private_header = [](std::string_view line) {
        return line.starts_with("-----BEGIN ") && line.ends_with("PRIVATE KEY-----");
    };
    const auto device_key = [](std::string_view line) { return line.starts_with("sk-"); };
    std::vector<std::filesystem::path> out;
    for (const auto& f : files) {
        if (opened >= most_read) break;
        if (f.name.starts_with("id_") && f.name.ends_with("_sk")) continue;
        if (!line_of(f.path, private_header)) continue;
        std::filesystem::path pub = f.path;
        pub += ".pub";
        if (std::filesystem::is_regular_file(pub, ec) && opened < most_read && line_of(pub, device_key)) continue;
        out.push_back(f.path);
    }
    return out;
}

std::filesystem::path usual_folder() {
#ifdef _WIN32
    const auto home = util::getenv_utf8("USERPROFILE");
#else
    const auto home = util::getenv_utf8("HOME");
#endif
    if (!home || home->empty()) return {};
    return util::path_from_utf8(*home) / ".ssh";
}

} // namespace grab::key_file
