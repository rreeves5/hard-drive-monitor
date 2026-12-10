// Shared status palette and the desktop app's theme colours.
// Tray circle: the VB DiskMonitor's pure RGB (with Richard's critical red override); do not restyle it.
// Window / list colours (0.2.17): SuperPing's dark and light palettes (superping/gui/theme.cpp), so both apps look alike.
// The CLI terminal output uses the terminal's own 16 ANSI colours (red/green/yellow) and has no hex values.
#pragma once
#include <cstdint>

namespace hdmon::palette {

struct Rgb { std::uint8_t r, g, b; };

// Tray circle / status colours (pure RGB, both themes).
inline constexpr const char* STATUS_OK       = "#00FF00";
inline constexpr const char* STATUS_WARNING  = "#FFFF00";
inline constexpr const char* STATUS_CRITICAL = "#FF0000";
inline constexpr const char* STATUS_UNKNOWN  = "#8A8F98";

// Desktop app theme (SuperPing palette). Drive rows: card / alt-row striping, status shown as coloured text and
// a "●" dot; critical rows get the red tint with light (dark theme) or dark (light theme) red text.
struct Theme {
    const char* bg;        // window background
    const char* card;      // list card, dialog panels
    const char* card2;     // inputs, plain buttons
    const char* border;
    const char* text;
    const char* muted;     // header labels, notes, unknown drives
    const char* accent;    // default button, checked boxes
    const char* link;      // hyperlinks
    const char* good;      // OK drive text
    const char* warn;      // warning drive text
    const char* bad;       // critical dot / alert accent
    const char* bad_row;   // critical row tint
    const char* bad_text;  // critical row text (SuperPing: mix(bad, text, 0.35))
    const char* alt_row;
    const char* header;    // list header bar
};
inline constexpr Theme THEME_DARK{"#1B1C1F", "#222327", "#2A2C31", "#36383E", "#E8EAED", "#9AA0A6", "#1A7FD4",
                                  "#3FB0F5", "#5FD068", "#E3B341", "#E5484D", "#482227", "#E68185", "#1E1F23",
                                  "#2B2D32"};
inline constexpr Theme THEME_LIGHT{"#F1F3F5", "#FFFFFF", "#F6F7F9", "#D3D7DC", "#1D1F23", "#5F6670", "#0A6FD6",
                                   "#0A84E0", "#1F8F3A", "#A86B00", "#C9302C", "#FBE1E1", "#8D2A29", "#F7F8FA",
                                   "#ECEEF1"};
inline constexpr const Theme& theme(bool dark) { return dark ? THEME_DARK : THEME_LIGHT; }

// Status dot drawn before the drive name in the main list.
inline constexpr const char* STATUS_DOT = "\u25CF";

// Tray icon geometry at ICON_SIZE: status circle nearly fills the canvas, app icon
// centred inside it, both with a black stroke. CIRCLE_* is the fill ellipse
// (stroke sits outside it).
inline constexpr int ICON_SIZE = 32;
inline constexpr int STROKE_W = 2;
inline constexpr int CIRCLE_X = 2, CIRCLE_Y = 2, CIRCLE_D = 28;

// "#RRGGBB" -> Rgb (constexpr so the tests can pin the exact numbers).
constexpr int hex_nibble(char c) {
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : 0;
}
constexpr Rgb to_rgb(const char* hex) {
    return Rgb{static_cast<std::uint8_t>(hex_nibble(hex[1]) * 16 + hex_nibble(hex[2])),
               static_cast<std::uint8_t>(hex_nibble(hex[3]) * 16 + hex_nibble(hex[4])),
               static_cast<std::uint8_t>(hex_nibble(hex[5]) * 16 + hex_nibble(hex[6]))};
}

}  // namespace hdmon::palette
