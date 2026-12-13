#include "weather.h"
#include "font.h"
#include "log.h"
#include "moon.h"
#include "settings.h"
#include "time.h"

#include <limits.h>

#define WEATHER_CACHE_KEY 1
#define WEATHER_REQUEST_TIMEOUT_SECONDS 30

static TextLayer *s_high_layer;
static TextLayer *s_temperature_layer;
static TextLayer *s_low_layer;
#ifdef DEBUG
static TextLayer *s_weather_updated_layer;
#endif

static char s_condition_buffer[20] = "--";
static int32_t s_weather_code = -1;
static int32_t s_moon_phase = -1;
static int32_t s_temperature_f = INT32_MIN;
static int32_t s_high_f = INT32_MIN;
static int32_t s_low_f = INT32_MIN;
static time_t s_weather_updated_at = 0;
int32_t weather_sunrise = 0;
int32_t weather_sunset = 0;
static bool s_weather_request_in_progress = false;
static time_t s_weather_request_started_at = 0;

static bool weather_cache_load(WeatherCache *cache);

void weather_set_request_in_progress(bool in_progress) {
    s_weather_request_in_progress = in_progress;
    s_weather_request_started_at = in_progress ? time(NULL) : 0;
}

static bool weather_request_has_timed_out(void) {
    if (!s_weather_request_in_progress) {
        return false;
    }

    double age_seconds = difftime(time(NULL), s_weather_request_started_at);
    if (age_seconds < WEATHER_REQUEST_TIMEOUT_SECONDS) {
        return false;
    }

    LOG_WARN("Weather request timed out after %d seconds.", WEATHER_REQUEST_TIMEOUT_SECONDS);
    weather_set_request_in_progress(false);
    return true;
}

static int32_t weather_convert_f_to_c(int32_t temperature_f) {
    int32_t scaled = (temperature_f - 32) * 5;
    if (scaled >= 0) {
        return (scaled + 4) / 9;
    }

    return (scaled - 4) / 9;
}

static int32_t weather_display_temp(int32_t temperature_f) {
    return app_settings.temperature[0] == 'c' ? weather_convert_f_to_c(temperature_f) : temperature_f;
}

// Current temperature in the large font, with today's high above it and low below it.
void weather_refresh_temperature(void) {
    if (!s_temperature_layer) {
        return;
    }

    static char temp_buffer[8] = "--";
    static char high_buffer[8];
    static char low_buffer[8];

    if (s_temperature_f != INT32_MIN) {
        snprintf(temp_buffer, sizeof(temp_buffer), "%d°", (int)weather_display_temp(s_temperature_f));
    } else {
        snprintf(temp_buffer, sizeof(temp_buffer), "%s", "--");
    }
    text_layer_set_text(s_temperature_layer, temp_buffer);

    const bool have_range = s_high_f != INT32_MIN && s_low_f != INT32_MIN;
    if (have_range) {
        snprintf(high_buffer, sizeof(high_buffer), "H %d°", (int)weather_display_temp(s_high_f));
        snprintf(low_buffer, sizeof(low_buffer), "L %d°", (int)weather_display_temp(s_low_f));
        text_layer_set_text(s_high_layer, high_buffer);
        text_layer_set_text(s_low_layer, low_buffer);
    }
    layer_set_hidden(text_layer_get_layer(s_high_layer), !have_range);
    layer_set_hidden(text_layer_get_layer(s_low_layer), !have_range);
}

// This is for the weather updated timestamp. Only shown in debug mode.
#ifdef DEBUG
static void weather_refresh_updated_at(void) {
    if (!s_weather_updated_layer) {
        return;
    }

    static char buffer[16];
    size_t buffer_size = sizeof(buffer);
    if (s_weather_updated_at == 0) {
        snprintf(buffer, buffer_size, "%s", "--:--");
        return;
    }

    struct tm *updated_time = localtime(&s_weather_updated_at);

    if (clock_is_24h_style()) {
        strftime(buffer, buffer_size, "%H:%M", updated_time);
    } else {
        strftime(buffer, buffer_size, "%I:%M", updated_time);
    }

    text_layer_set_text(s_weather_updated_layer, buffer);
}
#endif

bool weather_cache_load(WeatherCache *cache) {
    if (!persist_exists(WEATHER_CACHE_KEY)) {
        return false;
    }

    int bytes = persist_read_data(WEATHER_CACHE_KEY, cache, sizeof(*cache));
    return bytes == (int)sizeof(*cache);
}

bool weather_cache_is_valid(const WeatherCache *cache) {
    time_t now = time(NULL);
    int32_t ttl_seconds = (int32_t)app_settings.weather_update_interval * 60;
    double age_seconds = difftime(now, cache->timestamp);
    if (age_seconds < 0) {
        LOG_WARN("Weather cache timestamp is in the future. Invalidating.");
        return false;
    }

    return age_seconds < ttl_seconds;
}

void weather_cache_save(int32_t temperature_f, const char *condition, int32_t weather_code, int32_t sunrise,
                        int32_t sunset, int32_t moon_phase, int32_t high_f, int32_t low_f) {
    WeatherCache cache = {
        .temperature_f = temperature_f,
        .timestamp = time(NULL),
        .weather_code = weather_code,
        .sunrise = sunrise,
        .sunset = sunset,
        .moon_phase = moon_phase,
        .high_f = high_f,
        .low_f = low_f,
    };
    snprintf(cache.condition, sizeof(cache.condition), "%s", condition);
    persist_write_data(WEATHER_CACHE_KEY, &cache, sizeof(cache));
    s_weather_updated_at = cache.timestamp;
}

/**
 * Check if weather is cached and valid, then apply to static buffers.
 */
bool weather_load_and_apply_cache(void) {
    WeatherCache cache;
    if (!weather_cache_load(&cache) || !weather_cache_is_valid(&cache)) {
        LOG_DEBUG("weather cache is not valid");
        s_weather_updated_at = 0;
        return false;
    }

    s_temperature_f = cache.temperature_f;
    s_high_f = cache.high_f;
    s_low_f = cache.low_f;
    snprintf(s_condition_buffer, sizeof(s_condition_buffer), "%s", cache.condition);
    s_weather_code = cache.weather_code;
    weather_sunrise = cache.sunrise;
    weather_sunset = cache.sunset;
    s_moon_phase = cache.moon_phase;
    s_weather_updated_at = cache.timestamp;
    return true;
}

/**
 * Use app_message to send a request to get the weather from the JS side of things.
 */
void weather_send_request(void) {
    DictionaryIterator *iter;
    AppMessageResult result = app_message_outbox_begin(&iter);

    if (result != APP_MSG_OK) {
        LOG_ERROR("Outbox begin failed: %d", (int)result);
        return;
    }

    dict_write_uint8(iter, 0, 0);

    result = app_message_outbox_send();
    if (result != APP_MSG_OK) {
        LOG_ERROR("Outbox send failed: %d", (int)result);
        return;
    }

    weather_set_request_in_progress(true);
}

static void weather_request_if_needed(void) {
    WeatherCache cache;
    bool cache_valid = weather_cache_load(&cache) && weather_cache_is_valid(&cache);

    if (cache_valid) {
        LOG_DEBUG("Weather cache is valid. Skipping weather request.");
        return;
    }

    if (s_weather_request_in_progress && !weather_request_has_timed_out()) {
        LOG_DEBUG("Weather cache is invalid, but a request is already in progress.");
        return;
    }

    LOG_DEBUG("Weather cache is invalid. Sending weather request.");
    weather_send_request();
}

bool weather_is_night(void) {
    LOG_DEBUG("now: %d, sunrise: %d, sunset: %d", (int)time(NULL), (int)weather_sunrise, (int)weather_sunset);
    // We only show sunrise/sunset times in the future, so it
    // should always be night when the next sunrise is before the next sunset.
    return weather_sunrise < weather_sunset;
}

// NOTE: See weatherCodeToText in index.js for descriptions.
char *weather_get_condition_icon(void) {
    switch (s_weather_code) {
    case 0:
    case 1: // Clear.
        return weather_is_night() ? "" : "";
    case 2:
    case 3: // Overcast.
        return weather_is_night() ? "" : "";
    case 45:
    case 48: // Fog.
        return weather_is_night() ? "" : "";
    case 51:
    case 53:
    case 55:
    case 61:
    case 63:
    case 65:
    case 80:
    case 81:
    case 82: // Rain.
        return weather_is_night() ? "" : "";
    case 56:
    case 57:
    case 66:
    case 67: // Rain/snow mix.
        return weather_is_night() ? "" : "";
    case 71:
    case 73:
    case 75:
    case 77:
    case 85:
    case 86:
        return weather_is_night() ? "" : "";
    case 95: // Thunderstorm.
        return weather_is_night() ? "" : "";
    case 96:
    case 97:
    case 98:
    case 99: // Hail storm.
        return weather_is_night() ? "" : "";
    default: // Clear (should never occur).
        return weather_is_night() ? "" : "";
    }
}

void weather_inbox_received_callback(DictionaryIterator *iterator, void *context) {
    Tuple *error_tuple = dict_find(iterator, MESSAGE_KEY_error);
    if (error_tuple) {
        LOG_ERROR("Weather request failed on phone: %ld", (long)error_tuple->value->int32);
        weather_set_request_in_progress(false);
        return;
    }

    Tuple *temp_tuple = dict_find(iterator, MESSAGE_KEY_temperature_f);
    Tuple *condition_tuple = dict_find(iterator, MESSAGE_KEY_condition);
    Tuple *weather_code_tuple = dict_find(iterator, MESSAGE_KEY_weather_code);
    Tuple *sunrise_tuple = dict_find(iterator, MESSAGE_KEY_sunrise);
    Tuple *sunset_tuple = dict_find(iterator, MESSAGE_KEY_sunset);
    Tuple *moon_phase_tuple = dict_find(iterator, MESSAGE_KEY_moon_phase);
    Tuple *high_tuple = dict_find(iterator, MESSAGE_KEY_high_f);
    Tuple *low_tuple = dict_find(iterator, MESSAGE_KEY_low_f);

    s_temperature_f = temp_tuple->value->int32;
    snprintf(s_condition_buffer, sizeof(s_condition_buffer), "%s", condition_tuple->value->cstring);
    s_weather_code = weather_code_tuple->value->int32;
    weather_sunrise = sunrise_tuple->value->int32;
    weather_sunset = sunset_tuple->value->int32;
    s_moon_phase = moon_phase_tuple->value->int32;
    s_high_f = high_tuple ? high_tuple->value->int32 : INT32_MIN;
    s_low_f = low_tuple ? low_tuple->value->int32 : INT32_MIN;
    time_update_sunrise((time_t)weather_sunrise);
    time_update_sunset((time_t)weather_sunset);
    moon_update(s_moon_phase);

    weather_refresh_temperature();

    weather_cache_save(temp_tuple->value->int32, condition_tuple->value->cstring, s_weather_code, weather_sunrise,
                       weather_sunset, s_moon_phase, s_high_f, s_low_f);
#ifdef DEBUG
    weather_refresh_updated_at();
#endif
    weather_set_request_in_progress(false);
}

void weather_load(Window *window) {
    weather_load_and_apply_cache();
    time_update_sunrise((time_t)weather_sunrise);
    time_update_sunset((time_t)weather_sunset);
    moon_update(s_moon_phase);
    Layer *window_layer = window_get_root_layer(window);
#ifdef DEBUG
    GRect bounds = layer_get_bounds(window_layer);
#endif
    // Top-left stack: high, current temperature (large), low. Positions put the
    // glyphs' ink where we want it inside the space above the time.
#if defined(PBL_PLATFORM_EMERY)
    const int high_y = 1, temp_y = 12, low_y = 59;
    const int hilo_h = 18, temp_h = 52, temp_w = 110;
#else
    const int high_y = -1, temp_y = 9, low_y = 41;
    const int hilo_h = 13, temp_h = 32, temp_w = 80;
#endif

    s_high_layer = text_layer_create(GRect(PADDING_X, high_y, temp_w, hilo_h));
    s_temperature_layer = text_layer_create(GRect(PADDING_X, temp_y, temp_w, temp_h));
    s_low_layer = text_layer_create(GRect(PADDING_X, low_y, temp_w, hilo_h));
    TextLayer *layers[] = {s_high_layer, s_temperature_layer, s_low_layer};
    for (unsigned i = 0; i < ARRAY_LENGTH(layers); i++) {
        text_layer_set_font(layers[i], layers[i] == s_temperature_layer ? s_font_temperature : s_font_weather_hilo);
        text_layer_set_text_color(layers[i], app_settings.text_color);
        text_layer_set_background_color(layers[i], GColorClear);
        text_layer_set_text_alignment(layers[i], GTextAlignmentLeft);
        layer_add_child(window_layer, text_layer_get_layer(layers[i]));
    }
    weather_refresh_temperature();

#ifdef DEBUG
    // In debug mode, render a timestamp of the last time the weather was updated.
    s_weather_updated_layer = text_layer_create(GRect(bounds.size.w / 2, low_y, bounds.size.w / 2, 20));
    text_layer_set_font(s_weather_updated_layer, s_font_primary_small);
    text_layer_set_text_color(s_weather_updated_layer, app_settings.text_color);
    text_layer_set_background_color(s_weather_updated_layer, GColorClear);
    layer_add_child(window_layer, text_layer_get_layer(s_weather_updated_layer));
    weather_refresh_updated_at();
#endif
}

void weather_unload(void) {
    text_layer_destroy(s_high_layer);
    text_layer_destroy(s_temperature_layer);
    text_layer_destroy(s_low_layer);
#ifdef DEBUG
    text_layer_destroy(s_weather_updated_layer);
    s_weather_updated_layer = NULL;
#endif
    s_high_layer = NULL;
    s_temperature_layer = NULL;
    s_low_layer = NULL;
}

void weather_tick_handler(void) {
    weather_request_if_needed();
}
