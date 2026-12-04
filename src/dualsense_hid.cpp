#include "dualsense_hid.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <setupapi.h>
#include <hidsdi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")

namespace n64_win {
namespace {

constexpr USHORT kSonyVid = 0x054C;
constexpr USHORT kDualSensePid = 0x0CE6;
constexpr USHORT kDualSenseEdgePid = 0x0DF2;
constexpr uint8_t kBtOutTag = 0xA2;

uint32_t crc32_ieee(const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t mask = -(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

float axis_u8_to_signed(uint8_t v, float deadzone = 0.06f) {
    float n = (static_cast<float>(v) - 127.5f) / 127.5f;
    if (n < -1.0f) n = -1.0f;
    if (n > 1.0f) n = 1.0f;
    if (std::fabs(n) < deadzone) return 0.0f;
    return n;
}

int16_t read_le_i16(const uint8_t* p) {
    return static_cast<int16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

bool is_dualsense_pid(USHORT pid) {
    return pid == kDualSensePid || pid == kDualSenseEdgePid;
}

bool is_bt_path(const std::wstring& path) {
    std::wstring upper = path;
    for (wchar_t& ch : upper) ch = static_cast<wchar_t>(towupper(ch));
    return upper.find(L"BTHENUM") != std::wstring::npos ||
           upper.find(L"{00001124-0000-1000-8000-00805F9B34FB}") != std::wstring::npos;
}

void parse_common_payload(const uint8_t* data, size_t len, DualSenseState& st) {
    if (len < 10) return;

    st.lx = axis_u8_to_signed(data[0]);
    st.ly = -axis_u8_to_signed(data[1]);
    st.rx = axis_u8_to_signed(data[2]);
    st.ry = -axis_u8_to_signed(data[3]);

    st.l2 = static_cast<float>(data[4]) / 255.0f;
    st.r2 = static_cast<float>(data[5]) / 255.0f;

    uint8_t b7 = data[7];
    uint8_t hat = b7 & 0x0F;
    st.dpad = (hat <= 7) ? hat : 8;

    st.square   = (b7 & 0x10) != 0;
    st.cross    = (b7 & 0x20) != 0;
    st.circle   = (b7 & 0x40) != 0;
    st.triangle = (b7 & 0x80) != 0;

    uint8_t b8 = data[8];
    st.l1          = (b8 & 0x01) != 0;
    st.r1          = (b8 & 0x02) != 0;
    st.l2_btn      = (b8 & 0x04) != 0;
    st.r2_btn      = (b8 & 0x08) != 0;
    st.create_btn  = (b8 & 0x10) != 0;
    st.options_btn = (b8 & 0x20) != 0;
    st.l3          = (b8 & 0x40) != 0;
    st.r3          = (b8 & 0x80) != 0;

    uint8_t b9 = data[9];
    st.ps_btn       = (b9 & 0x01) != 0;
    st.touchpad_btn = (b9 & 0x02) != 0;
    st.mute_btn     = (b9 & 0x04) != 0;

    if (len >= 27) {
        constexpr float kGyroScale = 1.0f / 1024.0f;
        constexpr float kAccelScale = 1.0f / 8192.0f;
        st.gyro_x = static_cast<float>(read_le_i16(data + 15)) * kGyroScale;
        st.gyro_y = static_cast<float>(read_le_i16(data + 17)) * kGyroScale;
        st.gyro_z = static_cast<float>(read_le_i16(data + 19)) * kGyroScale;

        st.accel_x = static_cast<float>(read_le_i16(data + 21)) * kAccelScale;
        st.accel_y = static_cast<float>(read_le_i16(data + 23)) * kAccelScale;
        st.accel_z = static_cast<float>(read_le_i16(data + 25)) * kAccelScale;
    }
}

} // namespace

struct DualSenseHid::Impl {
    HANDLE handle = INVALID_HANDLE_VALUE;
    USHORT pid = 0;
    bool bt = false;
    USHORT input_len = 0;
    USHORT output_len = 0;
    ULONGLONG last_scan_tick = 0;
    DualSenseState cached_state;
};

DualSenseHid::DualSenseHid() : impl_(new Impl()) {}

DualSenseHid::~DualSenseHid() {
    close();
    delete impl_;
    impl_ = nullptr;
}

void DualSenseHid::close() {
    if (!impl_) return;
    if (impl_->handle != INVALID_HANDLE_VALUE) {
        CloseHandle(impl_->handle);
        impl_->handle = INVALID_HANDLE_VALUE;
    }
    impl_->pid = 0;
    impl_->bt = false;
    impl_->input_len = 0;
    impl_->output_len = 0;
    impl_->cached_state = DualSenseState{};
}

bool DualSenseHid::poll(DualSenseState& out_state) {
    if (!impl_) return false;

    const ULONGLONG now = GetTickCount64();

    if (impl_->handle == INVALID_HANDLE_VALUE) {
        if (impl_->last_scan_tick != 0 && (now - impl_->last_scan_tick) < 1000) {
            out_state = DualSenseState{};
            return false;
        }
        impl_->last_scan_tick = now;

        GUID hid_guid{};
        HidD_GetHidGuid(&hid_guid);

        HDEVINFO dev_info = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (dev_info == INVALID_HANDLE_VALUE) {
            out_state = DualSenseState{};
            return false;
        }

        SP_DEVICE_INTERFACE_DATA if_data{};
        if_data.cbSize = sizeof(if_data);

        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(dev_info, nullptr, &hid_guid, idx, &if_data); ++idx) {
            DWORD req_size = 0;
            SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, nullptr, 0, &req_size, nullptr);
            if (req_size == 0) continue;

            std::wstring detail_buf(req_size / sizeof(wchar_t) + 2, L'\0');
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

            if (!SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, detail, req_size, nullptr, nullptr)) {
                continue;
            }

            HANDLE h = CreateFileW(
                detail->DevicePath,
                GENERIC_READ | GENERIC_WRITE,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                0,
                nullptr);

            if (h == INVALID_HANDLE_VALUE) {
                h = CreateFileW(
                    detail->DevicePath,
                    GENERIC_READ,
                    FILE_SHARE_READ | FILE_SHARE_WRITE,
                    nullptr,
                    OPEN_EXISTING,
                    0,
                    nullptr);
            }
            if (h == INVALID_HANDLE_VALUE) continue;

            HIDD_ATTRIBUTES attrs{};
            attrs.Size = sizeof(attrs);
            if (!HidD_GetAttributes(h, &attrs) || attrs.VendorID != kSonyVid || !is_dualsense_pid(attrs.ProductID)) {
                CloseHandle(h);
                continue;
            }

            PHIDP_PREPARSED_DATA prep = nullptr;
            HIDP_CAPS caps{};
            if (!HidD_GetPreparsedData(h, &prep) || HidP_GetCaps(prep, &caps) != HIDP_STATUS_SUCCESS) {
                if (prep) HidD_FreePreparsedData(prep);
                CloseHandle(h);
                continue;
            }
            HidD_FreePreparsedData(prep);

            bool valid_cap = (caps.UsagePage == 0x01 && caps.Usage == 0x05) || (caps.InputReportByteLength >= 64);
            if (!valid_cap) {
                CloseHandle(h);
                continue;
            }

            impl_->handle = h;
            impl_->pid = attrs.ProductID;
            impl_->bt = is_bt_path(detail->DevicePath);
            impl_->input_len = caps.InputReportByteLength;
            impl_->output_len = caps.OutputReportByteLength;
            impl_->cached_state = DualSenseState{};
            impl_->cached_state.connected = true;
            impl_->cached_state.is_bluetooth = impl_->bt;
            impl_->cached_state.pid = impl_->pid;
            break;
        }

        SetupDiDestroyDeviceInfoList(dev_info);
    }

    if (impl_->handle == INVALID_HANDLE_VALUE) {
        out_state = DualSenseState{};
        return false;
    }

    std::array<uint8_t, 256> buf{};
    size_t read_cap = std::min<size_t>(buf.size(), impl_->input_len ? impl_->input_len : 78);

    bool got_any = false;
    for (int i = 0; i < 8; ++i) {
        DWORD bytes_read = 0;
        if (!ReadFile(impl_->handle, buf.data(), static_cast<DWORD>(read_cap), &bytes_read, nullptr)) {
            DWORD err = GetLastError();
            if (err == ERROR_DEVICE_NOT_CONNECTED || err == ERROR_ACCESS_DENIED) {
                close();
                out_state = DualSenseState{};
                return false;
            }
            break;
        }
        if (bytes_read == 0) break;
        got_any = true;

        uint8_t report_id = buf[0];
        if (report_id == 0x01 && bytes_read >= 11) {
            impl_->bt = false;
            parse_common_payload(buf.data() + 1, bytes_read - 1, impl_->cached_state);
        } else if (report_id == 0x31 && bytes_read >= 12) {
            impl_->bt = true;
            parse_common_payload(buf.data() + 2, bytes_read - 2, impl_->cached_state);
        }

        break;
    }

    if (!got_any) {
        out_state = impl_->cached_state;
        return impl_->cached_state.connected;
    }

    impl_->cached_state.connected = true;
    impl_->cached_state.is_bluetooth = impl_->bt;
    impl_->cached_state.pid = impl_->pid;
    out_state = impl_->cached_state;
    return true;
}

bool DualSenseHid::setFeedback(uint8_t motor_left, uint8_t motor_right, uint8_t led_r, uint8_t led_g, uint8_t led_b) {
    if (!impl_ || impl_->handle == INVALID_HANDLE_VALUE) return false;

    DWORD written = 0;
    if (!impl_->bt) {
        std::array<uint8_t, 48> pkt{};
        pkt[0] = 0x02;
        pkt[1] = 0xFF;
        pkt[2] = 0xFF;
        pkt[3] = motor_right;
        pkt[4] = motor_left;
        pkt[44] = led_r;
        pkt[45] = led_g;
        pkt[46] = led_b;

        return WriteFile(impl_->handle, pkt.data(), static_cast<DWORD>(pkt.size()), &written, nullptr) != FALSE;
    } else {
        std::array<uint8_t, 78> pkt{};
        pkt[0] = 0x31;
        pkt[1] = 0x02;
        pkt[2] = 0xFF;
        pkt[3] = 0xFF;
        pkt[4] = motor_right;
        pkt[5] = motor_left;
        pkt[45] = led_r;
        pkt[46] = led_g;
        pkt[47] = led_b;

        std::array<uint8_t, 75> crc_buf{};
        crc_buf[0] = kBtOutTag;
        std::memcpy(crc_buf.data() + 1, pkt.data(), 74);
        uint32_t crc = crc32_ieee(crc_buf.data(), crc_buf.size());

        pkt[74] = static_cast<uint8_t>(crc & 0xFFu);
        pkt[75] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
        pkt[76] = static_cast<uint8_t>((crc >> 16) & 0xFFu);
        pkt[77] = static_cast<uint8_t>((crc >> 24) & 0xFFu);

        return WriteFile(impl_->handle, pkt.data(), static_cast<DWORD>(pkt.size()), &written, nullptr) != FALSE;
    }
}

} // namespace n64_win