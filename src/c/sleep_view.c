#include "sleep_view.h"
#include "font.h"

#if defined(PBL_HEALTH)

// Red on colour watches (black text keeps it dim at night); black on black-and-white ones.
#define SLEEP_BG_COLOR PBL_IF_COLOR_ELSE(GColorRed, GColorBlack)
#define SLEEP_FG_COLOR PBL_IF_COLOR_ELSE(GColorBlack, GColorWhite)

// Sleep sessions closer together than this count as one night.
#define SLEEP_SESSION_GAP_SECONDS (30 * 60)
#define SLEEP_SEARCH_WINDOW_SECONDS (24 * 60 * 60)
#define SLEEP_OBSERVED_START_PERSIST_KEY 22

// Duration font: bigger than the small text, smaller than the clock digits.
#if defined(PBL_PLATFORM_EMERY)
#define SLEEP_DURATION_FONT_ID RESOURCE_ID_FONT_SLEEP_42
#else
#define SLEEP_DURATION_FONT_ID RESOURCE_ID_FONT_SLEEP_28
#endif

static Layer *s_sleep_layer;
static bool s_asleep = false;
static time_t s_sleep_start = 0;
static char s_time_buffer[6];
static char s_duration_buffer[12];
static GFont s_font_duration;

static const char *SLEEP_LABEL = "Asleep";

typedef struct {
    time_t now;
    time_t start;
} SleepSearch;

// Walks sleep sessions newest-first and joins those with short gaps, so a
// night split into several sessions still counts from when it began.
static bool sleep_session_cb(HealthActivity activity, time_t start, time_t end, void *context) {
    SleepSearch *search = context;
    if (search->start == 0) {
        if (end < search->now - SLEEP_SESSION_GAP_SECONDS) {
            return false; // Most recent session already ended; not the current night.
        }
        search->start = start;
        return true;
    }
    if (end + SLEEP_SESSION_GAP_SECONDS < search->start) {
        return false;
    }
    if (start < search->start) {
        search->start = start;
    }
    return true;
}

static time_t sleep_find_start(time_t now) {
    SleepSearch search = {.now = now, .start = 0};
    health_service_activities_iterate(HealthActivitySleep | HealthActivityRestfulSleep,
                                      now - SLEEP_SEARCH_WINDOW_SECONDS, now, HealthIterationDirectionPast,
                                      sleep_session_cb, &search);
    return search.start;
}

static void format_clock(char *buffer, size_t size, struct tm *t) {
    strftime(buffer, size, clock_is_24h_style() ? "%H:%M" : "%I:%M", t);
    if (!clock_is_24h_style() && buffer[0] == '0') {
        memmove(buffer, buffer + 1, size - 1);
    }
}

static void sleep_layer_update_proc(Layer *layer, GContext *ctx) {
    GRect bounds = layer_get_bounds(layer);

    graphics_context_set_fill_color(ctx, SLEEP_BG_COLOR);
    graphics_fill_rect(ctx, bounds, 0, GCornerNone);

    graphics_context_set_text_color(ctx, SLEEP_FG_COLOR);
    graphics_context_set_stroke_color(ctx, SLEEP_FG_COLOR);

    GSize time_size = graphics_text_layout_get_content_size(s_time_buffer, s_font_time_large, bounds,
                                                            GTextOverflowModeFill, GTextAlignmentCenter);
    GSize label_size = graphics_text_layout_get_content_size(SLEEP_LABEL, s_font_primary_small, bounds,
                                                             GTextOverflowModeFill, GTextAlignmentCenter);
    // Measure the widest duration so the box doesn't change size as the minutes tick.
    GSize duration_size = graphics_text_layout_get_content_size("10h 59m", s_font_duration, bounds,
                                                                GTextOverflowModeFill, GTextAlignmentCenter);

    const int gap = 12;
    const int box_pad = 6;
    const int line_gap = 2;
    const int box_h = box_pad + label_size.h + line_gap + duration_size.h + box_pad;
    const int block_h = time_size.h + gap + box_h;
    const int time_y = (bounds.size.h - block_h) / 2;

    // Time, large.
    graphics_draw_text(ctx, s_time_buffer, s_font_time_large, GRect(0, time_y, bounds.size.w, time_size.h + 8),
                       GTextOverflowModeFill, GTextAlignmentCenter, NULL);

    // Box below: small "Asleep" label over the duration in a mid-size font.
    const int content_w = label_size.w > duration_size.w ? label_size.w : duration_size.w;
    const int box_w = content_w + box_pad * 4;
    GRect box = GRect((bounds.size.w - box_w) / 2, time_y + time_size.h + gap, box_w, box_h);
    graphics_context_set_stroke_width(ctx, 2);
    graphics_draw_round_rect(ctx, box, 6);

    const int label_y = box.origin.y + box_pad - 3;
    graphics_draw_text(ctx, SLEEP_LABEL, s_font_primary_small, GRect(box.origin.x, label_y, box.size.w, label_size.h + 4),
                       GTextOverflowModeFill, GTextAlignmentCenter, NULL);
    const int duration_y = label_y + label_size.h + line_gap;
    graphics_draw_text(ctx, s_duration_buffer, s_font_duration,
                       GRect(box.origin.x, duration_y, box.size.w, duration_size.h + 6), GTextOverflowModeFill,
                       GTextAlignmentCenter, NULL);
}

void sleep_view_update(void) {
    if (!s_sleep_layer) {
        return;
    }

    const time_t now = time(NULL);
    const HealthActivityMask activities = health_service_peek_current_activities();
    const bool asleep = (activities & (HealthActivitySleep | HealthActivityRestfulSleep)) != 0;

    if (asleep && !s_asleep) {
        // Fallback start if the health history can't tell us: when we first saw sleep.
        if (!persist_exists(SLEEP_OBSERVED_START_PERSIST_KEY)) {
            persist_write_int(SLEEP_OBSERVED_START_PERSIST_KEY, (int32_t)now);
        }
    } else if (!asleep && persist_exists(SLEEP_OBSERVED_START_PERSIST_KEY)) {
        persist_delete(SLEEP_OBSERVED_START_PERSIST_KEY);
    }
    s_asleep = asleep;

    layer_set_hidden(s_sleep_layer, !asleep);
    if (!asleep) {
        return;
    }

    s_sleep_start = sleep_find_start(now);
    if (s_sleep_start == 0 || s_sleep_start > now) {
        s_sleep_start = persist_exists(SLEEP_OBSERVED_START_PERSIST_KEY)
                            ? (time_t)persist_read_int(SLEEP_OBSERVED_START_PERSIST_KEY)
                            : now;
    }

    format_clock(s_time_buffer, sizeof(s_time_buffer), localtime(&now));

    const int minutes = (int)((now - s_sleep_start) / 60);
    if (minutes < 60) {
        snprintf(s_duration_buffer, sizeof(s_duration_buffer), "%dm", minutes);
    } else {
        snprintf(s_duration_buffer, sizeof(s_duration_buffer), "%dh %02dm", minutes / 60, minutes % 60);
    }

    layer_mark_dirty(s_sleep_layer);
}

void sleep_view_load(Window *window) {
    s_font_duration = fonts_load_custom_font(
        resource_get_handle(SLEEP_DURATION_FONT_ID));
    Layer *window_layer = window_get_root_layer(window);
    s_sleep_layer = layer_create(layer_get_bounds(window_layer));
    layer_set_update_proc(s_sleep_layer, sleep_layer_update_proc);
    layer_set_hidden(s_sleep_layer, true);
    layer_add_child(window_layer, s_sleep_layer);
    s_asleep = false;
    sleep_view_update();
}

void sleep_view_unload(void) {
    if (s_sleep_layer) {
        layer_destroy(s_sleep_layer);
        s_sleep_layer = NULL;
        fonts_unload_custom_font(s_font_duration);
        s_font_duration = NULL;
    }
}

#else

void sleep_view_load(Window *window) {}
void sleep_view_unload(void) {}
void sleep_view_update(void) {}

#endif
