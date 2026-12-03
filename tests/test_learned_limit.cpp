#include "conn_budget.hpp"
#include "gui_state.hpp"
#include "learned_limit.hpp"
#include "limit_mark.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

using namespace grab;

namespace {

constexpr std::int64_t t0 = 1'800'000'000;
budget::Under capped() { return budget::Under{.ceiling = 3, .route = "b544a372"}; }

// The entry, or one no check expects where there is none (a REQUIRE before says which).
budget::Learned or_none(const std::optional<budget::Learned>& l) {
    return l.value_or(budget::Learned{
        .limit = 0, .adopted = false, .under = {}, .since = -1, .full = -1, .probe_after = -1, .probe_every = -1});
}

// limits.json in a folder of its own.
struct Limits {
    std::filesystem::path dir;
    std::filesystem::path file;
    explicit Limits(const char* name) : dir(std::filesystem::temp_directory_path() / name), file(dir / "limits.json") {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    }
    ~Limits() {
        try {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        } catch (...) { // only std::bad_alloc, which a destructor must not throw
            std::fputs("grab_tests: a temp folder was left behind\n", stderr);
        }
    }
    Limits(const Limits&) = delete;
    Limits& operator=(const Limits&) = delete;

    [[nodiscard]] learned::Run::Setup setup(std::int64_t now, const budget::Under& under = capped()) const {
        return learned::Run::Setup{.file = file,
                                   .server = "Capped",
                                   .under = under,
                                   .written = true,
                                   .now = now,
                                   .may_try = true,
                                   .dry_run = false,
                                   .shared = {}};
    }
    [[nodiscard]] std::optional<budget::Learned> entry() const { return load_limit_entry(file, "Capped"); }
    void put(const budget::Learned& l) const {
        REQUIRE(change_limit_entry(file, "Capped", [&](const std::optional<budget::Learned>&) { return l; }));
    }
};

budget::Learned at(int limit, std::int64_t full, std::int64_t probe_after, std::int64_t probe_every = 0) {
    return budget::Learned{.limit = limit,
                           .adopted = false,
                           .under = capped(),
                           .since = t0 - 86'400,
                           .full = full,
                           .probe_after = probe_after,
                           .probe_every = probe_every};
}

} // namespace

TEST_CASE("tries at one more: only after a run that used the whole limit, at once for an old plain number (LIMITS.md 3.4, check 1)") {
    Limits limits("grab-test-tries-adopted");
    REQUIRE(util::write_file_atomic(limits.file, R"({"Capped":1})")); // as grab 0.28 left it
    // Run 1: the old number applies under max_connections 3 at once; no try yet (no full use known).
    {
        learned::Run run(limits.setup(t0));
        CHECK(run.budget() == 1);
        CHECK_FALSE(run.trying());
        REQUIRE(run.learned());
        // Tied to the ceiling and route of now at once, nothing else changed: due at the first full use.
        CHECK(limits.entry() == budget::Learned{.limit = 1,
                                                .adopted = false,
                                                .under = capped(),
                                                .since = 0,
                                                .full = 0,
                                                .probe_after = 0,
                                                .probe_every = 0});
        CHECK(run.start_text() == "up to 1 connection to Capped (learned earlier; max_connections 3)");
        CHECK(run.finish(budget::Probe::none, true, t0 + 10).empty());
        CHECK(run.take_errors().empty());
    }
    const auto after_one = limits.entry();
    REQUIRE(after_one);
    CHECK_FALSE(or_none(after_one).adopted); // its details written now
    CHECK(or_none(after_one).full == t0 + 10);
    CHECK(or_none(after_one).probe_after == 0);
    // Run 2: due at once, and run 1 used it fully: tries 2, the claim in the file first.
    learned::Run run(limits.setup(t0 + 20));
    CHECK(run.trying() == 1);
    CHECK(run.budget() == 2);
    CHECK(run.start_text() == "trying 2 connections to Capped (1 worked at once last time)");
    CHECK(or_none(limits.entry()).probe_after == t0 + 20 + 3600);
    CHECK(or_none(limits.entry()).full == 0);
    CHECK(or_none(limits.entry()).limit == 1); // the file keeps the number that worked
    // A second program meanwhile starts none.
    learned::Run other(limits.setup(t0 + 30));
    CHECK_FALSE(other.trying());
    CHECK(other.budget() == 1);
    // Turned away: back at 1, the wait an hour.
    run.refused(budget::Verdict{.lesson = budget::Lesson::try_failed,
                                .limit = 1,
                                .lowered = true,
                                .pause = {},
                                .one_at_a_time = false,
                                .lasting = false},
                t0 + 25);
    CHECK(run.finish(budget::Probe::failed, false, t0 + 40).empty());
    const auto failed = limits.entry();
    REQUIRE(failed);
    CHECK(or_none(failed).limit == 1);
    CHECK(or_none(failed).probe_every == 3600);
    CHECK(or_none(failed).probe_after == t0 + 25 + 3600);
}

TEST_CASE("tries at one more: none without full use, the next at once after one that worked, the entry gone at the ceiling") {
    Limits limits("grab-test-tries-worked");
    limits.put(at(1, 0, t0 - 1)); // due, but no run used it fully since
    {
        learned::Run run(limits.setup(t0));
        CHECK_FALSE(run.trying());
        CHECK(run.budget() == 1);
        // A run without full use (or with a refusal) saves nothing.
        CHECK(run.finish(budget::Probe::none, false, t0 + 5).empty());
    }
    CHECK(limits.entry() == at(1, 0, t0 - 1));
    limits.put(at(1, t0 - 10, t0 - 1));
    {
        learned::Run run(limits.setup(t0));
        REQUIRE(run.trying() == 1);
        // Two were open at once, and the run wanted more without a refusal: 2 saved, the next due.
        const auto said = run.finish(budget::Probe::worked, true, t0 + 30);
        CHECK(said == std::vector<std::string>{"Capped took 2 connections at once: using up to 2"});
    }
    auto two = limits.entry();
    REQUIRE(two);
    CHECK(or_none(two).limit == 2);
    CHECK(or_none(two).since == t0 + 30);
    CHECK(or_none(two).probe_after == t0 + 30);
    CHECK(or_none(two).probe_every == 0);
    CHECK(or_none(two).full == t0 + 30);
    // The next run tries 3, the ceiling: it worked, so nothing is left to learn and the entry goes.
    {
        learned::Run run(limits.setup(t0 + 60));
        REQUIRE(run.trying() == 2);
        CHECK(run.budget() == 3);
        (void)run.finish(budget::Probe::worked, true, t0 + 90);
    }
    CHECK_FALSE(limits.entry());
    learned::Run after(limits.setup(t0 + 100));
    CHECK(after.budget() == 3);
    CHECK_FALSE(after.learned());
    CHECK(after.start_text() == "up to 3 connections to Capped");
}

TEST_CASE("tries at one more: the wait doubles after each that failed; the claim is given back when one more was never open") {
    Limits limits("grab-test-tries-failed");
    limits.put(at(1, t0 - 10, t0 - 1, 3600));
    {
        learned::Run run(limits.setup(t0));
        REQUIRE(run.trying() == 1);
        (void)run.finish(budget::Probe::failed, false, t0 + 5); // the refusal's own save missed: the end saves it
    }
    CHECK(or_none(limits.entry()).probe_every == 7200);
    CHECK(or_none(limits.entry()).probe_after == t0 + 5 + 7200);
    // A small file: two never open at once. The claim goes back, untried; the next run tries again.
    limits.put(at(1, t0 - 10, t0 - 1, 7200));
    {
        learned::Run run(limits.setup(t0));
        REQUIRE(run.trying() == 1);
        CHECK(or_none(limits.entry()).probe_after == t0 + 7200);
        CHECK(run.finish(budget::Probe::trying, false, t0 + 5).empty());
    }
    CHECK(limits.entry() == at(1, t0 - 10, t0 - 1, 7200));
    learned::Run again(limits.setup(t0 + 10));
    CHECK(again.trying() == 1);
}

TEST_CASE("tries at one more: none while another grab is connected, none in a dry run; a changed ceiling or route drops the learned limit") {
    Limits limits("grab-test-tries-others");
    limits.put(at(1, t0 - 10, t0 - 1));
    {
        auto setup = limits.setup(t0);
        setup.may_try = false; // decision 5 (chunk 2's mark)
        learned::Run run(setup);
        CHECK_FALSE(run.trying());
        CHECK(run.budget() == 1);
    }
    {
        auto setup = limits.setup(t0);
        setup.dry_run = true;
        learned::Run run(setup);
        CHECK_FALSE(run.trying());
        (void)run.finish(budget::Probe::none, true, t0 + 5);
    }
    CHECK(limits.entry() == at(1, t0 - 10, t0 - 1));
    // max_connections 3 became 5: what was learned under 3 doesn't apply, and is dropped.
    {
        learned::Run run(limits.setup(t0, budget::Under{.ceiling = 5, .route = capped().route}));
        CHECK(run.budget() == 5);
        CHECK_FALSE(run.learned());
    }
    CHECK_FALSE(limits.entry());
    // Another route (a proxy written, a jump host): the same.
    limits.put(at(1, 0, t0 + 3600));
    {
        learned::Run run(limits.setup(t0, budget::Under{.ceiling = 3, .route = "8fe38440"}));
        CHECK(run.budget() == 3);
    }
    CHECK_FALSE(limits.entry());
}

TEST_CASE("a command's run saves a limit learned merged, and says it with its ceiling") {
    Limits limits("grab-test-run-learned");
    {
        learned::Run run(limits.setup(t0, budget::Under{.ceiling = 12, .route = capped().route}));
        CHECK(run.budget() == 12);
        run.refused(budget::Verdict{.lesson = budget::Lesson::candidate,
                                    .limit = 12,
                                    .lowered = false,
                                    .pause = {},
                                    .one_at_a_time = false,
                                    .lasting = false},
                    t0 + 1);
        CHECK_FALSE(limits.entry()); // a candidate isn't saved
        run.refused(budget::Verdict{.lesson = budget::Lesson::confirmed,
                                    .limit = 2,
                                    .lowered = true,
                                    .pause = {},
                                    .one_at_a_time = false,
                                    .lasting = false},
                    t0 + 2);
        // Full use with refusals isn't full use: the caller says false.
        (void)run.finish(budget::Probe::none, false, t0 + 3);
    }
    const auto two = limits.entry();
    REQUIRE(two);
    CHECK(or_none(two).limit == 2);
    CHECK(or_none(two).since == t0 + 2);
    CHECK(or_none(two).probe_after == t0 + 2 + 3600); // a cap just learned is tried an hour later
    learned::Run next(limits.setup(t0 + 10, budget::Under{.ceiling = 12, .route = capped().route}));
    CHECK(next.budget() == 2);
    CHECK_FALSE(next.trying());
    auto setup = limits.setup(t0 + 10, budget::Under{.ceiling = 12, .route = capped().route});
    setup.written = false;
    learned::Run automatic(setup);
    CHECK(automatic.start_text().starts_with("up to 2 connections to Capped (learned "));
    CHECK(automatic.start_text().ends_with("; automatic 12)"));
}

TEST_CASE("learned limits in words: grab server list, test and forget-limit (LIMITS.md 3.9, 3.10)") {
    const auto l = at(4, 0, 0);
    CHECK(learned::list_text(l).starts_with(", up to 4 connections (learned "));
    auto adopted = l;
    adopted.since = 0;
    CHECK(learned::list_text(adopted) == ", up to 4 connections (learned earlier)");
    auto one = adopted;
    one.limit = 1;
    CHECK(learned::list_text(one) == ", up to 1 connection (learned earlier)");
    auto box = adopted;
    box.under = budget::Under{.ceiling = 14, .route = "x"};
    CHECK(learned::test_text("Box", box, false) ==
          "Connections: up to 4, learned earlier from refusals (automatic 14). grab server forget-limit Box tries 14 again.");
    CHECK(learned::test_text("Box", adopted, true) ==
          "Connections: up to 4, learned earlier from refusals (max_connections 3). grab server forget-limit Box tries 3 "
          "again.");
    CHECK(learned::forgot_text("Box", 14, true) == "Forgot what grab learned about Box's connections: up to 14 again");
    CHECK(learned::forgot_text("Box", 14, false) == "grab had learned nothing about Box's connections: up to 14 already");
    CHECK(learned::under(std::nullopt, "u1.your-storagebox.de", "r") == budget::Under{.ceiling = 14, .route = "r"});
    CHECK(learned::under(3, "example.com", "r") == budget::Under{.ceiling = 3, .route = "r"});
}

namespace {

budget::Verdict verdict(budget::Lesson lesson, int limit, bool lowered) {
    return budget::Verdict{
        .lesson = lesson, .limit = limit, .lowered = lowered, .pause = {}, .one_at_a_time = false, .lasting = false};
}

} // namespace

TEST_CASE("an old plain number is tied to the ceiling of its first run: a ceiling written later drops it (decision 1, LIMITS.md 3.2)") {
    Limits limits("grab-test-run-adopt");
    REQUIRE(util::write_file_atomic(limits.file, R"({"Capped":1})"));
    {
        auto setup = limits.setup(t0);
        setup.dry_run = true; // -n writes nothing
        learned::Run run(setup);
        CHECK(run.budget() == 1);
    }
    CHECK(or_none(limits.entry()).adopted);
    {
        learned::Run run(limits.setup(t0)); // max_connections 3: 1 applies, now kept under 3
        CHECK(run.budget() == 1);
    }
    CHECK_FALSE(or_none(limits.entry()).adopted);
    CHECK(or_none(limits.entry()).under == capped());
    // The user writes max_connections = 5: the next run starts at 5 and drops it.
    learned::Run run(limits.setup(t0 + 10, budget::Under{.ceiling = 5, .route = capped().route}));
    CHECK(run.budget() == 5);
    CHECK_FALSE(run.learned());
    CHECK_FALSE(limits.entry());
}

TEST_CASE("a try turned away only by refusals that teach nothing keeps its claim: no try again at the next run (LIMITS.md 3.13)") {
    Limits limits("grab-test-run-gate");
    limits.put(at(1, t0 - 10, t0 - 1));
    {
        learned::Run run(limits.setup(t0));
        REQUIRE(run.trying() == 1);
        run.refused(verdict(budget::Lesson::gate, 2, false), t0 + 1);
        run.refused(verdict(budget::Lesson::crowd, 2, false), t0 + 2);
        CHECK(run.finish(budget::Probe::trying, false, t0 + 5).empty());
    }
    // The claim as written: the next try an hour on, after a new full use; no doubling.
    CHECK(limits.entry() == at(1, 0, t0 + 3600));
    learned::Run next(limits.setup(t0 + 10));
    CHECK_FALSE(next.trying());
    CHECK(next.budget() == 1);
}

TEST_CASE("a cap confirmed during a try is the try's verdict: the file keeps it, never one more (LIMITS.md 3.4)") {
    const budget::Under twelve{.ceiling = 12, .route = capped().route};
    auto four = at(4, t0 - 10, t0 - 1);
    four.under = twelve;
    SUBCASE("at the number it started from, after one more was open") {
        Limits limits("grab-test-run-confirm-from");
        limits.put(four);
        learned::Run run(limits.setup(t0, twelve));
        REQUIRE(run.trying() == 4);
        run.refused(verdict(budget::Lesson::confirmed, 4, true), t0 + 3);
        CHECK(run.finish(budget::Probe::worked, false, t0 + 5).empty()); // no "took 5"
        CHECK(or_none(limits.entry()).limit == 4);
        learned::Run next(limits.setup(t0 + 10, twelve));
        CHECK(next.budget() == 4);
        CHECK_FALSE(next.trying());
    }
    SUBCASE("below it") {
        Limits limits("grab-test-run-confirm-below");
        limits.put(four);
        learned::Run run(limits.setup(t0, twelve));
        REQUIRE(run.trying() == 4);
        run.refused(verdict(budget::Lesson::confirmed, 2, true), t0 + 3);
        CHECK(run.finish(budget::Probe::trying, false, t0 + 5).empty());
        CHECK(or_none(limits.entry()).limit == 2);
        CHECK(or_none(limits.entry()).since == t0 + 3);
    }
}

namespace {

// limits.json read-only for a while, writable again at the end, so the folder can go.
struct ReadOnly {
    explicit ReadOnly(std::filesystem::path f) : file(std::move(f)) {
        std::filesystem::permissions(file, std::filesystem::perms::owner_read);
    }
    ~ReadOnly() {
        std::error_code ec;
        std::filesystem::permissions(file, std::filesystem::perms::owner_all, ec);
    }
    ReadOnly(const ReadOnly&) = delete;
    ReadOnly& operator=(const ReadOnly&) = delete;
    std::filesystem::path file;
};

} // namespace

TEST_CASE("a try whose claim can't be written doesn't start: the run goes by the learned limit and says why") {
    Limits limits("grab-test-run-claim-unwritten");
    limits.put(at(1, t0 - 10, t0 - 1));
    const ReadOnly writable(limits.file);
    learned::Run run(limits.setup(t0));
    CHECK_FALSE(run.trying());
    CHECK(run.budget() == 1);
    CHECK(run.take_errors().size() == 1);
    CHECK(run.start_text() != "trying 2 connections to Capped (1 worked at once last time)");
}

TEST_CASE("a command's run while another grab is connected there: no try, a limit learned not saved, a try left unjudged (decision 5)") {
    Limits limits("grab-test-run-shared");
    limits.put(at(1, t0 - 10, t0 - 1)); // due, and used fully since
    bool other = true;
    auto setup = limits.setup(t0);
    setup.shared = [&other] { return other; };
    {
        learned::Run run(setup);
        CHECK_FALSE(run.trying());
        CHECK(run.budget() == 1);
    }
    CHECK(limits.entry() == at(1, t0 - 10, t0 - 1)); // nothing claimed
    // A cap learned beside it: the run goes by it (its pool did), nothing saved.
    {
        Limits fresh("grab-test-run-shared-learned");
        auto twelve = fresh.setup(t0, budget::Under{.ceiling = 12, .route = capped().route});
        twelve.shared = [&other] { return other; };
        learned::Run run(twelve);
        CHECK(run.refused(verdict(budget::Lesson::candidate, 12, false), t0 + 1)); // nothing to save: said as ever
        CHECK_FALSE(run.refused(verdict(budget::Lesson::confirmed, 2, true), t0 + 2));
        CHECK_FALSE(fresh.entry());
        other = false;
        CHECK(run.refused(verdict(budget::Lesson::confirmed, 2, true), t0 + 3));
        CHECK(or_none(fresh.entry()).limit == 2);
    }
    // A try started alone; another grab connected by its end: not judged, its claim as written.
    {
        learned::Run run(setup);
        REQUIRE(run.trying() == 1);
        other = true;
        CHECK(run.finish(budget::Probe::worked, false, t0 + 5).empty());
    }
    CHECK(or_none(limits.entry()).limit == 1);
    CHECK(or_none(limits.entry()).probe_after == t0 + 3600);
    // ...and one turned away then isn't saved either: no doubled wait.
    limits.put(at(1, t0 - 10, t0 - 1));
    other = false;
    {
        learned::Run run(setup);
        REQUIRE(run.trying() == 1);
        other = true;
        CHECK_FALSE(run.refused(verdict(budget::Lesson::try_failed, 1, true), t0 + 5));
        (void)run.finish(budget::Probe::failed, false, t0 + 6);
    }
    CHECK(or_none(limits.entry()).probe_every == 0);
    CHECK(learned::unsaved_text("Box", verdict(budget::Lesson::confirmed, 2, true)) ==
          "Box turned away a connection with 2 open while another grab is connected to it: using 2 for now, not "
          "remembered");
    CHECK(learned::unsaved_text("Box", verdict(budget::Lesson::try_failed, 4, true)) ==
          "Box still takes 4 connections for now (another grab is connected to it: not remembered)");
}

// ---- the window's limits (learned::Window, chunk 2) ------------------------------------------

namespace {

budget::Under automatic() { return budget::Under{.ceiling = 12, .route = capped().route}; }
constexpr const char* where = "main.invalid:22";

limit_mark::Place place(std::string address, std::string server) {
    return limit_mark::Place{.address = std::move(address), .server = std::move(server)};
}

budget::Learned learned_at(int limit, const budget::Under& under, std::int64_t probe_after = t0 + 3600) {
    return budget::Learned{.limit = limit,
                           .adopted = false,
                           .under = under,
                           .since = t0 - 86'400,
                           .full = 0,
                           .probe_after = probe_after,
                           .probe_every = 0};
}

constexpr learned::Window::Seen full_use{.full = true, .busy = true, .probe = budget::Probe::none};

// The window's looks, one a second for `seconds` at most, until one changes its connections.
std::optional<learned::Window::Retune> looks(learned::Window& w, int seconds, const learned::Window::Seen& seen,
                                             std::int64_t& now) {
    for (int i = 0; i < seconds; ++i) {
        if (auto r = w.tick("Capped", seen, std::chrono::seconds(1), ++now)) return r;
    }
    return std::nullopt;
}

} // namespace

TEST_CASE("the window: every use goes by the learned limit, one learned there saved merged; an older grab's number tied at its first use (LIMITS.md 3.2)") {
    Limits limits("grab-test-window-uses");
    learned::Window w(limits.file, nullptr);
    CHECK(w.budget("Capped", automatic(), where) == 12);
    w.lowered("Capped", 2, t0);
    CHECK(or_none(limits.entry()).limit == 2);
    CHECK(or_none(limits.entry()).under == automatic());
    const auto saved = w.take_saved();
    REQUIRE(saved);
    CHECK((saved && saved->has_value()));
    // The next uses (Browse, the next file, a preview) stay at 2, never back at the ceiling (3.1 (a)).
    for (int i = 0; i < 3; ++i) CHECK(w.budget("Capped", automatic(), where) == 2);
    // A command learned 1 meanwhile: the next use goes by it, and the window's 2 never goes over it.
    limits.put(learned_at(1, automatic()));
    CHECK(w.budget("Capped", automatic(), where) == 1);
    w.lowered("Capped", 2, t0 + 5);
    CHECK(or_none(limits.entry()).limit == 1);
    // A number grab 0.28 left: tied to the ceiling and route of now at its first use.
    REQUIRE(util::write_file_atomic(limits.file, R"({"Capped":3})"));
    CHECK(w.budget("Capped", automatic(), where) == 3);
    CHECK_FALSE(or_none(limits.entry()).adopted);
    CHECK(or_none(limits.entry()).under == automatic());
    // A server never used here has nothing to keep a limit with.
    w.lowered("Other", 2, t0);
    CHECK_FALSE(load_limit_entry(limits.file, "Other"));
    CHECK(w.servers() == std::vector<std::string>{"Capped"});
}

TEST_CASE("the window: a limit learned while another grab is connected there isn't saved, and holds until that one is gone (decision 5)") {
    Limits limits("grab-test-window-shared");
    const auto marks = std::make_shared<limit_mark::Marks>(limit_mark::file_for(limits.file));
    limit_mark::Marks command(limit_mark::file_for(limits.file));
    learned::Window w(limits.file, marks);
    CHECK(w.budget("Capped", automatic(), where) == 12);
    command.connected(place(where, "Capped"), true);
    w.lowered("Capped", 2, t0);
    CHECK_FALSE(limits.entry()); // the other's connections took the rest: not the server's limit
    for (int i = 0; i < 3; ++i) CHECK(w.budget("Capped", automatic(), where) == 2); // across uses
    auto shown = w.shown("Capped", automatic());
    CHECK(shown.connections == 2);
    CHECK(shown.live == 2);
    CHECK(shown.live_shared);
    CHECK_FALSE(shown.learned);
    // The other one gone: grab goes by its ceiling again, and the same refusal alone is saved.
    command.connected(place(where, "Capped"), false);
    CHECK(w.budget("Capped", automatic(), where) == 12);
    CHECK_FALSE(w.shown("Capped", automatic()).live);
    w.lowered("Capped", 2, t0 + 10);
    CHECK(or_none(limits.entry()).limit == 2);
    // The window's own goes with another ceiling (a number written meanwhile, by hand too).
    command.connected(place(where, "Capped"), true);
    w.lowered("Capped", 1, t0 + 20);
    CHECK(w.budget("Capped", automatic(), where) == 1);
    const budget::Under six{.ceiling = 6, .route = capped().route};
    CHECK(w.budget("Capped", six, where) == 6);
    command.connected(place(where, "Capped"), false);
}

TEST_CASE("the window: a limit it couldn't save holds for the session, and the failure is told once") {
    Limits limits("grab-test-window-unsaved");
    limits.put(learned_at(4, automatic()));
    learned::Window w(limits.file, nullptr);
    CHECK(w.budget("Capped", automatic(), where) == 4);
    {
        const ReadOnly unwritable(limits.file);
        w.lowered("Capped", 2, t0);
    }
    const auto saved = w.take_saved();
    REQUIRE(saved);
    CHECK((saved && !saved->has_value()));
    CHECK_FALSE(w.take_saved()); // told once
    CHECK(or_none(limits.entry()).limit == 4);
    for (int i = 0; i < 3; ++i) CHECK(w.budget("Capped", automatic(), where) == 2);
    const auto shown = w.shown("Capped", automatic());
    CHECK(shown.live == 2);
    CHECK_FALSE(shown.live_shared);
    CHECK(shown.connections == 2);
}

TEST_CASE("the window: a Save keeping the number and route keeps what was learned; another number or route drops it (decision 1)") {
    Limits limits("grab-test-window-saved");
    learned::Window w(limits.file, nullptr);
    limits.put(learned_at(2, automatic()));
    CHECK(w.budget("Capped", automatic(), where) == 2);
    w.saved("Capped", automatic(), automatic()); // an Edit saved as it was
    CHECK(or_none(limits.entry()).limit == 2);
    CHECK(w.budget("Capped", automatic(), where) == 2);
    const budget::Under six{.ceiling = 6, .route = capped().route};
    w.saved("Capped", automatic(), six); // max_connections = 6 written: grab tries 6
    CHECK_FALSE(limits.entry());
    CHECK(w.budget("Capped", six, where) == 6);
    limits.put(learned_at(2, six));
    const budget::Under proxied{.ceiling = 6, .route = "8fe38440"};
    w.saved("Capped", six, proxied); // through a proxy now
    CHECK_FALSE(limits.entry());
    // A number an older grab kept (not tied yet): an unchanged Save keeps it, to be tied at its
    // first use; a changed number or route drops it too.
    REQUIRE(util::write_file_atomic(limits.file, R"({"Capped":3})"));
    w.saved("Capped", six, six);
    CHECK(or_none(limits.entry()).adopted);
    w.saved("Capped", six, budget::Under{.ceiling = 3, .route = six.route}); // a number above it
    CHECK_FALSE(limits.entry());
    REQUIRE(util::write_file_atomic(limits.file, R"({"Capped":1})"));
    w.saved("Capped", six, proxied);
    CHECK_FALSE(limits.entry());
    // Added anew: one learned under its ceiling and route stays.
    limits.put(learned_at(2, six));
    w.saved("Capped", std::nullopt, six);
    CHECK(or_none(limits.entry()).limit == 2);
}

TEST_CASE("the window: Forget drops the learned limit and the window's own; grab goes by the ceiling at once") {
    Limits limits("grab-test-window-forget");
    const auto marks = std::make_shared<limit_mark::Marks>(limit_mark::file_for(limits.file));
    limit_mark::Marks command(limit_mark::file_for(limits.file));
    limits.put(learned_at(4, automatic()));
    learned::Window w(limits.file, marks);
    CHECK(w.budget("Capped", automatic(), where) == 4);
    command.connected(place(where, "Capped"), true);
    w.lowered("Capped", 2, t0);
    CHECK(w.budget("Capped", automatic(), where) == 2);
    const auto had = w.forget("Capped");
    REQUIRE(had);
    CHECK(had.value());
    CHECK_FALSE(limits.entry());
    CHECK(w.budget("Capped", automatic(), where) == 12);
    const auto again = w.forget("Capped");
    REQUIRE(again);
    CHECK_FALSE(again.value());
    command.connected(place(where, "Capped"), false);
}

TEST_CASE("the window: a try at one more after 10 minutes of full use, the next a minute after one that worked; one turned away waits an hour (LIMITS.md 3.4)") {
    Limits limits("grab-test-window-tries");
    limits.put(learned_at(2, automatic(), t0 - 1)); // due
    learned::Window w(limits.file, nullptr);
    REQUIRE(w.budget("Capped", automatic(), where) == 2);
    std::int64_t now = t0;
    // Full use turned away meanwhile counts from nothing again.
    CHECK_FALSE(looks(w, 300, full_use, now));
    w.refused("Capped", verdict(budget::Lesson::crowd, 2, false), now);
    CHECK_FALSE(looks(w, 599, full_use, now));
    auto r = looks(w, 1, full_use, now);
    REQUIRE(r);
    CHECK(r == learned::Window::Retune{.budget = 3, .probe = 2});
    CHECK(w.budget("Capped", automatic(), where) == 3); // its uses go by one more meanwhile
    CHECK(w.shown("Capped", automatic()).trying == 2);
    CHECK(w.shown("Capped", automatic()).connections == 3);
    // Claimed in the file: the number that worked stays, the claim pushes the next try a wait on.
    CHECK(or_none(limits.entry()).limit == 2);
    CHECK(or_none(limits.entry()).probe_after == now + 3600);
    // Three were open at once: saved, and the next try a minute of full use later.
    CHECK_FALSE(w.tick("Capped", {.full = true, .busy = true, .probe = budget::Probe::worked}, std::chrono::seconds(1),
                       ++now));
    CHECK(or_none(limits.entry()).limit == 3);
    CHECK(or_none(limits.entry()).since == now);
    CHECK(w.budget("Capped", automatic(), where) == 3);
    CHECK_FALSE(looks(w, 59, full_use, now));
    r = looks(w, 1, full_use, now);
    REQUIRE(r);
    CHECK(r == learned::Window::Retune{.budget = 4, .probe = 3});
    // Turned away alone with three open: back at 3, the next try an hour away.
    w.refused("Capped", verdict(budget::Lesson::try_failed, 3, true), ++now);
    CHECK(or_none(limits.entry()).limit == 3);
    CHECK(or_none(limits.entry()).probe_every == 3600);
    CHECK(w.budget("Capped", automatic(), where) == 3);
    CHECK_FALSE(looks(w, 700, full_use, now));
    // A cap confirmed during a try is its verdict: no "took one more" after it.
    limits.put(learned_at(3, automatic(), now));
    CHECK(w.budget("Capped", automatic(), where) == 3);
    r = looks(w, 600, full_use, now);
    REQUIRE(r);
    w.refused("Capped", verdict(budget::Lesson::confirmed, 2, true), ++now);
    w.lowered("Capped", 2, now);
    CHECK_FALSE(w.tick("Capped", {.full = true, .busy = true, .probe = budget::Probe::worked}, std::chrono::seconds(1),
                       ++now));
    CHECK(or_none(limits.entry()).limit == 2);
    CHECK(w.budget("Capped", automatic(), where) == 2);
}

TEST_CASE("the window: a try it ended untold (another ceiling written meanwhile) ends on the pool too") {
    Limits limits("grab-test-window-untold");
    limits.put(learned_at(2, automatic(), t0 - 1));
    learned::Window w(limits.file, nullptr);
    REQUIRE(w.budget("Capped", automatic(), where) == 2);
    std::int64_t now = t0;
    auto r = looks(w, 600, full_use, now);
    REQUIRE(r);
    CHECK((r && r->probe == 2));
    const budget::Under six{.ceiling = 6, .route = capped().route};
    CHECK(w.budget("Capped", six, where) == 6);
    r = w.tick("Capped", {.full = true, .busy = true, .probe = budget::Probe::trying}, std::chrono::seconds(1), ++now);
    REQUIRE(r);
    CHECK(r == learned::Window::Retune{.budget = 0, .probe = std::nullopt}); // the seats and the pool's limit as they are
    CHECK_FALSE(w.tick("Capped", {.full = false, .busy = true, .probe = budget::Probe::none}, std::chrono::seconds(1), ++now));
}

TEST_CASE("the window: a try never used gives its claim back; none starts or is judged while another grab is connected there") {
    Limits limits("grab-test-window-unused");
    limits.put(learned_at(2, automatic(), t0 - 1));
    const auto marks = std::make_shared<limit_mark::Marks>(limit_mark::file_for(limits.file));
    limit_mark::Marks command(limit_mark::file_for(limits.file));
    learned::Window w(limits.file, marks);
    REQUIRE(w.budget("Capped", automatic(), where) == 2);
    std::int64_t now = t0;
    command.connected(place(where, "Capped"), true);
    CHECK_FALSE(looks(w, 600, full_use, now)); // full use beside another grab: no try, and it counts for nothing
    CHECK(limits.entry() == learned_at(2, automatic(), t0 - 1));
    command.connected(place(where, "Capped"), false);
    CHECK_FALSE(looks(w, 599, full_use, now));
    auto r = looks(w, 1, full_use, now);
    REQUIRE(r);
    CHECK((r && r->budget == 3));
    // Nothing wanted more before three were open (a small file): back at 2, the claim given back.
    r = w.tick("Capped", {.full = false, .busy = false, .probe = budget::Probe::trying}, std::chrono::seconds(1), ++now);
    REQUIRE(r);
    CHECK(r == learned::Window::Retune{.budget = 2, .probe = std::nullopt});
    CHECK(limits.entry() == learned_at(2, automatic(), t0 - 1));
    CHECK(w.budget("Capped", automatic(), where) == 2);
    // Again; three open at once, but another grab connected meanwhile: not judged, back at 2, the
    // claim as written.
    r = looks(w, 600, full_use, now);
    REQUIRE(r);
    const auto claimed = limits.entry();
    command.connected(place(where, "Capped"), true);
    r = w.tick("Capped", {.full = true, .busy = true, .probe = budget::Probe::worked}, std::chrono::seconds(1), ++now);
    REQUIRE(r);
    CHECK((r && r->budget == 2));
    CHECK(limits.entry() == claimed);
    CHECK(w.budget("Capped", automatic(), where) == 2);
    command.connected(place(where, "Capped"), false);
}
