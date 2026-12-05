# Mission Control layout - what was measured and what is assumed

Source: one real macOS Mission Control frame (YouTube capture, 2559x1439), before/after, 4 windows.

Measured (AFTER frame, px):  App Store 1067x733 @ (330,104) | Safari 1121x737 @ (1415,180)
                             System Prefs 492x499 @ (24,854) | Finder 547x390 @ (1962,944)
- One common scale for all windows: 0.553 (Safari 0.553 x / 0.5525 y; the other three imply plausible originals).
- Gaps between neighbours: 18, 17 and 27 px (tight ones ~17.5 = 0.68% of width). Margins L/R 24/23 px.
- Window area: x 24..2535, y 104..1353 (Spaces bar above, Dock below).
- App Store 733 + 17 gap + System Prefs 499 = 1249 = the full area height -> the common scale is set by the
  tightest chain. The relation set (App Store left of Safari, App Store above Sys Prefs, Safari above Finder)
  is the one that allows the largest scale: exhaustive search over all 64 relation sets gives 0.552 (measured 0.553).
- Vertical positions match "original centre + symmetric push" to ~10 px; horizontal positions match
  "original centre clamped to the feasible range, pushed rightward" for App Store (4 px) and Safari (1 px).

NOT explained / provisional: Finder sat ~255 px further right than the model (nothing forced it);
System Preferences' original position was hidden, so its x cannot be checked. The per-axis placement
weights (x = 1.0 forward, y = 0.5 blend) are fitted to this single frame.

Reproduce the numbers:  python3 mc_measure.py

Animation (separate source): critically damped spring, response 0.25 s, settles in 0.4 s - taken from OmniWM's
reverse-engineering of Mission Control (third-party claim, not verified against Apple).

Layout selection (wincap.h, compute_layout): 1 window -> centred; 2-4 windows -> the measured relation model above;
5+ windows -> the ORIGINAL solver (push-apart + uniform fit, with pos_cache), identical to the first port (the
model was only measured with 4 windows and looked irregular beyond that). Change RELATION_MODEL_MAX_WINDOWS to
move the switch-over point.
