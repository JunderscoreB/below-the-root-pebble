#include <pebble.h>

#define PERSIST_KEY_BUILT   0x42545201u
#define PERSIST_KEY_SIZE_KB 0x42545202u

static Window *s_window;
static Layer *s_header_layer;
static ScrollLayer *s_scroll_layer;
static TextLayer *s_body_layer;

static bool s_is_built = false;
static uint16_t s_size_kb = 0;
static char s_body_buf[640];

// Touch-to-scroll state for touch-enabled PebbleOS watches (emery / gabbro)
static bool s_touch_active = false;
static int16_t s_touch_start_y = 0;
static int16_t s_scroll_start_y = 0;

static int header_height(void) {
  return PBL_IF_ROUND_ELSE(60, 44);
}

static void refresh_body_text(void) {
  if (!s_body_layer || !s_scroll_layer) return;

  if (s_is_built) {
    if (s_size_kb > 0) {
      snprintf(s_body_buf, sizeof(s_body_buf),
        "Your game bundle (below-the-root-pebble.pbw, %u KB) is ready on your phone!\n\n"
        "Next Steps:\n"
        "1. Open Downloads or Files on your phone.\n\n"
        "2. Tap or Share below-the-root-pebble.pbw with the Pebble app to install Below the Root.\n\n"
        "3. Once Below the Root is on your watch, you can safely DELETE Below the Root Repacker.\n\n"
        "(Press SELECT to view setup steps again.)",
        (unsigned)s_size_kb);
    } else {
      snprintf(s_body_buf, sizeof(s_body_buf),
        "Your game bundle (below-the-root-pebble.pbw) is ready on your phone!\n\n"
        "Next Steps:\n"
        "1. Open Downloads or Files on your phone.\n\n"
        "2. Tap or Share below-the-root-pebble.pbw with the Pebble app to install Below the Root.\n\n"
        "3. Once Below the Root is on your watch, you can safely DELETE Below the Root Repacker.\n\n"
        "(Press SELECT to view setup steps again.)");
    }
  } else {
    snprintf(s_body_buf, sizeof(s_body_buf),
      "Build Below the Root (1984) locally on your phone:\n\n"
      "1. Open the Pebble app on your phone.\n\n"
      "2. Tap Settings (gear icon) for Below the Root Repacker.\n\n"
      "3. Copy the repacker link into Chrome or Safari and select your own DOS copy (BTROOT.EXE + SPRITE.DAT, .zip, or .img).\n\n"
      "4. Sideload below-the-root-pebble.pbw with the Pebble app.\n\n"
      "5. Once Below the Root is installed, you may safely DELETE this Repacker app!\n\n"
      "100%% local in your browser. Zero copyrighted assets included.");
  }

  text_layer_set_text(s_body_layer, s_body_buf);

  GRect scroll_bounds = layer_get_bounds(scroll_layer_get_layer(s_scroll_layer));
  int16_t pad_x = PBL_IF_ROUND_ELSE(20, 8);
  int16_t pad_bottom = PBL_IF_ROUND_ELSE(44, 18);
  GRect max_frame = GRect(pad_x, 6, scroll_bounds.size.w - pad_x * 2, 1600);
  layer_set_frame(text_layer_get_layer(s_body_layer), max_frame);
#if defined(PBL_ROUND)
  text_layer_enable_screen_text_flow_and_paging(s_body_layer, 14);
#endif

  GSize text_size = text_layer_get_content_size(s_body_layer);
  layer_set_frame(
      text_layer_get_layer(s_body_layer),
      GRect(pad_x, 6, scroll_bounds.size.w - pad_x * 2, text_size.h + pad_bottom));
  scroll_layer_set_content_size(
      s_scroll_layer,
      GSize(scroll_bounds.size.w, text_size.h + pad_bottom + 12));
  scroll_layer_set_content_offset(s_scroll_layer, GPointZero, false);

  if (s_header_layer) {
    layer_mark_dirty(s_header_layer);
  }
}

static void header_update_proc(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, GColorDarkGreen);
  graphics_fill_rect(ctx, b, 0, GCornerNone);

  // Subtle accent divider at bottom of header
  graphics_context_set_fill_color(ctx, s_is_built ? GColorMintGreen : GColorPastelYellow);
  graphics_fill_rect(ctx, GRect(0, b.size.h - 2, b.size.w, 2), 0, GCornerNone);

  int16_t title_y = PBL_IF_ROUND_ELSE(14, 2);
  int16_t sub_y = PBL_IF_ROUND_ELSE(36, 22);

  graphics_context_set_text_color(ctx, GColorWhite);
  graphics_draw_text(
      ctx,
      "Below the Root",
      fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
      GRect(6, title_y, b.size.w - 12, 22),
      GTextOverflowModeTrailingEllipsis,
      GTextAlignmentCenter,
      NULL);

  graphics_context_set_text_color(ctx, s_is_built ? GColorMintGreen : GColorPastelYellow);
  graphics_draw_text(
      ctx,
      s_is_built ? "Game .pbw Ready!" : "Repacker • Phone Setup",
      fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
      GRect(6, sub_y, b.size.w - 12, 18),
      GTextOverflowModeTrailingEllipsis,
      GTextAlignmentCenter,
      NULL);
}

static void select_click_handler(ClickRecognizerRef recognizer, void *context) {
  (void)recognizer;
  (void)context;
  if (s_is_built) {
    s_is_built = false;
    s_size_kb = 0;
    persist_write_bool(PERSIST_KEY_BUILT, false);
    persist_write_int(PERSIST_KEY_SIZE_KB, 0);
    refresh_body_text();
    vibes_short_pulse();
  }
}

static void scroll_click_config_provider(void *context) {
  (void)context;
  window_single_click_subscribe(BUTTON_ID_SELECT, select_click_handler);
}

static void touch_handler(const TouchEvent *event, void *context) {
  (void)context;
  if (!s_scroll_layer) return;

  switch (event->type) {
    case TouchEvent_Touchdown:
      s_touch_active = true;
      s_touch_start_y = event->y;
      s_scroll_start_y = scroll_layer_get_content_offset(s_scroll_layer).y;
      break;
    case TouchEvent_PositionUpdate:
      if (s_touch_active) {
        int16_t dy = (int16_t)(event->y - s_touch_start_y);
        scroll_layer_set_content_offset(
            s_scroll_layer, GPoint(0, (int16_t)(s_scroll_start_y + dy)), false);
      }
      break;
    case TouchEvent_Liftoff:
      s_touch_active = false;
      break;
    default:
      break;
  }
}

static void inbox_received_callback(DictionaryIterator *iter, void *context) {
  (void)context;
  Tuple *t_status = dict_find(iter, MESSAGE_KEY_RepackStatus);
  Tuple *t_size = dict_find(iter, MESSAGE_KEY_RepackSizeKb);
  if (t_status) {
    s_is_built = (t_status->value->int32 != 0);
    s_size_kb = t_size ? (uint16_t)t_size->value->int32 : 0;
    persist_write_bool(PERSIST_KEY_BUILT, s_is_built);
    persist_write_int(PERSIST_KEY_SIZE_KB, s_size_kb);
    refresh_body_text();
    if (s_is_built) {
      vibes_double_pulse();
    }
  }
}

static void main_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  int hdr_h = header_height();

  window_set_background_color(window, GColorBlack);

  s_header_layer = layer_create(GRect(0, 0, bounds.size.w, hdr_h));
  layer_set_update_proc(s_header_layer, header_update_proc);
  layer_add_child(root, s_header_layer);

  GRect scroll_frame = GRect(0, hdr_h, bounds.size.w, bounds.size.h - hdr_h);
  s_scroll_layer = scroll_layer_create(scroll_frame);
  scroll_layer_set_callbacks(s_scroll_layer, (ScrollLayerCallbacks){
    .click_config_provider = scroll_click_config_provider,
  });
  scroll_layer_set_click_config_onto_window(s_scroll_layer, window);

  s_body_layer = text_layer_create(GRect(0, 0, scroll_frame.size.w, 1600));
  text_layer_set_background_color(s_body_layer, GColorClear);
  text_layer_set_text_color(s_body_layer, GColorWhite);
  text_layer_set_font(s_body_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD));
  text_layer_set_text_alignment(
      s_body_layer, PBL_IF_ROUND_ELSE(GTextAlignmentCenter, GTextAlignmentLeft));

  scroll_layer_add_child(s_scroll_layer, text_layer_get_layer(s_body_layer));
  layer_add_child(root, scroll_layer_get_layer(s_scroll_layer));

  if (touch_service_is_enabled()) {
    touch_service_subscribe(touch_handler, NULL);
  }

  refresh_body_text();
}

static void main_window_unload(Window *window) {
  (void)window;
  touch_service_unsubscribe();
  text_layer_destroy(s_body_layer);
  scroll_layer_destroy(s_scroll_layer);
  layer_destroy(s_header_layer);
  s_body_layer = NULL;
  s_scroll_layer = NULL;
  s_header_layer = NULL;
}

static void init(void) {
  if (persist_exists(PERSIST_KEY_BUILT)) {
    s_is_built = persist_read_bool(PERSIST_KEY_BUILT);
  }
  if (persist_exists(PERSIST_KEY_SIZE_KB)) {
    s_size_kb = (uint16_t)persist_read_int(PERSIST_KEY_SIZE_KB);
  }

  app_message_register_inbox_received(inbox_received_callback);
  app_message_open(128, 64);

  s_window = window_create();
  window_set_window_handlers(s_window, (WindowHandlers){
    .load = main_window_load,
    .unload = main_window_unload,
  });
  window_stack_push(s_window, true);
}

static void deinit(void) {
  window_destroy(s_window);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
