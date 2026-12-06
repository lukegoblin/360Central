#include "input.h"

#ifdef _XBOX
#include <xtl.h>
#elif defined(__XSDK__)
#include <cstring>
#include "xsdk/kernel.h"
#endif

namespace c360 {

InputFrame::InputFrame()
    : nav_up(false),
      nav_down(false),
      nav_left(false),
      nav_right(false),
      btn_a(false),
      btn_b(false),
      btn_x(false),
      btn_y(false),
      btn_lb(false),
      btn_rb(false),
      btn_lt(false),
      btn_rt(false),
      btn_start(false),
      btn_back(false),
      exit_chord(false) {}

ControllerInput::ControllerInput()
#if defined(_XBOX) || defined(__XSDK__)
    : prev_buttons_(0),
      prev_lt_(false),
      prev_rt_(false),
      hold_up_(0),
      hold_down_(0),
      hold_left_(0),
      hold_right_(0),
      hold_exit_chord_(0)
#endif
{}

bool ControllerInput::TickRepeat(bool held, int& counter) {
    if (!held) {
        counter = 0;
        return false;
    }
    ++counter;
    if (counter == 1) return true;
    // Initial 18-frame (~300ms) delay, then smooth repeat every 5 frames (~83ms)
    if (counter >= 18 && ((counter - 18) % 5) == 0) return true;
    return false;
}

InputFrame ControllerInput::Poll(u32 remote_buttons, u8 remote_lt, u8 remote_rt, int remote_lx, int remote_ly) {
    InputFrame f;

#if defined(_XBOX) || defined(__XSDK__)
    u32 combined_buttons = remote_buttons;
    bool cur_lt = (remote_lt >= 96);
    bool cur_rt = (remote_rt >= 96);
    bool stick_up = (remote_ly > 14000);
    bool stick_down = (remote_ly < -14000);
    bool stick_left = (remote_lx < -14000);
    bool stick_right = (remote_lx > 14000);

    const int kStickDeadzone = 14000;
    const u8  kTriggerThresh = 96;

#ifdef _XBOX
    for (DWORD port = 0; port < 4; ++port) {
        XINPUT_STATE st;
        ZeroMemory(&st, sizeof(st));
        if (XInputGetState(port, &st) == ERROR_SUCCESS) {
            combined_buttons |= st.Gamepad.wButtons;
            if (st.Gamepad.bLeftTrigger >= kTriggerThresh) cur_lt = true;
            if (st.Gamepad.bRightTrigger >= kTriggerThresh) cur_rt = true;
            if (st.Gamepad.sThumbLY >  kStickDeadzone) stick_up = true;
            if (st.Gamepad.sThumbLY < -kStickDeadzone) stick_down = true;
            if (st.Gamepad.sThumbLX < -kStickDeadzone) stick_left = true;
            if (st.Gamepad.sThumbLX >  kStickDeadzone) stick_right = true;
        }
    }
    const u32 kBtnDpadUp    = XINPUT_GAMEPAD_DPAD_UP;
    const u32 kBtnDpadDown  = XINPUT_GAMEPAD_DPAD_DOWN;
    const u32 kBtnDpadLeft  = XINPUT_GAMEPAD_DPAD_LEFT;
    const u32 kBtnDpadRight = XINPUT_GAMEPAD_DPAD_RIGHT;
    const u32 kBtnA         = XINPUT_GAMEPAD_A;
    const u32 kBtnB         = XINPUT_GAMEPAD_B;
    const u32 kBtnX         = XINPUT_GAMEPAD_X;
    const u32 kBtnY         = XINPUT_GAMEPAD_Y;
    const u32 kBtnLB        = XINPUT_GAMEPAD_LEFT_SHOULDER;
    const u32 kBtnRB        = XINPUT_GAMEPAD_RIGHT_SHOULDER;
    const u32 kBtnStart     = XINPUT_GAMEPAD_START;
    const u32 kBtnBack      = XINPUT_GAMEPAD_BACK;
#else
    for (uint32_t port = 0; port < 4; ++port) {
        INPUT_STATE st;
        std::memset(&st, 0, sizeof(st));
        if (XamInputGetState(port, 0, &st) == ERROR_SUCCESS) {
            combined_buttons |= st.gamepad.buttons;
            if (st.gamepad.left_trigger >= kTriggerThresh) cur_lt = true;
            if (st.gamepad.right_trigger >= kTriggerThresh) cur_rt = true;
            if (st.gamepad.thumb_ly >  kStickDeadzone) stick_up = true;
            if (st.gamepad.thumb_ly < -kStickDeadzone) stick_down = true;
            if (st.gamepad.thumb_lx < -kStickDeadzone) stick_left = true;
            if (st.gamepad.thumb_lx >  kStickDeadzone) stick_right = true;
        }
    }
    const u32 kBtnDpadUp    = INPUT_GAMEPAD_DPAD_UP;
    const u32 kBtnDpadDown  = INPUT_GAMEPAD_DPAD_DOWN;
    const u32 kBtnDpadLeft  = INPUT_GAMEPAD_DPAD_LEFT;
    const u32 kBtnDpadRight = INPUT_GAMEPAD_DPAD_RIGHT;
    const u32 kBtnA         = INPUT_GAMEPAD_A;
    const u32 kBtnB         = INPUT_GAMEPAD_B;
    const u32 kBtnX         = INPUT_GAMEPAD_X;
    const u32 kBtnY         = INPUT_GAMEPAD_Y;
    const u32 kBtnLB        = INPUT_GAMEPAD_LEFT_SHOULDER;
    const u32 kBtnRB        = INPUT_GAMEPAD_RIGHT_SHOULDER;
    const u32 kBtnStart     = INPUT_GAMEPAD_START;
    const u32 kBtnBack      = INPUT_GAMEPAD_BACK;
#endif

    u32 pressed = combined_buttons & ~prev_buttons_;
    prev_buttons_ = combined_buttons;

    bool raw_up    = ((combined_buttons & kBtnDpadUp) != 0)    || stick_up;
    bool raw_down  = ((combined_buttons & kBtnDpadDown) != 0)  || stick_down;
    bool raw_left  = ((combined_buttons & kBtnDpadLeft) != 0)  || stick_left;
    bool raw_right = ((combined_buttons & kBtnDpadRight) != 0) || stick_right;

    f.nav_up    = TickRepeat(raw_up, hold_up_);
    f.nav_down  = TickRepeat(raw_down, hold_down_);
    f.nav_left  = TickRepeat(raw_left, hold_left_);
    f.nav_right = TickRepeat(raw_right, hold_right_);

    f.btn_a     = (pressed & kBtnA) != 0;
    f.btn_b     = (pressed & kBtnB) != 0;
    f.btn_x     = (pressed & kBtnX) != 0;
    f.btn_y     = (pressed & kBtnY) != 0;
    f.btn_lb    = (pressed & kBtnLB) != 0;
    f.btn_rb    = (pressed & kBtnRB) != 0;
    f.btn_start = (pressed & kBtnStart) != 0;
    f.btn_back  = (pressed & kBtnBack) != 0;

    f.btn_lt = cur_lt && !prev_lt_;
    f.btn_rt = cur_rt && !prev_rt_;
    prev_lt_ = cur_lt;
    prev_rt_ = cur_rt;

    bool raw_exit = ((combined_buttons & kBtnStart) != 0) &&
                    ((combined_buttons & kBtnBack) != 0);
    if (raw_exit) {
        ++hold_exit_chord_;
        f.exit_chord = (hold_exit_chord_ >= 20); // ~0.33s deliberate hold prevents accidental exits
    } else {
        hold_exit_chord_ = 0;
        f.exit_chord = false;
    }
#else
    (void)remote_buttons;
    (void)remote_lt;
    (void)remote_rt;
    (void)remote_lx;
    (void)remote_ly;
#endif

    return f;
}

void ControllerInput::PollSilent() {
#if defined(_XBOX) || defined(__XSDK__)
    (void)Poll();
    hold_up_ = 0;
    hold_down_ = 0;
    hold_left_ = 0;
    hold_right_ = 0;
    hold_exit_chord_ = 0;
#endif
}

} // namespace c360
