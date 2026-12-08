// HID devices: Windows (SetupAPI, hid.dll) and Linux (hidraw). MIT License.
#include "ds5e/hid.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#include <hidsdi.h>
#include <setupapi.h>
#elif defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#endif

namespace ds5e {

#if defined(_WIN32)

namespace {

std::string narrow(const wchar_t* text)
{
    if (!text || !*text) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring widen(const std::string& text)
{
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (n <= 1) return {};
    std::wstring out(static_cast<size_t>(n - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, out.data(), n);
    return out;
}

// Attributes, top-level usage and strings; no access rights needed to read them.
bool describe(const wchar_t* path, uint16_t vendor_id, HidDeviceInfo& info)
{
    HANDLE h = CreateFileW(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    HIDD_ATTRIBUTES attributes{};
    attributes.Size = sizeof attributes;
    const bool ok = HidD_GetAttributes(h, &attributes) && (vendor_id == 0 || attributes.VendorID == vendor_id);
    if (ok) {
        info.path = narrow(path);
        info.vendor_id = attributes.VendorID;
        info.product_id = attributes.ProductID;
        PHIDP_PREPARSED_DATA preparsed = nullptr;
        if (HidD_GetPreparsedData(h, &preparsed)) {
            HIDP_CAPS caps{};
            if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS) {
                info.usage_page = caps.UsagePage;
                info.usage = caps.Usage;
            }
            HidD_FreePreparsedData(preparsed);
        }
        wchar_t text[128] = {};
        if (HidD_GetSerialNumberString(h, text, static_cast<ULONG>(sizeof text))) info.serial = narrow(text);
        std::memset(text, 0, sizeof text);
        if (HidD_GetProductString(h, text, static_cast<ULONG>(sizeof text))) info.product = narrow(text);
    }
    CloseHandle(h);
    return ok;
}

}  // namespace

std::vector<HidDeviceInfo> hid_devices(uint16_t vendor_id)
{
    std::vector<HidDeviceInfo> out;
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVICE_INTERFACE_DATA iface{};
    iface.cbSize = sizeof iface;
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &guid, i, &iface); ++i) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &iface, nullptr, 0, &needed, nullptr);
        if (needed < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
        std::vector<DWORD> storage((needed + sizeof(DWORD) - 1) / sizeof(DWORD));
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &iface, detail, needed, nullptr, nullptr)) continue;
        HidDeviceInfo info;
        if (describe(detail->DevicePath, vendor_id, info)) out.push_back(info);
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

struct HidDevice::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    size_t feature_length = 0;  // what HidD_*Feature want: the longest feature report and its ID
};

HidDevice::HidDevice(const std::string& path) : impl_(std::make_unique<Impl>())
{
    impl_->handle = CreateFileW(widen(path).c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
    if (impl_->handle == INVALID_HANDLE_VALUE) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "open " + path);
    }
    PHIDP_PREPARSED_DATA preparsed = nullptr;
    if (HidD_GetPreparsedData(impl_->handle, &preparsed)) {
        HIDP_CAPS caps{};
        if (HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS) impl_->feature_length = caps.FeatureReportByteLength;
        HidD_FreePreparsedData(preparsed);
    }
}

HidDevice::~HidDevice()
{
    if (impl_->handle != INVALID_HANDLE_VALUE) CloseHandle(impl_->handle);
}

bool HidDevice::set_feature(const uint8_t* report, size_t length)
{
    // Windows wants the buffer as long as the longest feature report, the rest 0.
    std::vector<uint8_t> buffer(std::max(length, impl_->feature_length), 0);
    std::memcpy(buffer.data(), report, length);
    return HidD_SetFeature(impl_->handle, buffer.data(), static_cast<ULONG>(buffer.size())) != FALSE;
}

size_t HidDevice::get_feature(uint8_t* report, size_t length)
{
    std::vector<uint8_t> buffer(std::max(length, impl_->feature_length), 0);
    buffer[0] = report[0];
    if (!HidD_GetFeature(impl_->handle, buffer.data(), static_cast<ULONG>(buffer.size()))) return 0;
    std::memcpy(report, buffer.data(), length);
    return length;  // Windows does not say how many bytes arrived
}

#elif defined(__linux__)

namespace {

std::string read_file(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

std::string first_line(const std::string& text)
{
    return text.substr(0, text.find('\n'));
}

// A line "NAME=value" of a uevent file.
std::string uevent_value(const std::string& uevent, const std::string& name)
{
    const std::string key = name + "=";
    size_t at = 0;
    while (at < uevent.size()) {
        const size_t end = std::min(uevent.find('\n', at), uevent.size());
        if (uevent.compare(at, key.size(), key) == 0) return uevent.substr(at + key.size(), end - at - key.size());
        at = end + 1;
    }
    return {};
}

// The usage page and usage that open the first collection of a report descriptor.
void top_level_usage(const std::string& d, uint16_t& page, uint16_t& usage)
{
    size_t i = 0;
    while (i < d.size()) {
        const uint8_t prefix = static_cast<uint8_t>(d[i]);
        if (prefix == 0xFE) {  // long item
            if (i + 1 >= d.size()) return;
            i += 3u + static_cast<size_t>(static_cast<uint8_t>(d[i + 1]));
            continue;
        }
        const size_t n = (prefix & 3u) == 3u ? 4u : (prefix & 3u);
        if (i + n >= d.size()) return;
        uint32_t value = 0;
        for (size_t b = 0; b < n; ++b) value |= static_cast<uint32_t>(static_cast<uint8_t>(d[i + 1 + b])) << (8 * b);
        switch (prefix & 0xFCu) {
        case 0x04: page = static_cast<uint16_t>(value); break;
        case 0x08:
            if (usage == 0) usage = static_cast<uint16_t>(value);
            break;
        case 0xA0: return;  // Collection
        default: break;
        }
        i += 1 + n;
    }
}

}  // namespace

std::vector<HidDeviceInfo> hid_devices(uint16_t vendor_id)
{
    std::vector<HidDeviceInfo> out;
    DIR* dir = opendir("/sys/class/hidraw");
    if (!dir) return out;
    while (const dirent* entry = readdir(dir)) {
        const std::string name = entry->d_name;
        if (name.rfind("hidraw", 0) != 0) continue;
        const std::string base = "/sys/class/hidraw/" + name + "/device";
        const std::string uevent = read_file(base + "/uevent");
        unsigned bus = 0;
        unsigned vid = 0;
        unsigned pid = 0;
        if (std::sscanf(uevent_value(uevent, "HID_ID").c_str(), "%x:%x:%x", &bus, &vid, &pid) != 3) continue;
        if (vendor_id != 0 && vid != vendor_id) continue;
        HidDeviceInfo info;
        info.path = "/dev/" + name;
        info.vendor_id = static_cast<uint16_t>(vid);
        info.product_id = static_cast<uint16_t>(pid);
        top_level_usage(read_file(base + "/report_descriptor"), info.usage_page, info.usage);
        // The USB device is two levels up: the HID device sits on an interface.
        info.serial = first_line(read_file(base + "/../../serial"));
        if (info.serial.empty()) info.serial = uevent_value(uevent, "HID_UNIQ");
        info.product = first_line(read_file(base + "/../../product"));
        if (info.product.empty()) info.product = uevent_value(uevent, "HID_NAME");
        out.push_back(info);
    }
    closedir(dir);
    return out;
}

struct HidDevice::Impl {
    int fd = -1;
};

HidDevice::HidDevice(const std::string& path) : impl_(std::make_unique<Impl>())
{
    impl_->fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (impl_->fd < 0) throw std::system_error(errno, std::generic_category(), "open " + path);
}

HidDevice::~HidDevice()
{
    if (impl_->fd >= 0) close(impl_->fd);
}

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wold-style-cast"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wconversion"
#endif

bool HidDevice::set_feature(const uint8_t* report, size_t length)
{
    std::vector<uint8_t> buffer(report, report + length);
    return ioctl(impl_->fd, HIDIOCSFEATURE(length), buffer.data()) >= 0;
}

size_t HidDevice::get_feature(uint8_t* report, size_t length)
{
    const int n = ioctl(impl_->fd, HIDIOCGFEATURE(length), report);
    return n < 0 ? 0 : static_cast<size_t>(n);
}

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#else

std::vector<HidDeviceInfo> hid_devices(uint16_t) { return {}; }

struct HidDevice::Impl {};

HidDevice::HidDevice(const std::string& path) : impl_(std::make_unique<Impl>())
{
    throw std::system_error(ENOSYS, std::generic_category(), "HID is not supported here: " + path);
}

HidDevice::~HidDevice() = default;

bool HidDevice::set_feature(const uint8_t*, size_t) { return false; }

size_t HidDevice::get_feature(uint8_t*, size_t) { return 0; }

#endif

}  // namespace ds5e
