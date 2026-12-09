#include "journal.hpp"
#include "random.hpp"
#include "storage.hpp"

#include <doctest/doctest.h>

#include <filesystem>
#include <optional>
#include <string>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace {

namespace fs = std::filesystem;

constexpr const char* kGameId = "0193f19c-4a2b-7e10-8c3d-5f6a7b8c9d0e";

class TemporaryFolder {
  public:
    TemporaryFolder()
        : path_(fs::temp_directory_path() / ("rca-journal-" + rca::random_uuid_v4().value())) {}
    TemporaryFolder(const TemporaryFolder&) = delete;
    TemporaryFolder& operator=(const TemporaryFolder&) = delete;
    ~TemporaryFolder() {
        std::error_code error;
        fs::remove_all(path_, error);
    }
    [[nodiscard]] std::string string() const {
        return path_.u8string();
    }

  private:
    fs::path path_;
};

rca::journal::Contents sample_contents() {
    rca::journal::Contents contents;
    contents.clock_offset = -42;

    rca::journal::AcceptedSession accepted;
    accepted.session_id = "0193f1a2-7c4e-7b3d-9a51-2e8f6c0d4b17";
    accepted.token = "rca_pt_token";
    accepted.game_version = "1.09.3";
    accepted.build_hash = std::string(64, 'b');
    accepted.state.toggles = {{"infinite_health", false}, {"uncapped_fps", true}};
    accepted.state.mods = {{"hd-textures", "2.1.0"}};
    accepted.started_at = 1795000000;
    accepted.items.push_back({false, {"BOSS_ONE", "2026-11-29T18:04:05Z"}, {}});
    rca::journal::Outgoing update;
    update.is_update = true;
    update.state.toggles = {{"infinite_health", true}};
    accepted.items.push_back(update);
    contents.accepted.push_back(accepted);

    rca::journal::OfflineSession offline;
    offline.session_id = "0193f2b7-1d3e-7a4c-8b6f-0e9d2c1a5b48";
    offline.token = "rca_pt_token";
    offline.game_version = "1.09.3";
    offline.build_hash = std::string(64, 'c');
    offline.started_at = 1795000100;
    offline.ended_at = 0;
    offline.unlocks.push_back({"BOSS_TWO", "2026-11-29T18:10:00Z"});
    contents.offline.push_back(offline);
    return contents;
}

} // namespace

TEST_CASE("the unlock queue reads back exactly what was written") {
    const rca::journal::Contents contents = sample_contents();
    const std::string text = rca::journal::write(contents);
    CHECK(text.rfind("RCAQ 1\n", 0) == 0);
    const std::optional<rca::journal::Contents> read = rca::journal::read(text);
    REQUIRE(read.has_value());
    CHECK(rca::journal::write(*read) == text);
    CHECK(read->clock_offset == -42);
    REQUIRE(read->accepted.size() == 1);
    CHECK(read->accepted[0].items.size() == 2);
    CHECK(read->accepted[0].items[1].is_update);
    CHECK(read->accepted[0].state.toggles.size() == 2);
    REQUIRE(read->offline.size() == 1);
    CHECK(read->offline[0].ended_at == 0);
    CHECK(read->offline[0].unlocks[0].api_key_name == "BOSS_TWO");
}

TEST_CASE("a damaged or unknown unlock queue is refused") {
    const std::string text = rca::journal::write(sample_contents());
    CHECK_FALSE(rca::journal::read("").has_value());
    CHECK_FALSE(rca::journal::read("RCAQ 2" + text.substr(6)).has_value()); // Unknown version.
    CHECK_FALSE(rca::journal::read(text.substr(0, text.size() / 2)).has_value()); // Cut short.

    std::string flipped = text;
    flipped[text.find("BOSS_ONE")] = 'X'; // The checksum no longer matches.
    CHECK_FALSE(rca::journal::read(flipped).has_value());
}

TEST_CASE("an unlock queue with a valid checksum but wrong fields is refused") {
    // Without the checksum line the file is refused before its fields are read.
    CHECK_FALSE(rca::journal::read("RCAQ 1\n{\"clockOffset\":0,\"accepted\":[],\"offline\":[]}\n")
                    .has_value());

    rca::journal::Contents bad = sample_contents();
    bad.offline[0].unlocks[0].earned_at = "yesterday";
    CHECK_FALSE(rca::journal::read(rca::journal::write(bad)).has_value());
    bad = sample_contents();
    bad.accepted[0].token.clear();
    CHECK_FALSE(rca::journal::read(rca::journal::write(bad)).has_value());
    bad = sample_contents();
    bad.offline[0].session_id.clear();
    CHECK_FALSE(rca::journal::read(rca::journal::write(bad)).has_value());
}

TEST_CASE("files are replaced whole and the lock is exclusive") {
    TemporaryFolder folder;
    REQUIRE(rca::storage::write_file_atomically(folder.string(), kGameId, "file", "first"));
    REQUIRE(rca::storage::write_file_atomically(folder.string(), kGameId, "file", "second"));
    CHECK(rca::storage::read_file(folder.string(), kGameId, "file") == std::string("second"));
    CHECK_FALSE(fs::exists(fs::u8path(folder.string()) / kGameId / "file.tmp"));
    CHECK_FALSE(rca::storage::read_file(folder.string(), kGameId, "missing").has_value());

    REQUIRE(rca::storage::rename_file(folder.string(), kGameId, "file", "moved"));
    CHECK(rca::storage::read_file(folder.string(), kGameId, "moved") == std::string("second"));
    rca::storage::remove_file(folder.string(), kGameId, "moved");
    CHECK_FALSE(rca::storage::read_file(folder.string(), kGameId, "moved").has_value());

    std::optional<rca::storage::FileLock> first =
        rca::storage::FileLock::acquire(folder.string(), kGameId, "lock");
    REQUIRE(first.has_value());
    CHECK_FALSE(rca::storage::FileLock::acquire(folder.string(), kGameId, "lock").has_value());
    first.reset();
    CHECK(rca::storage::FileLock::acquire(folder.string(), kGameId, "lock").has_value());
}

#ifndef _WIN32
TEST_CASE("a writer killed in the middle of a write leaves the last complete unlock queue") {
    TemporaryFolder folder;
    const std::string first = rca::journal::write(sample_contents());
    REQUIRE(rca::storage::write_file_atomically(folder.string(), kGameId, "unlock_queue", first));

    for (int round = 0; round < 20; ++round) {
        CAPTURE(round);
        const pid_t child = fork();
        REQUIRE(child >= 0);
        if (child == 0) {
            // Rewrite the file as fast as possible, with growing contents, until killed.
            rca::journal::Contents contents = sample_contents();
            for (int i = 0;; ++i) {
                contents.offline[0].unlocks.push_back(
                    {"BOSS_" + std::to_string(i), "2026-11-29T18:10:00Z"});
                rca::storage::write_file_atomically(folder.string(), kGameId, "unlock_queue",
                                                    rca::journal::write(contents));
            }
        }
        usleep(static_cast<useconds_t>(2000 + (round * 500)));
        kill(child, SIGKILL);
        int status = 0;
        waitpid(child, &status, 0);

        const std::optional<std::string> text =
            rca::storage::read_file(folder.string(), kGameId, "unlock_queue");
        REQUIRE(text.has_value());
        CHECK(rca::journal::read(*text).has_value());
    }
}
#endif
