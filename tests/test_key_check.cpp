// A server's host keys beside the ones grab trusts for its address (key_check.hpp; ADD-SERVER.md 5.4,
// decision 3): new, the same or changed; what both programs say of it; the run's record of changed keys.
// Throwaway keys, fingerprints as Windows' ssh-keygen -lf gives them.

#include "key_check.hpp"

#include "ssh.hpp"

#include <doctest/doctest.h>

#include <format>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

using namespace grab;
using key_check::Case;
using key_check::Row;

namespace {

struct Made {
    std::string_view line; // "type key", as known_hosts has it after the name
    std::string_view hash;
};
constexpr Made ed_a{.line = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIDkX3t+odDj2bCHLqEIz58w1Z/t/OL4ak5EAKnKhYIRe",
                .hash = "SHA256:ywO1vGcuyWrau4ru/uJwsZ9LRq+tgqE10Pd8d0IsAU4"};
constexpr Made ed_b{.line = "ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIIcfvRjeLDCODVUFjj961s567tBrFJqxX5X3c6gThli2",
                .hash = "SHA256:ZCom5G8qaBA9WJ9QsZNPs8koyWXQoXYylpHC8/DoVck"};
constexpr Made ec_a{.line = "ecdsa-sha2-nistp256 "
                        "AAAAE2VjZHNhLXNoYTItbmlzdHAyNTYAAAAIbmlzdHAyNTYAAABBBN2q43As2KKawWvdBDKSn6mx2To/IhXWdmP+JOUpMfUNQ9XEchlGXIIevv8XbNVHz7F3SCcMKH2tUnDZ5s/Lauc=",
                .hash = "SHA256:bpmUNVZpdE4KpxiJwHfHZxcBtKVnHcByLN8UJDbGuw0"};
// Not RSA keys: names of the type with bytes of their own, which is all a comparison looks at.
constexpr std::string_view rsa_a = "ssh-rsa AAAAB3NzaC1yc2EAAAABYQ==";
constexpr std::string_view rsa_b = "ssh-rsa AAAAB3NzaC1yc2EAAAABYg==";

std::string at(std::string_view line, std::string_view name = "[box.example]:23") { return std::format("{} {}", name, line); }

Case case_of(std::string_view known, const std::vector<std::string>& shown) {
    return key_check::compare("box.example", 23, known, shown).is;
}

} // namespace

TEST_CASE("key check: a scan beside the keys trusted at its address is new, the same or changed (ADD-SERVER.md 5.4)") {
    const std::string known = "# mine\n" + at(rsa_a, "[other.example]:23") + "\n" + at(ed_a.line) + "\n";
    // No key trusted there: another port's and another host's are not its own.
    CHECK(case_of("", {at(ed_a.line)}) == Case::fresh);
    CHECK(case_of(at(ed_a.line, "box.example") + "\n" + at(ed_a.line, "[other.example]:23") + "\n", {at(ed_a.line)}) == Case::fresh);
    // All match.
    CHECK(case_of(known, {at(ed_a.line)}) == Case::same);
    CHECK(case_of(known + at(ec_a.line) + "\n", {at(ec_a.line), at(ed_a.line)}) == Case::same);
    // A trusted type the scan didn't bring is no difference: the one that came is trusted.
    CHECK(case_of(known + at(ec_a.line) + "\n", {at(ed_a.line)}) == Case::same);
    // ed25519 matches and a new RSA appears: the same, and the new one is only told.
    const auto beside = key_check::compare("box.example", 23, known, std::vector{at(ed_a.line), at(rsa_a)});
    CHECK(beside.is == Case::same);
    REQUIRE(beside.beside.size() == 1);
    CHECK(beside.beside[0].type == "ssh-rsa");
    // One type differs and another matches.
    CHECK(case_of(known + at(rsa_a) + "\n", {at(ed_a.line), at(rsa_b)}) == Case::changed);
    CHECK(case_of(known + at(rsa_a) + "\n", {at(ed_b.line), at(rsa_a)}) == Case::changed);
    // The one type differs; only new types; a key that comes back as nothing.
    CHECK(case_of(known, {at(ed_b.line)}) == Case::changed);
    CHECK(case_of(known, {at(rsa_a), at(ec_a.line)}) == Case::changed);
    CHECK(case_of(known, {}) == Case::changed);
    CHECK(key_check::compare("box.example", 23, known, std::vector{at(rsa_a)}).beside.empty()); // told in the rows instead
    // Two keys of one type trusted, by hand: either is.
    CHECK(case_of(known + at(ed_b.line) + "\n", {at(ed_b.line)}) == Case::same);
    // As written by hand: several names, tabs, a comment, the padding left out; hashed by ssh-keygen -H.
    CHECK(case_of("x.example,[box.example]:23\tssh-rsa  AAAAB3NzaC1yc2EAAAABYQ  me@here\r\n", {at(rsa_a)}) == Case::same);
    CHECK(case_of(at(ed_a.line, "|1|/APANqNITmSxsxDpKuchQQ31Zns=|ha9DcTVlj0RNK5hQkLP9MAbzNFs="), {at(ed_b.line)}) == Case::changed);
    // Port 22 is the plain name.
    CHECK(key_check::compare("box.example", 22, at(ed_a.line, "box.example"), std::vector{at(ed_a.line, "box.example")}).is == Case::same);
    // Lines for another address are none of its keys.
    CHECK(case_of(known, {at(ed_a.line, "box.example")}) == Case::changed);
}

TEST_CASE("key check: a changed key's rows put the trusted and the shown key of a type under one another") {
    const std::string known = at(ed_a.line) + "\n" + at(rsa_a) + "\n";
    const auto rows = [&](const std::vector<std::string>& shown) {
        return key_check::rows(key_check::compare("box.example", 23, known, shown));
    };
    const std::string rsa_hash = key_check::pinned("box.example", 23, at(rsa_a)).at(0).fingerprint;
    CHECK(rsa_hash.starts_with("SHA256:"));
    CHECK(rows({at(ec_a.line), at(ed_b.line), at(rsa_a)}) ==
          std::vector<Row>{{.trusted = true, .type = "ED25519", .hash = std::string(ed_a.hash), .same = false},
                           {.trusted = false, .type = "ED25519", .hash = std::string(ed_b.hash), .same = false},
                           {.trusted = true, .type = "RSA", .hash = rsa_hash, .same = true},
                           {.trusted = false, .type = "RSA", .hash = rsa_hash, .same = true},
                           {.trusted = true, .type = "ECDSA", .hash = "", .same = false},
                           {.trusted = false, .type = "ECDSA", .hash = std::string(ec_a.hash), .same = false}});
    // What a hand wrote into known_hosts is shown, never raw and never as a match.
    const auto odd = key_check::rows(key_check::compare("box.example", 23, "[box.example]:23 ssh-\x1b[31m\u202Ex !!\n", std::vector{at(ed_b.line)}));
    REQUIRE(odd.size() == 4);
    CHECK_FALSE(odd[0].type.contains('\x1b'));
    CHECK_FALSE(odd[0].type.contains("\u202E"));
    CHECK(odd[0].hash == "a key grab can't read");
}

TEST_CASE("key check: the words for the key trusted already, and for one more kind of key beside it") {
    CHECK(key_check::same_text({"Box"}, "box.example", 23) == "Host key: the one already trusted for Box.");
    CHECK(key_check::same_text({"Box", "Box 2"}, "box.example", 23) == "Host key: the one already trusted for Box, Box 2.");
    CHECK(key_check::same_text({}, "box.example", 23) == "Host key: the one already trusted for box.example:23.");
    const std::string known = at(ed_a.line) + "\n" + at(ec_a.line) + "\n";
    const auto one = key_check::compare("box.example", 23, known, std::vector{at(ed_a.line)});
    CHECK(key_check::checked_text(one) == std::format("The host key is the one grab trusted (ED25519 {}).", ed_a.hash));
    CHECK(key_check::beside_text(one).empty());
    const auto two = key_check::compare("box.example", 23, known, std::vector{at(ed_a.line), at(ec_a.line)});
    CHECK(key_check::checked_text(two) ==
          std::format("The host keys are the ones grab trusted (ED25519 {}, ECDSA {}).", ed_a.hash, ec_a.hash));
    const auto more = key_check::compare("box.example", 23, at(ed_a.line), std::vector{at(ed_a.line), at(ec_a.line)});
    CHECK(key_check::checked_text(more) == std::format("The host key is the one grab trusted (ED25519 {}).", ed_a.hash));
    CHECK(key_check::beside_text(more) == std::format("It also shows another kind of key, which grab doesn't use or trust: ECDSA {}", ec_a.hash));
}

TEST_CASE("key check: a changed key stays on record until a trusted one is met there, or it is trusted, and each change is told once") {
    using Told = std::tuple<std::string, int, bool>;
    std::vector<Told> told;
    struct Off {
        ~Off() {
            key_check::on_change({});
            key_check::forget_changed("record.example", 23);
        }
    } const off;
    key_check::on_change([&told](const std::string& host, int port, bool changed) { told.emplace_back(host, port, changed); });
    const auto key = [](const Made& m) { return key_check::pinned("record.example", 23, at(m.line, "[record.example]:23")); };
    const std::string known = at(ed_a.line, "[record.example]:23");
    CHECK_FALSE(key_check::changed("record.example", 23, known));
    key_check::forget_changed("record.example", 23); // nothing there: nothing to tell
    CHECK(told.empty());
    key_check::note_changed("record.example", 23, key(ed_b));
    key_check::note_changed("record.example", 23, key(ed_b)); // every download that meets it
    CHECK(told == std::vector<Told>{{"record.example", 23, true}});
    CHECK(key_check::changed("record.example", 23, known));
    CHECK_FALSE(key_check::changed("record.example", 22, known));
    CHECK_FALSE(key_check::changed("RECORD.example", 23, known)); // names as written, as its pins are
    // Trusted by the command meanwhile: the file decides.
    CHECK_FALSE(key_check::changed("record.example", 23, at(ed_b.line, "[record.example]:23")));
    // Yet another key is told again.
    key_check::note_changed("record.example", 23, key(ec_a));
    CHECK(told.size() == 2);
    key_check::forget_changed("record.example", 23);
    CHECK_FALSE(key_check::changed("record.example", 23, known));
    CHECK(told.back() == Told{"record.example", 23, false});
    CHECK(told.size() == 3);
}
