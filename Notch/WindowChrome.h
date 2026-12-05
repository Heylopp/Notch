#pragma once
// WindowChrome.h -- "Mac-style windows": traffic-light buttons (LEFT) + squircle corners on EVERY application window.
//
// Nothing is injected into another process and the app's window is never touched. The look is a COVER on top of the native min / max /
// close buttons at the window's top-right corner (exactly their rectangle, in the title bar's own colour) with three macOS-style lights
// on it: red = close, yellow = minimise, green = maximise / restore. A deco overlay draws a faint hairline around squircle corners.
// Full-screen windows (F11, video) get no plate, no clip and are never moved. A window whose app owns its own region, or that
// puts itself back every time it is moved, is left completely alone (native buttons stay).
//
// Following a dragged window is a separate, tiny path (follow()): two cheap calls and one batched move of both overlays.
//
// Runs on its own thread (like Mission Control / Reminders): windowchrome_run() is the thread body. The set_* functions
// persist the choice to settings.ini and may be called from any thread.

#include <windows.h>

int  windowchrome_run(HINSTANCE hi);        // thread body: own window + message loop
void windowchrome_shutdown();               // gives every window back (regions cleared, overlays destroyed); call before exit

bool windowchrome_master();                 // the "Mac-style windows" switch
bool windowchrome_buttons();                // traffic-light buttons (only matters while the master is on)
bool windowchrome_squircle();               // squircle corners (only matters while the master is on)
void windowchrome_set_master(bool on);
void windowchrome_set_buttons(bool on);
void windowchrome_set_squircle(bool on);
