#include "bluetooth.h"
#include "battery.h"
#include "health.h"
#include "log.h"
#include "pebble.h"
#include "settings.h"
#include "time.h"

static TextLayer *s_bluetooth_layer_icon;
static bool s_bluetooth_connected = false;

static void bluetooth_update_icon(void) {
    if (!s_bluetooth_layer_icon) {
        return;
    }

    text_layer_set_text_color(s_bluetooth_layer_icon, app_settings.text_color);
    text_layer_set_text(s_bluetooth_layer_icon,
                        s_bluetooth_connected ? ICON_BLUETOOTH_CONNECTED : ICON_BLUETOOTH_DISCONNECTED);
}

static void bluetooth_connection_handler(bool connected) {
    // Vibrate on connect/disconnect.
    if (app_settings.vibrate_disconnect && connected != s_bluetooth_connected && !quiet_time_is_active()) {
        vibes_short_pulse();
    }

    s_bluetooth_connected = connected;
    bluetooth_update_icon();
    LOG_DEBUG("bluetooth_connection_handler: %d", connected);
}

void bluetooth_refresh_connected_state(void) {

    s_bluetooth_connected = connection_service_peek_pebble_app_connection();
}

void bluetooth_init(void) {
    bluetooth_refresh_connected_state();
    connection_service_subscribe((ConnectionHandlers){.pebble_app_connection_handler = bluetooth_connection_handler});
}

void bluetooth_deinit(void) {
    connection_service_unsubscribe();
}

// Sits in the Quiet Time row, just right of the Quiet Time text.
// WARNING: Must be called after time loads.
void bluetooth_load(Window *window) {
    Layer *window_layer = window_get_root_layer(window);
    GRect slot = time_quiet_status_slot();

    s_bluetooth_layer_icon =
        font_render_icon_small(window_layer, ICON_BLUETOOTH_CONNECTED, slot.origin.x, slot.origin.y, false, false);
    text_layer_set_text_color(s_bluetooth_layer_icon, app_settings.text_color);

    // Vertically center against the Quiet Time icon.
    GRect frame = layer_get_frame(text_layer_get_layer(s_bluetooth_layer_icon));
    frame.origin.y = slot.origin.y + (slot.size.h - frame.size.h) / 2;
    layer_set_frame(text_layer_get_layer(s_bluetooth_layer_icon), frame);

    // Refresh state in case the initial peek happened before the service was ready.
    bluetooth_refresh_connected_state();
    bluetooth_update_icon();
}

void bluetooth_unload(void) {
    text_layer_destroy(s_bluetooth_layer_icon);
    s_bluetooth_layer_icon = NULL;
}
