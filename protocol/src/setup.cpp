// USB setup mode (docs/setup-protocol.md). MIT License.
#include "ds5e/setup.hpp"

#include <cstring>

#include "ds5e/sha256.hpp"

namespace ds5e {
namespace {

constexpr uint8_t kRecordMagic[4] = {'D', 'S', '5', 'R'};
constexpr uint8_t kRecordVersion = 1;
constexpr size_t  kRecordChecked = SetupRecord::kSize - 8;  // the check covers the bytes before it

uint32_t be32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8
           | static_cast<uint32_t>(p[3]);
}

uint32_t le32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16
           | static_cast<uint32_t>(p[3]) << 24;
}

void put_le32(uint8_t* p, uint32_t v)
{
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}

bool all_zero(const uint8_t* p, size_t n)
{
    uint8_t any = 0;
    for (size_t i = 0; i < n; ++i) any |= p[i];
    return any == 0;
}

// Ones from the top, then zeros only.
bool contiguous(uint32_t mask)
{
    const uint32_t inverted = ~mask;
    return (inverted & (inverted + 1u)) == 0;
}

int prefix_length(uint32_t mask)
{
    int n = 0;
    while (n < 32 && (mask & (0x80000000u >> n))) ++n;
    return n;
}

}  // namespace

const uint8_t kSetupReportDescriptor[47] = {
    0x06, 0x5E, 0xFF,  // Usage Page (0xFF5E)
    0x09, 0x01,        // Usage (0x01)
    0xA1, 0x01,        // Collection (Application)
    0x75, 0x08,        //   Report Size (8)
    0x15, 0x00,        //   Logical Minimum (0)
    0x26, 0xFF, 0x00,  //   Logical Maximum (255)
    0x85, 0x01,        //   Report ID (1): INFO
    0x09, 0x01,        //   Usage (0x01)
    0x95, 0x30,        //   Report Count (48)
    0xB1, 0x02,        //   Feature (Data, Variable, Absolute)
    0x85, 0x02,        //   Report ID (2): CONFIG
    0x09, 0x02,        //   Usage (0x02)
    0x95, 0x20,        //   Report Count (32)
    0xB1, 0x02,        //   Feature (Data, Variable, Absolute)
    0x85, 0x03,        //   Report ID (3): KEY
    0x09, 0x03,        //   Usage (0x03)
    0x95, 0x20,        //   Report Count (32)
    0xB1, 0x02,        //   Feature (Data, Variable, Absolute)
    0x85, 0x04,        //   Report ID (4): COMMAND
    0x09, 0x04,        //   Usage (0x04)
    0x95, 0x04,        //   Report Count (4)
    0xB1, 0x02,        //   Feature (Data, Variable, Absolute)
    0xC0,              // End Collection
};

bool BoardSetup::set_up() const
{
    return !all_zero(config.address, sizeof config.address);
}

bool same_setup(const BoardSetup& a, const BoardSetup& b)
{
    return std::memcmp(&a.config, &b.config, sizeof a.config) == 0 && a.has_key == b.has_key
           && (!a.has_key || std::memcmp(a.key, b.key, sizeof a.key) == 0);
}

uint8_t check_setup(const BoardSetup& setup)
{
    const ds5e_setup_config& c = setup.config;
    if (c.reserved != 0) return DS5E_SETUP_BAD_REQUEST;
    if (c.auth_mode != DS5E_AUTH_NONE && c.auth_mode != DS5E_AUTH_HMAC_SHA256) return DS5E_SETUP_BAD_AUTH_MODE;
    if (c.auth_mode == DS5E_AUTH_HMAC_SHA256 && !setup.has_key) return DS5E_SETUP_NO_KEY;

    const uint32_t mask = be32(c.netmask);
    const int prefix = prefix_length(mask);
    if (!contiguous(mask) || prefix < 8 || prefix > 30) return DS5E_SETUP_BAD_NETMASK;

    const uint32_t address = be32(c.address);
    const uint32_t host_bits = ~mask;
    if (address == 0 || (address >> 24) == 127 || address >= 0xE0000000u) return DS5E_SETUP_BAD_ADDRESS;
    if ((address & host_bits) == 0 || (address & host_bits) == host_bits) return DS5E_SETUP_BAD_ADDRESS;

    const uint32_t gateway = be32(c.gateway);
    if (gateway != 0) {
        if ((gateway & mask) != (address & mask) || gateway == address) return DS5E_SETUP_BAD_GATEWAY;
        if ((gateway & host_bits) == 0 || (gateway & host_bits) == host_bits) return DS5E_SETUP_BAD_GATEWAY;
    }
    return DS5E_SETUP_OK;
}

void setup_key_id(const uint8_t key[DS5E_KEY_SIZE], uint8_t id[DS5E_SETUP_KEY_ID_SIZE])
{
    static const char kLabel[] = "ds5e key id";
    uint8_t mac[Sha256::kDigestSize];
    hmac_sha256(key, DS5E_KEY_SIZE, kLabel, sizeof kLabel - 1, mac);
    std::memcpy(id, mac, DS5E_SETUP_KEY_ID_SIZE);
}

void SetupRecord::encode(const BoardSetup& setup, uint32_t saves, uint8_t out[kSize])
{
    std::memset(out, 0, kSize);
    std::memcpy(out, kRecordMagic, sizeof kRecordMagic);
    out[4] = kRecordVersion;
    out[5] = static_cast<uint8_t>(setup.has_key ? 1 : 0);
    put_le32(out + 8, saves);
    std::memcpy(out + 12, &setup.config, sizeof setup.config);
    if (setup.has_key) std::memcpy(out + 44, setup.key, sizeof setup.key);
    uint8_t digest[Sha256::kDigestSize];
    Sha256 h;
    h.update(out, kRecordChecked);
    h.finish(digest);
    std::memcpy(out + kRecordChecked, digest, kSize - kRecordChecked);
}

bool SetupRecord::decode(const uint8_t* in, size_t length, BoardSetup& setup, uint32_t& saves)
{
    if (length < kSize || std::memcmp(in, kRecordMagic, sizeof kRecordMagic) != 0 || in[4] != kRecordVersion) {
        return false;
    }
    uint8_t digest[Sha256::kDigestSize];
    Sha256 h;
    h.update(in, kRecordChecked);
    h.finish(digest);
    if (std::memcmp(in + kRecordChecked, digest, kSize - kRecordChecked) != 0) return false;
    BoardSetup s;
    s.has_key = (in[5] & 1) != 0;
    std::memcpy(&s.config, in + 12, sizeof s.config);
    if (s.has_key) std::memcpy(s.key, in + 44, sizeof s.key);
    setup = s;
    saves = le32(in + 8);
    return true;
}

SetupBoard::SetupBoard(const Identity& identity, const BoardSetup& stored, uint32_t saves)
    : identity_(identity), stored_(stored), pending_(stored), saves_(saves)
{
}

size_t SetupBoard::get_report(uint8_t id, uint8_t* out, size_t capacity) const
{
    if (id == DS5E_SETUP_REPORT_INFO) {
        if (capacity < 1 + sizeof(ds5e_setup_info)) return 0;
        ds5e_setup_info info{};
        std::memcpy(info.magic, DS5E_SETUP_MAGIC, sizeof info.magic);
        info.setup_version = DS5E_SETUP_VERSION;
        info.min_version = DS5E_PROTOCOL_VERSION;
        info.max_version = DS5E_PROTOCOL_VERSION;
        info.flags = static_cast<uint8_t>((stored_.set_up() ? DS5E_SETUP_FLAG_SET_UP : 0u)
                                          | (same_setup(pending_, stored_) ? 0u : DS5E_SETUP_FLAG_UNSAVED)
                                          | (action_ != Action::None ? DS5E_SETUP_FLAG_BUSY : 0u));
        info.board_id = identity_.board_id;
        info.firmware_version = identity_.firmware_version;
        std::memcpy(info.mac, identity_.mac, sizeof info.mac);
        info.result = result_;
        if (pending_.has_key) setup_key_id(pending_.key, info.key_id);
        info.saves = saves_;
        out[0] = id;
        std::memcpy(out + 1, &info, sizeof info);
        return 1 + sizeof info;
    }
    if (id == DS5E_SETUP_REPORT_CONFIG) {
        if (capacity < 1 + sizeof(ds5e_setup_config)) return 0;
        out[0] = id;
        std::memcpy(out + 1, &pending_.config, sizeof pending_.config);
        return 1 + sizeof pending_.config;
    }
    return 0;  // KEY and COMMAND are write-only; anything else is unknown
}

bool SetupBoard::accepts(uint8_t id, size_t length) const
{
    if (action_ != Action::None) return false;
    // Bytes past the report are ignored: some host stacks pad every feature report to the longest.
    switch (id) {
    case DS5E_SETUP_REPORT_CONFIG: return length >= 1 + sizeof(ds5e_setup_config);
    case DS5E_SETUP_REPORT_KEY: return length >= 1 + DS5E_KEY_SIZE;
    case DS5E_SETUP_REPORT_COMMAND: return length >= 1 + sizeof(ds5e_setup_command);
    default: return false;
    }
}

bool SetupBoard::set_report(uint8_t id, const uint8_t* data, size_t length)
{
    if (!accepts(id, length)) return false;
    if (data[0] != id) {  // seen after the data stage, when a STALL may be too late: INFO says it
        result_ = DS5E_SETUP_BAD_REQUEST;
        return false;
    }
    const uint8_t* body = data + 1;
    switch (id) {
    case DS5E_SETUP_REPORT_CONFIG:
        std::memcpy(&pending_.config, body, sizeof(ds5e_setup_config));
        result_ = DS5E_SETUP_OK;
        return true;
    case DS5E_SETUP_REPORT_KEY:
        pending_.has_key = !all_zero(body, DS5E_KEY_SIZE);
        std::memcpy(pending_.key, body, DS5E_KEY_SIZE);
        result_ = DS5E_SETUP_OK;
        return true;
    case DS5E_SETUP_REPORT_COMMAND: {
        ds5e_setup_command c;
        std::memcpy(&c, body, sizeof c);
        if (!all_zero(c.reserved, sizeof c.reserved)) {
            result_ = DS5E_SETUP_BAD_REQUEST;
        } else {
            command(c.command);
        }
        return true;
    }
    default:
        return false;
    }
}

void SetupBoard::command(uint8_t c)
{
    switch (c) {
    case DS5E_SETUP_CMD_SAVE: {
        const uint8_t check = check_setup(pending_);
        if (check != DS5E_SETUP_OK) {
            result_ = check;
        } else {
            start_write(pending_);
        }
        break;
    }
    case DS5E_SETUP_CMD_DISCARD:
        pending_ = stored_;
        result_ = DS5E_SETUP_OK;
        break;
    case DS5E_SETUP_CMD_ERASE:
        pending_ = BoardSetup();
        start_write(pending_);
        break;
    case DS5E_SETUP_CMD_REBOOT:
        result_ = DS5E_SETUP_OK;
        action_ = Action::Reboot;
        break;
    case DS5E_SETUP_CMD_BOOTLOADER:
        result_ = DS5E_SETUP_OK;
        action_ = Action::Bootloader;
        break;
    default:
        result_ = DS5E_SETUP_BAD_REQUEST;
        break;
    }
}

void SetupBoard::start_write(const BoardSetup& setup)
{
    writing_ = setup;
    SetupRecord::encode(writing_, saves_ + 1, record_);
    action_ = Action::Write;
}

void SetupBoard::write_done(bool ok)
{
    if (action_ != Action::Write) return;
    if (ok) {
        stored_ = writing_;
        ++saves_;
        result_ = DS5E_SETUP_OK;
    } else {
        result_ = DS5E_SETUP_FLASH_FAILED;
    }
    action_ = Action::None;
}

}  // namespace ds5e
