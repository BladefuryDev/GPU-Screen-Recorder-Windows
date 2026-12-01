// The on-screen status indicator, ShadowPlay style: a small icon in a corner of
// the recorded monitor.
//   Instant Replay running   the ring (the app icon without its dot)
//   recording                the ring with the green dot (the app icon)
//   neither                  nothing
//
// A tiny layered window: always on top, click-through, never activated, and
// excluded from screen capture (WDA_EXCLUDEFROMCAPTURE), so it never shows up
// in replays or recordings. It can't appear over old exclusive-fullscreen games
// (borderless and flip-model fullscreen are fine).
#pragma once

#include "config.h"
#include "util.h"

namespace gsr {

enum class OverlayState { Hidden, Replay, Recording };

class StatusOverlay {
public:
    ~StatusOverlay();

    // Shows |state| on |monitor| (the one being recorded) with the corner and
    // offsets from |config|; hides it for Hidden or when the indicator is off.
    // Cheap when nothing changed, so it can run on a timer to follow monitor,
    // resolution and DPI changes and stay above other topmost windows.
    void update(HINSTANCE instance, OverlayState state, HMONITOR monitor, const Config &config);
    void destroy();

private:
    void redraw(int size, OverlayState state);

    HWND hwnd_ = nullptr;
    OverlayState drawn_state_ = OverlayState::Hidden;
    int drawn_size_ = 0;
    RECT placed_ = {};
    bool visible_ = false;
};

} // namespace gsr
