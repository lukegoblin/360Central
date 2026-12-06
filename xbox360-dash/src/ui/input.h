#ifndef C360_UI_INPUT_H
#define C360_UI_INPUT_H

#include "core/config.h"

namespace c360 {

struct InputFrame {
    // Directional navigation (with smooth hold-repeat)
    bool nav_up;
    bool nav_down;
    bool nav_left;
    bool nav_right;

    // Edge-triggered button presses
    bool btn_a;       // Launch / Confirm
    bool btn_b;       // Back / Close
    bool btn_x;       // Game Details Sheet
    bool btn_y;       // Search / OSK
    bool btn_lb;      // Previous Category Tab
    bool btn_rb;      // Next Category Tab
    bool btn_lt;      // Previous Alphabetical Letter Jump
    bool btn_rt;      // Next Alphabetical Letter Jump
    bool btn_start;   // Secondary confirm / Favorite
    bool btn_back;    // Quick Menu

    // Held chord for safe exit back to system dashboard
    bool exit_chord;

    InputFrame();
};

class ControllerInput {
public:
    ControllerInput();

    // Polls controllers 0..3 via XInput on Xbox 360, optionally merging a PC Bluetooth controller packet
    InputFrame Poll(u32 remote_buttons = 0, u8 remote_lt = 0, u8 remote_rt = 0, int remote_lx = 0, int remote_ly = 0);

    // Syncs button state without emitting edge triggers (prevents phantom presses after Guide/Keyboard closes)
    void PollSilent();

private:
#if defined(_XBOX) || defined(__XSDK__)
    u32 prev_buttons_;
    bool prev_lt_;
    bool prev_rt_;
    int hold_up_;
    int hold_down_;
    int hold_left_;
    int hold_right_;
    int hold_exit_chord_;
#endif

    static bool TickRepeat(bool held, int& counter);
};

} // namespace c360

#endif // C360_UI_INPUT_H
