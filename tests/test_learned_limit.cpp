#include "conn_budget.hpp"
#include "gui_state.hpp"
#include "learned_limit.hpp"
#include "util.hpp"

#include <doctest/doctest.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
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
                                   .dry_run = false};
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

TEST_CASE("a try whose claim can't be written doesn't start: the run goes by the learned limit and says why") {
    Limits limits("grab-test-run-claim-unwritten");
    limits.put(at(1, t0 - 10, t0 - 1));
    std::filesystem::permissions(limits.file, std::filesystem::perms::owner_read);
    // Writable again at the end, so the folder can go.
    struct Writable {
        explicit Writable(std::filesystem::path f) : file(std::move(f)) {}
        ~Writable() {
            std::error_code ec;
            std::filesystem::permissions(file, std::filesystem::perms::owner_all, ec);
        }
        Writable(const Writable&) = delete;
        Writable& operator=(const Writable&) = delete;
        std::filesystem::path file;
    } writable(limits.file);
    learned::Run run(limits.setup(t0));
    CHECK_FALSE(run.trying());
    CHECK(run.budget() == 1);
    CHECK(run.take_errors().size() == 1);
    CHECK(run.start_text() != "trying 2 connections to Capped (1 worked at once last time)");
}
