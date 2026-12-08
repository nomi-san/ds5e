// The host's side of the USB setup mode (docs/setup-protocol.md). MIT License.
#include "ds5e/setup_client.hpp"

#include <cstring>
#include <thread>

namespace ds5e {
namespace {

constexpr auto kPoll = std::chrono::milliseconds(10);

std::string hex(const uint8_t* bytes, size_t n)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < n; ++i) {
        out += kDigits[bytes[i] >> 4];
        out += kDigits[bytes[i] & 15];
    }
    return out;
}

}  // namespace

std::vector<HidDeviceInfo> find_setup_boards()
{
    std::vector<HidDeviceInfo> out;
    for (const HidDeviceInfo& d : hid_devices(DS5E_SETUP_VID)) {
        if (d.usage_page == DS5E_SETUP_USAGE_PAGE && d.usage == DS5E_SETUP_USAGE && d.product == DS5E_SETUP_PRODUCT) {
            out.push_back(d);
        }
    }
    return out;
}

const char* setup_result_name(uint8_t result)
{
    switch (result) {
    case DS5E_SETUP_OK: return "ok";
    case DS5E_SETUP_BAD_REQUEST: return "bad request";
    case DS5E_SETUP_BAD_AUTH_MODE: return "bad auth mode";
    case DS5E_SETUP_NO_KEY: return "HMAC mode without a key";
    case DS5E_SETUP_BAD_ADDRESS: return "bad address";
    case DS5E_SETUP_BAD_NETMASK: return "bad netmask";
    case DS5E_SETUP_BAD_GATEWAY: return "bad gateway";
    case DS5E_SETUP_FLASH_FAILED: return "writing flash failed";
    default: return "unknown result";
    }
}

ds5e_setup_info SetupClient::info()
{
    uint8_t report[1 + sizeof(ds5e_setup_info)] = {DS5E_SETUP_REPORT_INFO};
    if (reports_.get_feature(report, sizeof report) < sizeof report || report[0] != DS5E_SETUP_REPORT_INFO) {
        throw SetupError("the board did not return INFO");
    }
    ds5e_setup_info info;
    std::memcpy(&info, report + 1, sizeof info);
    if (std::memcmp(info.magic, DS5E_SETUP_MAGIC, sizeof info.magic) != 0) throw SetupError("not a ds5e board in setup mode");
    if (info.setup_version != DS5E_SETUP_VERSION) {
        throw SetupError("setup protocol version " + std::to_string(info.setup_version) + ", this host speaks "
                         + std::to_string(DS5E_SETUP_VERSION));
    }
    return info;
}

ds5e_setup_config SetupClient::config()
{
    uint8_t report[1 + sizeof(ds5e_setup_config)] = {DS5E_SETUP_REPORT_CONFIG};
    if (reports_.get_feature(report, sizeof report) < sizeof report || report[0] != DS5E_SETUP_REPORT_CONFIG) {
        throw SetupError("the board did not return CONFIG");
    }
    ds5e_setup_config config;
    std::memcpy(&config, report + 1, sizeof config);
    return config;
}

void SetupClient::write_config(const ds5e_setup_config& config)
{
    uint8_t report[1 + sizeof(ds5e_setup_config)] = {DS5E_SETUP_REPORT_CONFIG};
    std::memcpy(report + 1, &config, sizeof config);
    if (!reports_.set_feature(report, sizeof report)) throw SetupError("the board refused CONFIG");
}

void SetupClient::write_key(const uint8_t key[DS5E_KEY_SIZE])
{
    uint8_t report[1 + DS5E_KEY_SIZE] = {DS5E_SETUP_REPORT_KEY};
    std::memcpy(report + 1, key, DS5E_KEY_SIZE);
    const bool ok = reports_.set_feature(report, sizeof report);
    std::memset(report, 0, sizeof report);
    if (!ok) throw SetupError("the board refused KEY");
}

void SetupClient::command(uint8_t c)
{
    uint8_t report[1 + sizeof(ds5e_setup_command)] = {DS5E_SETUP_REPORT_COMMAND, c};
    if (!reports_.set_feature(report, sizeof report)) throw SetupError("the board refused COMMAND");
}

uint8_t SetupClient::run(uint8_t c, std::chrono::milliseconds timeout)
{
    command(c);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        const ds5e_setup_info i = info();
        if (!(i.flags & DS5E_SETUP_FLAG_BUSY)) return i.result;
        if (std::chrono::steady_clock::now() >= deadline) throw SetupError("the board stayed busy");
        std::this_thread::sleep_for(kPoll);
    }
}

uint8_t SetupClient::save(std::chrono::milliseconds timeout) { return run(DS5E_SETUP_CMD_SAVE, timeout); }

uint8_t SetupClient::erase(std::chrono::milliseconds timeout) { return run(DS5E_SETUP_CMD_ERASE, timeout); }

void SetupClient::discard()
{
    command(DS5E_SETUP_CMD_DISCARD);
    const uint8_t result = info().result;
    if (result != DS5E_SETUP_OK) throw SetupError(std::string("DISCARD: ") + setup_result_name(result));
}

void SetupClient::reboot(bool bootloader)
{
    command(bootloader ? DS5E_SETUP_CMD_BOOTLOADER : DS5E_SETUP_CMD_REBOOT);
}

void SetupClient::apply(const BoardSetup& setup)
{
    const uint8_t check = check_setup(setup);
    if (check != DS5E_SETUP_OK) throw SetupError(std::string("the setup is not valid: ") + setup_result_name(check));

    const ds5e_setup_info before = info();
    if (before.flags & DS5E_SETUP_FLAG_BUSY) throw SetupError("the board is busy");
    write_config(setup.config);
    static const uint8_t kNoKey[DS5E_KEY_SIZE] = {};
    write_key(setup.has_key ? setup.key : kNoKey);

    ds5e_setup_info written = info();
    if (written.result != DS5E_SETUP_OK) {
        throw SetupError(std::string("writing the setup: ") + setup_result_name(written.result));
    }
    uint8_t expected_id[DS5E_SETUP_KEY_ID_SIZE] = {};
    if (setup.has_key) setup_key_id(setup.key, expected_id);
    if (std::memcmp(written.key_id, expected_id, sizeof expected_id) != 0) {
        throw SetupError("the board holds key id " + hex(written.key_id, sizeof written.key_id) + ", not "
                         + hex(expected_id, sizeof expected_id));
    }

    const uint8_t result = save();
    if (result != DS5E_SETUP_OK) throw SetupError(std::string("SAVE: ") + setup_result_name(result));
    const ds5e_setup_info saved = info();
    if (!(saved.flags & DS5E_SETUP_FLAG_SET_UP) || (saved.flags & DS5E_SETUP_FLAG_UNSAVED)
        || saved.saves != before.saves + 1) {
        throw SetupError("the board did not store the setup");
    }
    const ds5e_setup_config stored = config();
    if (std::memcmp(&stored, &setup.config, sizeof stored) != 0) throw SetupError("the board stored another config");
}

}  // namespace ds5e
