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
    return (std::fabs(n) < deadzone) ? 0.0f : n;
}

int16_t read_le_i16(const uint8_t* p) {
    return static_cast<int16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

// El OVERLAPPED y el paquete viven en la pila de quien escribe: si el mando tarda, se cancela y se espera a que termine. Salir
// con la escritura pendiente dejaba que el sistema escribiera despues en esa pila
BOOL finishWrite(HANDLE device, HANDLE done, OVERLAPPED& ov, DWORD& written) {
    if (WaitForSingleObject(done, 5) != WAIT_OBJECT_0) CancelIoEx(device, &ov);
    return GetOverlappedResult(device, &ov, &written, TRUE);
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
void parse_bt_short_payload(const uint8_t* data, size_t len, DualSenseState& st) {
    if (len < 9) return;
    st.lx = axis_u8_to_signed(data[0]);
    st.ly = -axis_u8_to_signed(data[1]);
    st.rx = axis_u8_to_signed(data[2]);
    st.ry = -axis_u8_to_signed(data[3]);

    uint8_t b4 = data[4];
    uint8_t hat = b4 & 0x0F;
    st.dpad = (hat <= 7) ? hat : 8;
    st.square   = (b4 & 0x10) != 0;
    st.cross    = (b4 & 0x20) != 0;
    st.circle   = (b4 & 0x40) != 0;
    st.triangle = (b4 & 0x80) != 0;

    uint8_t b5 = data[5];
    st.l1 = (b5 & 0x01) != 0; st.r1 = (b5 & 0x02) != 0;
    st.l2_btn = (b5 & 0x04) != 0; st.r2_btn = (b5 & 0x08) != 0;
    st.create_btn = (b5 & 0x10) != 0; st.options_btn = (b5 & 0x20) != 0;
    st.l3 = (b5 & 0x40) != 0; st.r3 = (b5 & 0x80) != 0;

    uint8_t b6 = data[6];
    st.ps_btn = (b6 & 0x01) != 0; st.touchpad_btn = (b6 & 0x02) != 0;
    st.l2 = static_cast<float>(data[7]) / 255.0f;
    st.r2 = static_cast<float>(data[8]) / 255.0f;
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
    st.l1 = (b8 & 0x01) != 0; st.r1 = (b8 & 0x02) != 0;
    st.l2_btn = (b8 & 0x04) != 0; st.r2_btn = (b8 & 0x08) != 0;
    st.create_btn = (b8 & 0x10) != 0; st.options_btn = (b8 & 0x20) != 0;
    st.l3 = (b8 & 0x40) != 0; st.r3 = (b8 & 0x80) != 0;

    uint8_t b9 = data[9];
    st.ps_btn = (b9 & 0x01) != 0; st.touchpad_btn = (b9 & 0x02) != 0; st.mute_btn = (b9 & 0x04) != 0;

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
    HANDLE read_event = nullptr;
    OVERLAPPED read_ov{};
    bool read_pending = false;
    std::array<uint8_t, 256> read_buf{};
    USHORT pid = 0;
    bool bt = false;
    bool writable = false;
    USHORT input_len = 0;
    USHORT output_len = 0;
    ULONGLONG last_scan_tick = 0;
    DualSenseState cached_state;
};

DualSenseHid::DualSenseHid() : impl_(new Impl()) {}
DualSenseHid::~DualSenseHid() { close(); delete impl_; impl_ = nullptr; }

void DualSenseHid::close() {
    if (!impl_) return;
    if (impl_->handle != INVALID_HANDLE_VALUE) {
        if (impl_->read_pending) {
            CancelIoEx(impl_->handle, &impl_->read_ov);
            DWORD tr = 0;
            GetOverlappedResult(impl_->handle, &impl_->read_ov, &tr, TRUE);
            impl_->read_pending = false;
        }
        CloseHandle(impl_->handle);
        impl_->handle = INVALID_HANDLE_VALUE;
    }
    if (impl_->read_event) { CloseHandle(impl_->read_event); impl_->read_event = nullptr; }
    impl_->pid = 0; impl_->bt = false; impl_->writable = false;
    impl_->input_len = 0; impl_->output_len = 0;
    impl_->cached_state = DualSenseState{};
}

bool DualSenseHid::poll(DualSenseState& out_state) {
    if (!impl_) return false;
    const ULONGLONG now = GetTickCount64();

    if (impl_->handle == INVALID_HANDLE_VALUE) {
        if (impl_->last_scan_tick != 0 && (now - impl_->last_scan_tick) < 1000) { out_state = {}; return false; }
        impl_->last_scan_tick = now;

        GUID hid_guid{};
        HidD_GetHidGuid(&hid_guid);
        HDEVINFO dev_info = SetupDiGetClassDevsW(&hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
        if (dev_info == INVALID_HANDLE_VALUE) { out_state = {}; return false; }

        SP_DEVICE_INTERFACE_DATA if_data{ sizeof(if_data) };
        for (DWORD idx = 0; SetupDiEnumDeviceInterfaces(dev_info, nullptr, &hid_guid, idx, &if_data); ++idx) {
            DWORD req_size = 0;
            SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, nullptr, 0, &req_size, nullptr);
            if (!req_size) continue;
            std::wstring detail_buf(req_size / sizeof(wchar_t) + 2, L'\0');
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            if (!SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, detail, req_size, nullptr, nullptr)) continue;

            bool can_write = true;
            HANDLE h = CreateFileW(detail->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            if (h == INVALID_HANDLE_VALUE) {
                can_write = false;
                h = CreateFileW(detail->DevicePath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
            }
            if (h == INVALID_HANDLE_VALUE) continue;

            HIDD_ATTRIBUTES attrs{ sizeof(attrs) };
            if (!HidD_GetAttributes(h, &attrs) || attrs.VendorID != kSonyVid || !is_dualsense_pid(attrs.ProductID)) { CloseHandle(h); continue; }

            PHIDP_PREPARSED_DATA prep = nullptr;
            HIDP_CAPS caps{};
            if (!HidD_GetPreparsedData(h, &prep) || HidP_GetCaps(prep, &caps) != HIDP_STATUS_SUCCESS) {
                if (prep) HidD_FreePreparsedData(prep); CloseHandle(h); continue;
            }
            HidD_FreePreparsedData(prep);

            if (!(caps.UsagePage == 0x01 && caps.Usage == 0x05 && caps.InputReportByteLength >= 10)) { CloseHandle(h); continue; }

            HidD_SetNumInputBuffers(h, 64);
            impl_->handle = h;
            impl_->read_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            impl_->read_ov = {}; impl_->read_ov.hEvent = impl_->read_event;
            impl_->read_pending = false;
            impl_->pid = attrs.ProductID; impl_->bt = is_bt_path(detail->DevicePath); impl_->writable = can_write;
            impl_->input_len = caps.InputReportByteLength; impl_->output_len = caps.OutputReportByteLength;
            impl_->cached_state = { true, impl_->bt, impl_->pid };

            if (impl_->bt) {
                const ULONG featLen = (caps.FeatureReportByteLength >= 2 && caps.FeatureReportByteLength <= 64) ? caps.FeatureReportByteLength : 41;
                std::array<uint8_t, 64> feat{}; feat[0] = 0x05;
                BOOL gfOk = HidD_GetFeature(h, feat.data(), featLen);
                bool fbOk = setFeedback(0, 0, 0, 90, 255);

            }
            break;
        }
        SetupDiDestroyDeviceInfoList(dev_info);
    }
    if (impl_->handle == INVALID_HANDLE_VALUE) { out_state = {}; return false; }

    const size_t read_cap = std::min<size_t>(impl_->read_buf.size(), std::max<size_t>(impl_->input_len ? impl_->input_len : 78, 78));
    auto processPacket = [&](const uint8_t* data, DWORD len) {
        if (!len) return;
        if (data[0] == 0x31 && len >= 12) {
            impl_->bt = true;
            parse_common_payload(data + 2, len - 2, impl_->cached_state);
        } else if (data[0] == 0x01) {
            if (len >= 64) { impl_->bt = false; parse_common_payload(data + 1, len - 1, impl_->cached_state); }
            else if (len >= 10) { impl_->bt = true; parse_bt_short_payload(data + 1, len - 1, impl_->cached_state); }
        }
    };

    for (int i = 0; i < 16; ++i) {
        if (!impl_->read_pending) {
            ResetEvent(impl_->read_event);
            impl_->read_ov = {}; impl_->read_ov.hEvent = impl_->read_event;
            DWORD bytes_read = 0;
            if (ReadFile(impl_->handle, impl_->read_buf.data(), static_cast<DWORD>(read_cap), &bytes_read, &impl_->read_ov)) {
                processPacket(impl_->read_buf.data(), bytes_read); continue;
            }
            if (GetLastError() == ERROR_IO_PENDING) impl_->read_pending = true;
            else { close(); out_state = {}; return false; }
        }
        if (impl_->read_pending) {
            if (WaitForSingleObject(impl_->read_event, 0) != WAIT_OBJECT_0) break;
            DWORD bytes_read = 0;
            BOOL ok = GetOverlappedResult(impl_->handle, &impl_->read_ov, &bytes_read, FALSE);
            impl_->read_pending = false;
            if (!ok) { close(); out_state = {}; return false; }
            processPacket(impl_->read_buf.data(), bytes_read);
        }
    }

    impl_->cached_state.connected = true;
    impl_->cached_state.is_bluetooth = impl_->bt;
    impl_->cached_state.pid = impl_->pid;
    out_state = impl_->cached_state;
    return true;
}

bool DualSenseHid::setFeedback(uint8_t motor_left, uint8_t motor_right, uint8_t led_r, uint8_t led_g, uint8_t led_b) {
    if (!impl_ || impl_->handle == INVALID_HANDLE_VALUE || !impl_->writable) return false;
    OVERLAPPED ov{}; HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr); ov.hEvent = ev;
    DWORD written = 0; BOOL ok = FALSE;

    if (!impl_->bt) {
        std::array<uint8_t, 48> pkt{};
        pkt[0] = 0x02; pkt[1] = 0xFF; pkt[2] = 0xFF; pkt[3] = motor_right; pkt[4] = motor_left;
        pkt[44] = led_r; pkt[45] = led_g; pkt[46] = led_b;
        ok = WriteFile(impl_->handle, pkt.data(), static_cast<DWORD>(pkt.size()), &written, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) ok = finishWrite(impl_->handle, ev, ov, written);
    } else {
        std::array<uint8_t, 547> pkt{}; const size_t outBytes = (impl_->output_len >= 78 && impl_->output_len <= 547) ? impl_->output_len : 78;
        pkt[0] = 0x31; pkt[1] = 0x02; pkt[2] = 0x03; pkt[3] = 0x04; pkt[4] = motor_right; pkt[5] = motor_left;
        pkt[45] = led_r; pkt[46] = led_g; pkt[47] = led_b;
        std::array<uint8_t, 75> crc_buf{}; crc_buf[0] = kBtOutTag;
        std::memcpy(crc_buf.data() + 1, pkt.data(), 74);
        uint32_t crc = crc32_ieee(crc_buf.data(), crc_buf.size());
        pkt[74] = crc & 0xFFu; pkt[75] = (crc >> 8) & 0xFFu; pkt[76] = (crc >> 16) & 0xFFu; pkt[77] = (crc >> 24) & 0xFFu;
        ok = WriteFile(impl_->handle, pkt.data(), static_cast<DWORD>(outBytes), &written, &ov);
        if (!ok && GetLastError() == ERROR_IO_PENDING) ok = finishWrite(impl_->handle, ev, ov, written);
    }
    if (ev) CloseHandle(ev);
    return ok != FALSE;
}
} // namespace n64_win
