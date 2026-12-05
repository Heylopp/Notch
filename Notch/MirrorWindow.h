#pragma once
// MirrorWindow.h -- the phone's screen as its own window. It has two states:
//
//   ATTACHED  held by the top edge of the screen (like the notch): always on top, its top touches the screen edge,
//             small concave flares where it meets the edge. It can slide left and right anywhere along the top and stays
//             attached. Pull it DOWN and it stretches on a liquid neck that thins as you pull (rubber band); past a
//             threshold the neck pinches off, the edge snaps back as a little bulb and the phone springs after your
//             cursor.
//   DETACHED  an ordinary window with a z-order (no longer always-on-top; clicking it raises it). Drag it back toward
//             the top of any screen: the edge reaches for it with a neck that grows as you get closer, the phone is
//             drawn being drawn up, and once it touches (or you let go close enough) it snaps back with a spring.
//
// Other input: grab ANY edge or corner to resize (aspect kept), double-click the detached picture to send it to the top,
// right-click closes the view (the phone keeps mirroring). Mouse handling is polled from tick() like the rest of the app.
#include <windows.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

class MirrorWindow {
public:
    struct Events {
        std::function<void()> onClose;                // right-click
        std::function<void(double scale)> onScale;    // after a resize
        std::function<void(bool attached)> onAttached;   // true: snapped to the top edge, false: pulled free
    };

    MirrorWindow();
    ~MirrorWindow();
    bool create(HINSTANCE hi, Events ev);
    void destroy();

    // The pixels are shared with the decoder and never modified, so this copies nothing. Call from the UI thread.
    void setPicture(std::shared_ptr<const std::vector<uint8_t>> bgra, int w, int h, uint64_t seq);
    void setLook(float cornerFrac, float notchW, float notchH);          // see MirrorLook.h (fractions of the screen width)
    // Appears hanging from the top edge of the screen `outer` is on. fromW x fromH (> 0) = the size of the notch it opens
    // out of: the picture is revealed by a growing rounded clip (no fade); 0 = appears at full size at once.
    void showAttached(const RECT& outer, double scale, int fromW = 0, int fromH = 0);
    void hide();
    bool visible() const;
    bool attached() const;
    bool busy() const;                                                    // being dragged, pulled or resized right now
    double scale() const;                                                 // live size (changes while resizing)
    RECT phoneRect() const;                                               // where the phone's body is (screen px)
    void tick();                                                          // poll the mouse, animate, redraw if needed

private:
    struct Impl;
    std::unique_ptr<Impl> p_;
};
