// USB setup mode (docs/setup-protocol.md): checks, key id, flash record and the board's side.
// MIT License.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "ds5e/setup.hpp"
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

// HMAC mode, port 9555, 192.168.1.50/24 via 192.168.1.1, "living room", key 00 .. 1f.
BoardSetup valid_setup()
{
    BoardSetup s;
    s.config.auth_mode = DS5E_AUTH_HMAC_SHA256;
    s.config.port = 9555;
    set_ip(s.config.address, 192, 168, 1, 50);
    set_ip(s.config.netmask, 255, 255, 255, 0);
    set_ip(s.config.gateway, 192, 168, 1, 1);
    std::memcpy(s.config.label, "living room", 11);
    for (size_t i = 0; i < sizeof s.key; ++i) s.key[i] = static_cast<uint8_t>(i);
    s.has_key = true;
    return s;
}

template <typename Change>
uint8_t check_with(Change change)
{
    BoardSetup s = valid_setup();
    change(s);
    return check_setup(s);
}

SetupBoard::Identity identity()
{
    SetupBoard::Identity id;
    id.board_id = 0x0123456789ABCDEFull;
    id.firmware_version = 0x00010203;
    const uint8_t mac[6] = {0x04, 0xE9, 0xE5, 0x01, 0x02, 0x03};
    std::memcpy(id.mac, mac, sizeof mac);
    return id;
}

ds5e_setup_info read_info(const SetupBoard& board)
{
    uint8_t buf[64];
    const size_t n = board.get_report(DS5E_SETUP_REPORT_INFO, buf, sizeof buf);
    CHECK_EQ(n, 1 + sizeof(ds5e_setup_info));
    CHECK_EQ(buf[0], DS5E_SETUP_REPORT_INFO);
    ds5e_setup_info info;
    std::memcpy(&info, buf + 1, sizeof info);
    return info;
}

ds5e_setup_config read_config(const SetupBoard& board)
{
    uint8_t buf[64];
    CHECK_EQ(board.get_report(DS5E_SETUP_REPORT_CONFIG, buf, sizeof buf), 1 + sizeof(ds5e_setup_config));
    ds5e_setup_config config;
    std::memcpy(&config, buf + 1, sizeof config);
    return config;
}

bool write(SetupBoard& board, uint8_t id, const void* body, size_t size)
{
    uint8_t buf[64];
    buf[0] = id;
    std::memcpy(buf + 1, body, size);
    return board.set_report(id, buf, size + 1);
}

bool command(SetupBoard& board, uint8_t c)
{
    ds5e_setup_command cmd{};
    cmd.command = c;
    return write(board, DS5E_SETUP_REPORT_COMMAND, &cmd, sizeof cmd);
}

const uint8_t kZeros[64] = {};

}  // namespace

TEST(setup_config_layout_matches_the_vector)
{
    // vectors.py: setup_config, the SET_REPORT data stage for valid_setup()'s config.
    static const uint8_t kExpected[] = {
        0x02, 0x01, 0x00, 0x53, 0x25, 0xc0, 0xa8, 0x01, 0x32, 0xff, 0xff, 0xff, 0x00, 0xc0, 0xa8, 0x01,
        0x01, 0x6c, 0x69, 0x76, 0x69, 0x6e, 0x67, 0x20, 0x72, 0x6f, 0x6f, 0x6d, 0x00, 0x00, 0x00, 0x00,
        0x00,
    };
    const BoardSetup s = valid_setup();
    uint8_t report[1 + sizeof(ds5e_setup_config)];
    report[0] = DS5E_SETUP_REPORT_CONFIG;
    std::memcpy(report + 1, &s.config, sizeof s.config);
    static_assert(sizeof report == sizeof kExpected, "CONFIG's data stage is 33 bytes");
    CHECK_BYTES(report, kExpected, sizeof kExpected);

    // The board takes it as it is and returns it.
    SetupBoard board(identity(), BoardSetup(), 0);
    CHECK(board.set_report(DS5E_SETUP_REPORT_CONFIG, kExpected, sizeof kExpected));
    uint8_t back[64];
    CHECK_EQ(board.get_report(DS5E_SETUP_REPORT_CONFIG, back, sizeof back), sizeof kExpected);
    CHECK_BYTES(back, kExpected, sizeof kExpected);
}

TEST(setup_key_id_matches_the_vector)
{
    // vectors.py: setup_key_id, for the key 00 .. 1f.
    static const uint8_t kExpected[] = {
        0xfb, 0xd7, 0xe3, 0x28, 0xb2, 0x07, 0x99, 0xdc,
    };
    uint8_t id[DS5E_SETUP_KEY_ID_SIZE];
    setup_key_id(valid_setup().key, id);
    CHECK_BYTES(id, kExpected, sizeof kExpected);
}

TEST(setup_checks_follow_the_spec)
{
    CHECK_EQ(check_setup(valid_setup()), DS5E_SETUP_OK);
    CHECK_EQ(check_with([](BoardSetup& s) { s.config.reserved = 1; }), DS5E_SETUP_BAD_REQUEST);

    // Authentication.
    CHECK_EQ(check_with([](BoardSetup& s) { s.config.auth_mode = 2; }), DS5E_SETUP_BAD_AUTH_MODE);
    CHECK_EQ(check_with([](BoardSetup& s) { s.has_key = false; }), DS5E_SETUP_NO_KEY);
    CHECK_EQ(check_with([](BoardSetup& s) {
                 s.has_key = false;
                 s.config.auth_mode = DS5E_AUTH_NONE;
             }),
             DS5E_SETUP_OK);

    // Netmask: contiguous, /8 .. /30.
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.netmask, 255, 255, 0, 255); }), DS5E_SETUP_BAD_NETMASK);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.netmask, 254, 0, 0, 0); }), DS5E_SETUP_BAD_NETMASK);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.netmask, 255, 255, 255, 254); }), DS5E_SETUP_BAD_NETMASK);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.netmask, 0, 0, 0, 0); }), DS5E_SETUP_BAD_NETMASK);
    CHECK_EQ(check_with([](BoardSetup& s) {
                 set_ip(s.config.netmask, 255, 0, 0, 0);
                 set_ip(s.config.address, 10, 1, 2, 3);
                 set_ip(s.config.gateway, 10, 0, 0, 1);
             }),
             DS5E_SETUP_OK);
    CHECK_EQ(check_with([](BoardSetup& s) {
                 set_ip(s.config.netmask, 255, 255, 255, 252);  // 192.168.1.48/30: .49 and .50
                 set_ip(s.config.gateway, 192, 168, 1, 49);
             }),
             DS5E_SETUP_OK);

    // Address.
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.address, 0, 0, 0, 0); }), DS5E_SETUP_BAD_ADDRESS);
    CHECK_EQ(check_with([](BoardSetup& s) {
                 set_ip(s.config.netmask, 255, 0, 0, 0);
                 set_ip(s.config.address, 127, 0, 0, 5);
                 set_ip(s.config.gateway, 0, 0, 0, 0);
             }),
             DS5E_SETUP_BAD_ADDRESS);
    CHECK_EQ(check_with([](BoardSetup& s) {
                 set_ip(s.config.address, 224, 0, 0, 1);
                 set_ip(s.config.gateway, 0, 0, 0, 0);
             }),
             DS5E_SETUP_BAD_ADDRESS);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.address, 255, 255, 255, 254); }), DS5E_SETUP_BAD_ADDRESS);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.address, 192, 168, 1, 0); }), DS5E_SETUP_BAD_ADDRESS);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.address, 192, 168, 1, 255); }), DS5E_SETUP_BAD_ADDRESS);
    CHECK_EQ(check_with([](BoardSetup& s) {
                 set_ip(s.config.netmask, 255, 255, 0, 0);
                 set_ip(s.config.address, 169, 254, 10, 20);
                 set_ip(s.config.gateway, 0, 0, 0, 0);
             }),
             DS5E_SETUP_OK);

    // Gateway: none, or a host address in the subnet other than the board's.
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.gateway, 0, 0, 0, 0); }), DS5E_SETUP_OK);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.gateway, 192, 168, 2, 1); }), DS5E_SETUP_BAD_GATEWAY);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.gateway, 192, 168, 1, 50); }), DS5E_SETUP_BAD_GATEWAY);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.gateway, 192, 168, 1, 0); }), DS5E_SETUP_BAD_GATEWAY);
    CHECK_EQ(check_with([](BoardSetup& s) { set_ip(s.config.gateway, 192, 168, 1, 255); }), DS5E_SETUP_BAD_GATEWAY);
}

TEST(setup_record_round_trip_and_damage)
{
    const BoardSetup s = valid_setup();
    uint8_t record[SetupRecord::kSize];
    SetupRecord::encode(s, 7, record);
    BoardSetup back;
    uint32_t saves = 0;
    CHECK(SetupRecord::decode(record, sizeof record, back, saves));
    CHECK(same_setup(back, s));
    CHECK_EQ(saves, 7u);

    // Any flipped bit, a short read, erased flash: no record.
    for (size_t i = 0; i < sizeof record; ++i) {
        uint8_t damaged[SetupRecord::kSize];
        std::memcpy(damaged, record, sizeof damaged);
        damaged[i] ^= 0x10;
        CHECK(!SetupRecord::decode(damaged, sizeof damaged, back, saves));
    }
    CHECK(!SetupRecord::decode(record, sizeof record - 1, back, saves));
    uint8_t erased[SetupRecord::kSize];
    std::memset(erased, 0xFF, sizeof erased);
    CHECK(!SetupRecord::decode(erased, sizeof erased, back, saves));

    // Without a key, no key bytes are stored.
    BoardSetup dev = valid_setup();
    dev.config.auth_mode = DS5E_AUTH_NONE;
    dev.has_key = false;
    SetupRecord::encode(dev, 1, record);
    CHECK_BYTES(record + 44, kZeros, DS5E_KEY_SIZE);
    CHECK(SetupRecord::decode(record, sizeof record, back, saves));
    CHECK(!back.has_key);
    CHECK_BYTES(back.key, kZeros, sizeof back.key);
}

TEST(setup_board_info_when_not_set_up)
{
    SetupBoard board(identity(), BoardSetup(), 0);
    const ds5e_setup_info info = read_info(board);
    CHECK_BYTES(info.magic, DS5E_SETUP_MAGIC, 4);
    CHECK_EQ(info.setup_version, DS5E_SETUP_VERSION);
    CHECK_EQ(info.min_version, DS5E_PROTOCOL_VERSION);
    CHECK_EQ(info.max_version, DS5E_PROTOCOL_VERSION);
    CHECK_EQ(info.flags, 0u);
    CHECK_EQ(info.board_id, 0x0123456789ABCDEFull);
    CHECK_EQ(info.firmware_version, 0x00010203u);
    CHECK(info.mac[0] == 0x04 && info.mac[5] == 0x03);
    CHECK_EQ(info.result, DS5E_SETUP_OK);
    CHECK_BYTES(info.key_id, kZeros, sizeof info.key_id);
    CHECK_EQ(info.saves, 0u);
    const ds5e_setup_config config = read_config(board);
    CHECK_BYTES(&config, kZeros, sizeof config);
}

TEST(setup_board_saves)
{
    SetupBoard board(identity(), BoardSetup(), 3);
    const BoardSetup s = valid_setup();
    CHECK(write(board, DS5E_SETUP_REPORT_CONFIG, &s.config, sizeof s.config));
    CHECK(write(board, DS5E_SETUP_REPORT_KEY, s.key, sizeof s.key));
    ds5e_setup_info info = read_info(board);
    CHECK_EQ(info.flags, DS5E_SETUP_FLAG_UNSAVED);
    uint8_t id[DS5E_SETUP_KEY_ID_SIZE];
    setup_key_id(s.key, id);
    CHECK_BYTES(info.key_id, id, sizeof id);

    CHECK(command(board, DS5E_SETUP_CMD_SAVE));
    CHECK(board.action() == SetupBoard::Action::Write);
    CHECK_EQ(read_info(board).flags, DS5E_SETUP_FLAG_UNSAVED | DS5E_SETUP_FLAG_BUSY);
    CHECK(!write(board, DS5E_SETUP_REPORT_CONFIG, &s.config, sizeof s.config));  // busy
    CHECK(!command(board, DS5E_SETUP_CMD_DISCARD));
    BoardSetup recorded;
    uint32_t saves = 0;
    CHECK(SetupRecord::decode(board.record(), SetupRecord::kSize, recorded, saves));
    CHECK(same_setup(recorded, s));
    CHECK_EQ(saves, 4u);

    board.write_done(true);
    CHECK(board.action() == SetupBoard::Action::None);
    info = read_info(board);
    CHECK_EQ(info.flags, DS5E_SETUP_FLAG_SET_UP);
    CHECK_EQ(info.result, DS5E_SETUP_OK);
    CHECK_EQ(info.saves, 4u);
    CHECK(same_setup(board.stored(), s));
}

TEST(setup_board_refuses_a_bad_setup_and_reports_flash_failures)
{
    SetupBoard board(identity(), BoardSetup(), 0);
    BoardSetup s = valid_setup();
    CHECK(write(board, DS5E_SETUP_REPORT_CONFIG, &s.config, sizeof s.config));
    CHECK(command(board, DS5E_SETUP_CMD_SAVE));  // no key yet
    CHECK_EQ(read_info(board).result, DS5E_SETUP_NO_KEY);
    CHECK(board.action() == SetupBoard::Action::None);
    CHECK(write(board, DS5E_SETUP_REPORT_KEY, s.key, sizeof s.key));
    set_ip(s.config.netmask, 255, 0, 255, 0);
    CHECK(write(board, DS5E_SETUP_REPORT_CONFIG, &s.config, sizeof s.config));
    CHECK(command(board, DS5E_SETUP_CMD_SAVE));
    CHECK_EQ(read_info(board).result, DS5E_SETUP_BAD_NETMASK);

    set_ip(s.config.netmask, 255, 255, 255, 0);
    CHECK(write(board, DS5E_SETUP_REPORT_CONFIG, &s.config, sizeof s.config));
    CHECK(command(board, DS5E_SETUP_CMD_SAVE));
    board.write_done(false);
    const ds5e_setup_info info = read_info(board);
    CHECK_EQ(info.result, DS5E_SETUP_FLASH_FAILED);
    CHECK_EQ(info.flags, DS5E_SETUP_FLAG_UNSAVED);
    CHECK_EQ(info.saves, 0u);
    CHECK(!board.stored().set_up());
}

TEST(setup_board_discards_erases_and_restarts)
{
    const BoardSetup stored = valid_setup();
    SetupBoard board(identity(), stored, 5);
    ds5e_setup_info info = read_info(board);
    CHECK_EQ(info.flags, DS5E_SETUP_FLAG_SET_UP);
    uint8_t id[DS5E_SETUP_KEY_ID_SIZE];
    setup_key_id(stored.key, id);
    CHECK_BYTES(info.key_id, id, sizeof id);  // the stored key is pending at start

    BoardSetup changed = stored;
    std::memcpy(changed.config.label, "den\0\0\0\0\0\0\0\0", 11);
    CHECK(write(board, DS5E_SETUP_REPORT_CONFIG, &changed.config, sizeof changed.config));
    CHECK(write(board, DS5E_SETUP_REPORT_KEY, kZeros, DS5E_KEY_SIZE));  // removes the key
    info = read_info(board);
    CHECK_EQ(info.flags, DS5E_SETUP_FLAG_SET_UP | DS5E_SETUP_FLAG_UNSAVED);
    CHECK_BYTES(info.key_id, kZeros, sizeof info.key_id);
    CHECK(command(board, DS5E_SETUP_CMD_DISCARD));
    CHECK_EQ(read_info(board).flags, DS5E_SETUP_FLAG_SET_UP);
    const ds5e_setup_config config = read_config(board);
    CHECK_BYTES(&config, &stored.config, sizeof config);

    CHECK(command(board, DS5E_SETUP_CMD_ERASE));
    CHECK(board.action() == SetupBoard::Action::Write);
    BoardSetup recorded;
    uint32_t saves = 0;
    CHECK(SetupRecord::decode(board.record(), SetupRecord::kSize, recorded, saves));
    CHECK(same_setup(recorded, BoardSetup()));
    CHECK_EQ(saves, 6u);
    board.write_done(true);
    info = read_info(board);
    CHECK_EQ(info.flags, 0u);
    CHECK_EQ(info.saves, 6u);
    const ds5e_setup_config erased = read_config(board);
    CHECK_BYTES(&erased, kZeros, sizeof erased);

    CHECK(command(board, DS5E_SETUP_CMD_REBOOT));
    CHECK(board.action() == SetupBoard::Action::Reboot);
    CHECK_EQ(read_info(board).flags, DS5E_SETUP_FLAG_BUSY);
    SetupBoard other(identity(), BoardSetup(), 0);
    CHECK(command(other, DS5E_SETUP_CMD_BOOTLOADER));
    CHECK(other.action() == SetupBoard::Action::Bootloader);
}

TEST(setup_board_stalls_and_bad_requests)
{
    SetupBoard board(identity(), BoardSetup(), 0);
    uint8_t buf[64] = {};
    CHECK_EQ(board.get_report(DS5E_SETUP_REPORT_KEY, buf, sizeof buf), 0u);
    CHECK_EQ(board.get_report(DS5E_SETUP_REPORT_COMMAND, buf, sizeof buf), 0u);
    CHECK_EQ(board.get_report(9, buf, sizeof buf), 0u);
    CHECK_EQ(board.get_report(DS5E_SETUP_REPORT_INFO, buf, sizeof(ds5e_setup_info)), 0u);  // too small

    // At the setup stage: the report, its length, busy.
    CHECK(!board.accepts(DS5E_SETUP_REPORT_INFO, 1 + sizeof(ds5e_setup_info)));  // read-only
    CHECK(!board.accepts(DS5E_SETUP_REPORT_CONFIG, sizeof(ds5e_setup_config)));  // one byte short
    CHECK(board.accepts(DS5E_SETUP_REPORT_CONFIG, 1 + sizeof(ds5e_setup_config)));
    CHECK(board.accepts(DS5E_SETUP_REPORT_CONFIG, 1 + DS5E_SETUP_INFO_SIZE));  // padded
    CHECK(board.accepts(DS5E_SETUP_REPORT_KEY, 1 + DS5E_KEY_SIZE));
    CHECK(board.accepts(DS5E_SETUP_REPORT_COMMAND, 1 + sizeof(ds5e_setup_command)));
    CHECK(!board.accepts(9, 5));
    CHECK(!board.accepts(DS5E_SETUP_REPORT_CONFIG, 0));
    buf[0] = DS5E_SETUP_REPORT_INFO;
    CHECK(!board.set_report(DS5E_SETUP_REPORT_INFO, buf, 1 + sizeof(ds5e_setup_info)));
    buf[0] = DS5E_SETUP_REPORT_CONFIG;
    CHECK(!board.set_report(DS5E_SETUP_REPORT_CONFIG, buf, sizeof(ds5e_setup_config)));
    CHECK_EQ(read_info(board).result, DS5E_SETUP_OK);  // refused at the setup stage: no result

    // At the data stage: another report ID first is ignored, and INFO says so.
    buf[0] = DS5E_SETUP_REPORT_KEY;
    CHECK(!board.set_report(DS5E_SETUP_REPORT_CONFIG, buf, 1 + sizeof(ds5e_setup_config)));
    CHECK_EQ(read_info(board).result, DS5E_SETUP_BAD_REQUEST);
    const ds5e_setup_config untouched = read_config(board);
    CHECK_BYTES(&untouched, kZeros, sizeof untouched);

    // Padded to the longest feature report, as Windows sends it: the padding is ignored.
    uint8_t padded[1 + DS5E_SETUP_INFO_SIZE] = {};
    padded[0] = DS5E_SETUP_REPORT_CONFIG;
    padded[1] = DS5E_AUTH_NONE;
    padded[33] = 0xEE;  // past CONFIG
    CHECK(board.set_report(DS5E_SETUP_REPORT_CONFIG, padded, sizeof padded));
    const ds5e_setup_config config = read_config(board);
    CHECK_BYTES(&config, padded + 1, sizeof config);

    // Well formed but refused: INFO's result says why.
    ds5e_setup_command c{};
    c.command = DS5E_SETUP_CMD_REBOOT;
    c.reserved[1] = 1;
    CHECK(write(board, DS5E_SETUP_REPORT_COMMAND, &c, sizeof c));
    CHECK_EQ(read_info(board).result, DS5E_SETUP_BAD_REQUEST);
    CHECK(board.action() == SetupBoard::Action::None);
    CHECK(command(board, 9));
    CHECK_EQ(read_info(board).result, DS5E_SETUP_BAD_REQUEST);
    CHECK(command(board, DS5E_SETUP_CMD_SAVE));  // nothing set up
    CHECK_EQ(read_info(board).result, DS5E_SETUP_BAD_NETMASK);
}

TEST(setup_report_descriptor_matches_the_reports)
{
    // Walk the short items: the usage page, and the size of each report from its count of 8-bit fields.
    uint32_t usage_page = 0;
    uint32_t report_id = 0;
    uint32_t report_size = 0;
    uint32_t report_count = 0;
    uint32_t sizes[8] = {};
    int features = 0;
    const uint8_t* d = kSetupReportDescriptor;
    size_t i = 0;
    while (i < sizeof kSetupReportDescriptor) {
        const uint8_t prefix = d[i];
        const size_t n = (prefix & 3u) == 3u ? 4u : (prefix & 3u);
        uint32_t value = 0;
        for (size_t b = 0; b < n; ++b) value |= static_cast<uint32_t>(d[i + 1 + b]) << (8 * b);
        switch (prefix & 0xFCu) {
        case 0x04: usage_page = value; break;
        case 0x74: report_size = value; break;
        case 0x84: report_id = value; break;
        case 0x94: report_count = value; break;
        case 0xB0:
            CHECK(report_id < 8);
            sizes[report_id] = report_count * report_size / 8;
            ++features;
            break;
        default: break;
        }
        i += 1 + n;
    }
    CHECK_EQ(i, sizeof kSetupReportDescriptor);
    CHECK_EQ(usage_page, DS5E_SETUP_USAGE_PAGE);
    CHECK_EQ(features, 4);
    CHECK_EQ(sizes[DS5E_SETUP_REPORT_INFO], DS5E_SETUP_INFO_SIZE);
    CHECK_EQ(sizes[DS5E_SETUP_REPORT_CONFIG], DS5E_SETUP_CONFIG_SIZE);
    CHECK_EQ(sizes[DS5E_SETUP_REPORT_KEY], DS5E_KEY_SIZE);
    CHECK_EQ(sizes[DS5E_SETUP_REPORT_COMMAND], DS5E_SETUP_COMMAND_SIZE);
}
