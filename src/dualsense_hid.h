#pragma once

#include <cstdint>

namespace n64_win {

struct DualSenseState {
    bool connected = false;
    bool is_bluetooth = false;
    uint16_t pid = 0;

    float lx = 0.0f;
    float ly = 0.0f;
    float rx = 0.0f;
    float ry = 0.0f;

    float l2 = 0.0f;
    float r2 = 0.0f;

    uint8_t dpad = 8;

    bool square = false;
    bool cross = false;
    bool circle = false;
    bool triangle = false;
    bool l1 = false;
    bool r1 = false;
    bool l2_btn = false;
    bool r2_btn = false;
    bool create_btn = false;
    bool options_btn = false;
    bool l3 = false;
    bool r3 = false;
    bool ps_btn = false;
    bool touchpad_btn = false;
    bool mute_btn = false;

    float gyro_x = 0.0f;
    float gyro_y = 0.0f;
    float gyro_z = 0.0f;
    float accel_x = 0.0f;
    float accel_y = 0.0f;
    float accel_z = 0.0f;
};

class DualSenseHid {
public:
    DualSenseHid();
    ~DualSenseHid();

    DualSenseHid(const DualSenseHid&) = delete;
    DualSenseHid& operator=(const DualSenseHid&) = delete;

    bool poll(DualSenseState& out_state);
    bool setFeedback(uint8_t motor_left, uint8_t motor_right, uint8_t led_r = 0, uint8_t led_g = 90, uint8_t led_b = 255);
    void close();

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace n64_win