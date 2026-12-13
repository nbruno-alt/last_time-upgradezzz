#pragma once

#include <pebble.h>

// Full-screen night view shown while the watch detects sleep: the time and,
// in a box below it, how long you've been asleep. Hides itself on waking.
// Needs the Health API, so it does nothing on Pebbles without it (Aplite).

/** Adds the view on top of everything else. Call last in window load. */
void sleep_view_load(Window *window);
void sleep_view_unload(void);

/** Re-checks sleep state and redraws. Call every minute and on focus. */
void sleep_view_update(void);
