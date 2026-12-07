// Screen model and renderer.
//
// The app fills a UiModel; Ui renders it into the framebuffer in horizontal
// bands and flushes only the bands whose inputs changed. The renderer is
// deterministic (no clocks, no randomness): the same model always produces the
// same pixels, which is what the simulator's screenshot tests rely on.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "hg/canvas.hpp"
#include "hg/hal.hpp"
#include "hg/mascot.hpp"
#include "hg/qr.hpp"
#include "hg/locale.hpp"

namespace hg {

enum class Screen : uint8_t {
  Boot,
  Offline,
  Connecting,
  Pairing,
  Ready,
  Listening,
  Thinking,
  Responding,
  Card,
  Image,
  Error,
  Prompt,  // a yes/no question from Hermes, answered with the buttons
  Updating,  // installing a firmware update
  Settings,
  Setup,
  Controls,  // local volume and text controls; the conversation keeps running
};

enum class Link : uint8_t { Offline, Network, Connecting, Online };
enum class Reading : uint8_t { None, Recall, Auto, Paused };
enum class ReadingControl : uint8_t { None, Recall, Previous, TogglePause, Next };
enum class QuickControl : uint8_t { None, VolumeDown, Mute, VolumeUp, TextNormal, TextLarge, Close };

const char* screen_name(Screen s);

struct UiModel {
  Screen screen = Screen::Boot;
  Link link = Link::Offline;
  std::string title;     // top bar (device name)
  std::string headline;  // header band, next to the indicator
  std::string detail;    // secondary line (status phrase, URL, error)
  std::string body;      // main text (reply, card body)
  const qr::Code* qr = nullptr;  // borrowed setup matrix, encoded once by App
  std::string qr_caption;  // shorter text under the code, when the body does not fit beside it
  std::string boot_name = "HERMES";  // the boot screen's big word
  std::string code;      // pairing code
  int scroll = -1;       // first visible body line; -1 pins to the end
  uint8_t level = 0;     // microphone level 0..100
  bool speaking = false;
  bool color_test = false;
  bool settings_hold = true;  // round panels draw the settings target only while holding it works
  // Battery level, in the top bar (round panels: centred at the top edge, above
  // the UI square): percent, or -1 to show none. Charging fills
  // it green; low (and not on USB) fills it red.
  int8_t battery = -1;
  bool battery_icon = true, battery_text = true;  // which parts to draw
  bool battery_charging = false;
  bool battery_low = false;
  uint32_t frame = 0;    // animation frame, advanced by the app
  std::string hint;      // bottom bar
  Reading reading = Reading::None;  // touch controls in place of the bottom hint
  Language language = Language::English;
  uint8_t volume = 70;
  bool large_text = false;
  std::string yes, no;   // answer buttons under the hero caption (Prompt screen)
  // Show the mascot as large as fits, with headline/detail as a caption,
  // instead of the header + text layout.
  bool hero = false;
  uint8_t caption_lines = 1;  // hero: lines the detail may wrap to (then "..")
  // Top bar: battery charge in percent (-1 = no reading), charging, and USB
  // power with no battery fitted.
  bool usb_power = false;
  // Top bar Wi-Fi icon, beside the battery: signal bars 1..4 while joined, 0
  // while not. -1 (ports that report no signal) keeps the text link label.
  int8_t wifi = -1;
  // Conversation screens on touch boards: the speaker button (top left on the
  // mascot screens, end of the header otherwise), muted, and a finger on it.
  bool speaker_button = false;
  bool muted = false;
  bool speaker_pressed = false;
  // Icons beside the physical keys on the mascot conversation screens: edge
  // ('l', 'r', 0 = none) and offset from the vertical centre (DeviceProfile::KeyMark).
  char talk_edge = 0, power_edge = 0;
  int16_t talk_dy = 0, power_dy = 0;
};

struct UiLayout {
  int scale = 1;  // base text scale
  int body_scale = 1;  // independently adjustable reply/card/settings text
  int top_h = 0, header_h = 0, bottom_h = 0;
  int title_w = 0;  // width of the settings hold target in the top band
  int body_cols = 0, body_rows = 0;
  int main_y = 0, main_h = 0;  // area between the bars (used for images)
  int hero_cols = 0;  // characters per hero caption line
};

class Ui {
 public:
  explicit Ui(Display& display, bool touch_screen = false);

  // Renders bands whose inputs changed since the last call and flushes them.
  void render(const UiModel& model);
  // Forces a full redraw on the next render (after something else drew).
  void invalidate();
  const UiLayout& layout() const { return layout_; }
  // The area the UI draws in: the whole panel, or on a round panel the square
  // inscribed in it. Layout coordinates are relative to this area.
  const DisplayInfo& area() const { return info_; }
  // A canvas over that area, and a flush of its rows [y0, y1).
  Canvas canvas();
  void flush(int y0, int y1);
  // Body text rows visible on a text screen for this model (after detail lines).
  int body_rows(const UiModel& m) const;
  // Lines of m.detail shown above the body (at most two when there is a body).
  int detail_rows(const UiModel& m) const;
  // Pixels the status lines take, taller when they hold Chinese characters.
  int detail_height(const UiModel& m) const;
  bool title_hit(int x, int y) const {
    const int left = ox_ + (info_.width - layout_.title_w) / 2;
    return x >= left && x < left + layout_.title_w && y >= oy_ && y < oy_ + layout_.top_h;
  }
  // Panel coordinates inside the speaker button as last drawn (with a margin
  // for fingers); false while it isn't on screen.
  bool speaker_hit(int x, int y) const;
  ReadingControl reading_hit(const UiModel& m, int x, int y) const;
  QuickControl control_hit(const UiModel& m, int x, int y) const;
  void set_large_text(bool large);

 private:
  struct Circle {
    int cx = 0, cy = 0, r = 0;  // r == 0: not drawn
  };
  void draw_speaker(Canvas& c, const UiModel& m, Circle where);
  // Where the speaker button goes on the mascot screens and in the header band.
  Circle hero_speaker(const UiModel& m) const;
  Circle header_speaker(const UiModel& m) const;
  void draw_top(Canvas& c, const UiModel& m);
  void draw_header(Canvas& c, const UiModel& m);
  void draw_content(Canvas& c, const UiModel& m);
  // Draw a readable code only when every setup instruction also fits.
  bool draw_qr(Canvas& c, const UiModel& m, int y0, int y1);
  void draw_bottom(Canvas& c, const UiModel& m);
  int reading_inset() const;
  struct Rect { int x, y, w, h; };
  Rect control_rect(QuickControl control) const;
  void draw_controls(Canvas& c, const UiModel& m);
  void draw_indicator(Canvas& c, const UiModel& m, int cx, int cy, int r);
  // Draws the battery icon and percent from x, vertically centred on cy.
  void draw_battery(Canvas& c, const UiModel& m, int x, int cy);
  int battery_width(const UiModel& m) const;
  // Wi-Fi signal bars from x, bottom-aligned with the text centred on cy.
  void draw_wifi(Canvas& c, const UiModel& m, int x, int cy);
  int wifi_width() const;
  void draw_round_battery(const UiModel& m);
  struct HeroGeom {
    int size = 0, x = 0, y = 0;  // mascot
    int caption_y = 0, buttons_y = 0;
    std::vector<std::string> detail;  // wrapped, already truncated
  };
  HeroGeom hero_geom(const UiModel& m) const;
  // The key icons, each left out where a caption line would cross it.
  void draw_key_marks(Canvas& c, const UiModel& m, const HeroGeom& g);
  void draw_hero(Canvas& c, const UiModel& m);
  // Rows [y0, y1) that hero animations may touch for this screen.
  void hero_anim_rows(const UiModel& m, int& y0, int& y1) const;

  Display& display_;
  DisplayInfo panel_;
  DisplayInfo info_;
  int ox_ = 0, oy_ = 0;  // area origin on the panel
  UiLayout layout_;
  uint32_t hash_[4] = {0, 0, 0, 0};
  uint32_t hero_static_ = 0, hero_anim_ = 0;
  uint32_t battery_hash_ = 0;
  bool hero_valid_ = false;
  bool valid_ = false;
  Circle speaker_;  // as last drawn, for speaker_hit
  bool speaker_in_header_ = false;  // its touch area ends with the header band
  // Rounded corners: extra bar height above the top text and below the bottom
  // text, and how far each bar's text keeps from the side edges.
  int bar_pad_ = 0, top_inset_ = 0, bottom_inset_ = 0;
  uint16_t bg_ = 0, bar_ = 0;  // background and bar fill: pure black on emissive panels
};

}  // namespace hg
