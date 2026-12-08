// The host's setup procedure against the board's own logic, with no USB in between. MIT License.
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

#include "ds5e/setup_client.hpp"
#include "test.hpp"

using namespace ds5e;

namespace {

void set_ip(uint8_t out[4], uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    out[0] = a;
    out[1] = b;
    out[2] = c;
    out[3] = d;
}

BoardSetup valid_setup()
{
    BoardSetup s;
    s.config.auth_mode = DS5E_AUTH_HMAC_SHA256;
    s.config.port = 9555;
    set_ip(s.config.address, 192, 168, 1, 50);
    set_ip(s.config.netmask, 255, 255, 255, 0);
    std::memcpy(s.config.label, "living room", 11);
    for (size_t i = 0; i < sizeof s.key; ++i) s.key[i] = static_cast<uint8_t>(0xA0 + i);
    s.has_key = true;
    return s;
}

SetupBoard::Identity identity()
{
    SetupBoard::Identity id;
    id.board_id = 0x0123456789ABCDEFull;
    id.firmware_version = 0x000100;
    return id;
}

// A board in setup mode behind feature reports: its SetupBoard, and a main loop that finishes a
// flash write after a few INFO reads, the way the firmware does it between USB requests.
class FakeBoard : public FeatureReports {
public:
    explicit FakeBoard(const BoardSetup& stored = BoardSetup(), uint32_t saves = 0)
        : board(identity(), stored, saves)
    {
    }

    bool set_feature(const uint8_t* report, size_t length) override
    {
        return board.set_report(report[0], report, length);
    }

    size_t get_feature(uint8_t* report, size_t length) override
    {
        loop();
        return board.get_report(report[0], report, length);
    }

    SetupBoard board;
    int        polls_per_write = 3;
    bool       flash_ok = true;
    int        writes = 0;
    BoardSetup flash;  // what the last good write stored

private:
    void loop()
    {
        if (board.action() != SetupBoard::Action::Write || ++polls_ < polls_per_write) return;
        polls_ = 0;
        ++writes;
        uint32_t saves = 0;
        if (flash_ok) CHECK(SetupRecord::decode(board.record(), SetupRecord::kSize, flash, saves));
        board.write_done(flash_ok);
    }

    int polls_ = 0;
};

// The SetupError apply() throws, or "" if it does not.
std::string apply_error(SetupClient& client, const BoardSetup& setup)
{
    try {
        client.apply(setup);
    } catch (const SetupError& e) {
        return e.what();
    }
    return {};
}

bool applies(SetupClient& client, const BoardSetup& setup)
{
    const std::string error = apply_error(client, setup);
    if (!error.empty()) std::printf("  apply: %s\n", error.c_str());
    return error.empty();
}

}  // namespace

TEST(setup_client_applies_a_setup)
{
    FakeBoard fake(BoardSetup(), 2);
    SetupClient client(fake);
    const BoardSetup s = valid_setup();
    CHECK(applies(client, s));
    CHECK_EQ(fake.writes, 1);
    CHECK(same_setup(fake.board.stored(), s));
    CHECK(same_setup(fake.flash, s));
    const ds5e_setup_info info = client.info();
    CHECK_EQ(info.flags, DS5E_SETUP_FLAG_SET_UP);
    CHECK_EQ(info.saves, 3u);

    // Development mode: no key, and the key id says so.
    BoardSetup dev = valid_setup();
    dev.config.auth_mode = DS5E_AUTH_NONE;
    dev.has_key = false;
    CHECK(applies(client, dev));
    CHECK(!fake.board.stored().has_key);
}

TEST(setup_client_checks_before_it_writes)
{
    FakeBoard fake;
    SetupClient client(fake);
    BoardSetup s = valid_setup();
    set_ip(s.config.gateway, 10, 0, 0, 1);
    const std::string error = apply_error(client, s);
    CHECK(error.find("bad gateway") != std::string::npos);
    CHECK(!fake.board.pending().set_up());  // nothing was written
    CHECK_EQ(fake.writes, 0);
}

TEST(setup_client_reports_what_the_board_refuses)
{
    FakeBoard fake;
    fake.flash_ok = false;
    SetupClient client(fake);
    const std::string error = apply_error(client, valid_setup());
    CHECK(error.find("writing flash failed") != std::string::npos);
    CHECK(!fake.board.stored().set_up());

    // A board that never finishes its write.
    FakeBoard stuck;
    stuck.polls_per_write = 1000000;
    SetupClient slow(stuck);
    slow.write_config(valid_setup().config);
    slow.write_key(valid_setup().key);
    bool threw = false;
    try {
        slow.save(std::chrono::milliseconds(50));
    } catch (const SetupError& e) {
        threw = std::string(e.what()).find("busy") != std::string::npos;
    }
    CHECK(threw);
}

TEST(setup_client_erases_and_discards)
{
    FakeBoard fake(valid_setup(), 4);
    SetupClient client(fake);
    CHECK(client.info().flags & DS5E_SETUP_FLAG_SET_UP);
    BoardSetup changed = valid_setup();
    changed.config.port = 9600;
    client.write_config(changed.config);
    CHECK(client.info().flags & DS5E_SETUP_FLAG_UNSAVED);
    client.discard();
    CHECK_EQ(client.config().port, 9555u);

    CHECK_EQ(client.erase(), DS5E_SETUP_OK);
    const ds5e_setup_info info = client.info();
    CHECK_EQ(info.flags, 0u);
    CHECK_EQ(info.saves, 5u);
    CHECK(!fake.flash.set_up());
}

TEST(setup_client_rejects_other_devices)
{
    // Anything that answers INFO without the magic is not a board in setup mode.
    class Other : public FeatureReports {
    public:
        bool set_feature(const uint8_t*, size_t) override { return true; }
        size_t get_feature(uint8_t* report, size_t length) override
        {
            std::memset(report + 1, 0x55, length - 1);
            return length;
        }
    } other;
    SetupClient client(other);
    bool threw = false;
    try {
        client.info();
    } catch (const SetupError&) {
        threw = true;
    }
    CHECK(threw);
    for (uint8_t r = 0; r < 9; ++r) CHECK(setup_result_name(r) != nullptr);
}
