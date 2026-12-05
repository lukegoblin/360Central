#include "input.h"

#ifdef _XBOX
#include <xtl.h>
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
#ifdef _XBOX
    : prev_buttons_(0),
      prev_lt_(false),
      prev_rt_(false),
      hold_up_(0),
      hold_down_(0),
      hold_left_(0),
      hold_right_(0)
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

InputFrame ControllerInput::Poll() {
    InputFrame f;

#ifdef _XBOX
    u32 combined_buttons = 0;
    bool cur_lt = false;
    bool cur_rt = false;
    bool stick_up = false;
    bool stick_down = false;
    bool stick_left = false;
    bool stick_right = false;

    const int kStickDeadzone = 14000;
    const u8  kTriggerThresh = 96;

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

    u32 pressed = combined_buttons & ~prev_buttons_;
    prev_buttons_ = combined_buttons;

    bool raw_up    = ((combined_buttons & XINPUT_GAMEPAD_DPAD_UP) != 0)    || stick_up;
    bool raw_down  = ((combined_buttons & XINPUT_GAMEPAD_DPAD_DOWN) != 0)  || stick_down;
    bool raw_left  = ((combined_buttons & XINPUT_GAMEPAD_DPAD_LEFT) != 0)  || stick_left;
    bool raw_right = ((combined_buttons & XINPUT_GAMEPAD_DPAD_RIGHT) != 0) || stick_right;

    f.nav_up    = TickRepeat(raw_up, hold_up_);
    f.nav_down  = TickRepeat(raw_down, hold_down_);
    f.nav_left  = TickRepeat(raw_left, hold_left_);
    f.nav_right = TickRepeat(raw_right, hold_right_);

    f.btn_a     = (pressed & XINPUT_GAMEPAD_A) != 0;
    f.btn_b     = (pressed & XINPUT_GAMEPAD_B) != 0;
    f.btn_x     = (pressed & XINPUT_GAMEPAD_X) != 0;
    f.btn_y     = (pressed & XINPUT_GAMEPAD_Y) != 0;
    f.btn_lb    = (pressed & XINPUT_GAMEPAD_LEFT_SHOULDER) != 0;
    f.btn_rb    = (pressed & XINPUT_GAMEPAD_RIGHT_SHOULDER) != 0;
    f.btn_start = (pressed & XINPUT_GAMEPAD_START) != 0;
    f.btn_back  = (pressed & XINPUT_GAMEPAD_BACK) != 0;

    f.btn_lt = cur_lt && !prev_lt_;
    f.btn_rt = cur_rt && !prev_rt_;
    prev_lt_ = cur_lt;
    prev_rt_ = cur_rt;

    f.exit_chord = ((combined_buttons & XINPUT_GAMEPAD_START) != 0) &&
                   ((combined_buttons & XINPUT_GAMEPAD_BACK) != 0);
#endif

    return f;
}

} // namespace c360
