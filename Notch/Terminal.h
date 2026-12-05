#pragma once
// Terminal.h -- the "Terminal" tile: the assistant as a conversation, in the look of Messages on macOS.
//
//   * Pull the notch down to the selector, pick "Terminal", let go: a chat window opens out of the circle. Type, press Enter:
//     your message is a blue bubble, the answer comes back as a grey one after a short "typing..." moment. Same engine as Alt+L.
//   * Traffic lights top-left, like every other window of the notch: red = close, yellow = tuck into the notch, green = bigger / smaller.
//   * Drag the window (by its header) towards the notch: the closer it gets, the more it is pulled in and squeezed (a blob), until
//     it is the little black capsule with the orb in it. Let go while it is squeezed and it stays there (the assistant keeps
//     running); pull it back out and it simply opens again. The yellow light does the same thing in one click.
//   * Click the orb: the conversation grows back out of the notch. Right-click it: Open / Dismiss.
//   * Black when Windows is dark, white when Windows is light (follows the system, checked live). The half-moon button in the
//     header overrides it for THIS app only: Auto -> Light -> Dark (kept in settings.ini, [terminal] theme).
//   * Esc closes the window while it has focus.
//
// Self-contained, same contract as Apps / Spaces: Overlay calls open() / tick() / onEscape() / keepOnTop() / animating() /
// shutdown(), gives it ONE function that turns a request into an answer (setHandler), tells it when the notch itself is open
// (setSuppressed: the orb steps aside) and asks orbContains() so the notch's hover does not swallow a click on the orb.
// The orb is a second tiny window (not drawn by the notch renderer), so it needs nothing from Renderer.

#include <windows.h>
#include <d2d1.h>
#include <d2d1helper.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <ctime>
#include <functional>
#include <string>
#include <vector>
#include "Pull.h"          // pull::Spring, pull::Box
#include "PullIcon.h"

namespace termdock { constexpr float W = 56.0f, H = 26.0f; }   // the resting size of the REAL notch while the assistant lives in it

class Terminal {
public:
    using Handler = std::function<std::wstring(const std::wstring&)>;   // request text -> answer text
    ~Terminal() { shutdown(); }

    void setHandler(Handler h) { handler_ = std::move(h); }
    // An answer that takes a while (Developer mode: Claude). Called first for every request; returning true means "I have it": the
    // chat shows the typing dots and the answer arrives later through reply(). Returning false falls through to the Handler.
    using AsyncHandler = std::function<bool(const std::wstring&)>;
    void setAsyncHandler(AsyncHandler h) { async_ = std::move(h); }
    void reply(const std::wstring& text, bool done);   // UI thread. The answer so far (done=false) or in full (done=true); the bubble grows as it arrives
    void setOnClear(std::function<void()> f) { onClear_ = std::move(f); }   // the user typed "clear": start over
    bool waiting() const { return asyncWait_; }
    void open(int centreX, int centreY);      // from the pull tile: screen coords of where the circle was let go
    void close();                             // closes completely (the orb goes too)
    void dock();                              // squeeze into the notch as the orb
    bool isOpen() const { return state_ == State::Open; }
    bool isDocked() const { return state_ == State::Docked; }
    bool animating() const;
    void tick(double dt);
    bool onEscape();                          // true if Esc was used up here
    void keepOnTop();
    void shutdown();

    void openFromNotch() { if (state_ == State::Docked) openFromDot(); }      // the orb in the notch was clicked
    void setOnDocked(std::function<void()> f) { onDocked_ = std::move(f); }   // the chat has flown into the notch (Overlay opens the notch for a moment)
    bool dragging() const { return dragging_; }                // the window is being carried (the notch must not react to the cursor)
                      // docked orb (or its click zone) under this screen point

private:
    enum class State { Hidden, Open, Docking, Closing, Docked };
    struct Msg { bool user; std::wstring text; double born; time_t when; };
    struct Surf {
        HDC dc = nullptr; HBITMAP bm = nullptr; HGDIOBJ old = nullptr; void* bits = nullptr; int w = 0, h = 0;
        Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> rt;
        Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> br;
        Microsoft::WRL::ComPtr<ID2D1Layer> shapeLayer, orbLayer;
        bool init(ID2D1Factory* f, int w, int h);
        void release();
    };
    struct Pal { D2D1_COLOR_F win, line, text, sec, other, field, fieldLine, chip; bool dark; };

    static LRESULT CALLBACK WndProcStatic(HWND, UINT, WPARAM, LPARAM);
    LRESULT wndProc(HWND, UINT, WPARAM, LPARAM);
    bool ensureWindows();
    bool initD2D();
    void renderMain();
    void presentMain();
    void openFromDot();
    void focusMain();
    void send();
    void sendText(const std::wstring& text);
    void addMsg(bool user, const std::wstring& text);
    void paste();
    void applyDragSqueeze();
    void toggleSize();
    void cycleTheme();
    void refreshTheme(bool force);
    Pal palette() const;
    float pw() const;
    float ph() const;
    int winW() const;
    int winH() const;
    POINT notchPoint() const;                 // screen coords of the capsule's centre
    float textWidth(IDWriteTextFormat* fmt, const std::wstring& s) const;
    void drawOrb(ID2D1RenderTarget* rt, Surf& s, float cx, float cy, float r, double time, float alpha);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> squircleGeo(float l, float t, float r, float b, float radius);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> bubbleGeo(float x, float y, float w, float h, bool mine, bool tail);

    Handler handler_;
    AsyncHandler async_;
    std::function<void()> onClear_;
    bool asyncWait_ = false;                  // an async answer is on its way (typing dots until the first text, new requests wait)
    int  liveIdx_ = -1;                       // the message that async answer is growing in
    State state_ = State::Hidden;
    HWND hwnd_ = nullptr;
    POINT pos_{ 0, 0 };                       // where the window actually is (follows basePos_ and the squeeze)
    POINT basePos_{ 0, 0 };                   // where the window is when fully open
    POINT blobC_{ 0, 0 };                     // screen centre of the blob the window squeezes into / grows out of
    float blobW_ = 48, blobH_ = 26;
    bool  dockBlob_ = true;                   // true: the capsule (with orb); false: a plain round blob (tile circle / closing)
    pull::Spring sq_, fly_, sendT_;
    float blobFade_ = 0.0f;                   // >0 right after docking: the blob melts away while the notch opens under it
    std::function<void()> onDocked_;
    D2D1_POINT_2F grab_{ 0, 0 };              // window-local point the window shrinks towards (where it is held / the yellow light)
    bool dirty_ = true;

    std::vector<Msg> msgs_;
    std::vector<std::wstring> history_;
    int   histPos_ = -1;
    std::wstring input_;
    bool  pending_ = false;                   // the answer is "being typed"
    std::wstring pendingText_;
    double pendingDue_ = 0;
    float scroll_ = 0, contentH_ = 0, viewH_ = 0;
    bool  caret_ = true;
    double caretT_ = 0, clock_ = 0, orbRedraw_ = 0, themePoll_ = 0;

    bool  dragging_ = false, lightsHot_ = false, themeHot_ = false, sendHot_ = false;
    int   chipHot_ = -1;
    POINT dragOff_{ 0, 0 };

    bool  large_ = false;
    int   themeMode_ = 0;                     // 0 auto, 1 light, 2 dark
    bool  sysDark_ = true;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dw_;
    Microsoft::WRL::ComPtr<IDWriteTextFormat> fName_, fBody_, fInput_, fSmall_, fStamp_, fTitle_, fChip_;
    Surf main_;
    bool classReg_ = false, d2dOk_ = false, prefsLoaded_ = false;
};
