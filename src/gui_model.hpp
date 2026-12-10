// Toolkit-free logic behind the hdmon-gui desktop app (port of the VB.NET DiskMonitor tray app).
// Everything here is unit tested; gui/*.cpp only draws it.
#pragma once
#include "palette.hpp"
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "history.hpp"
#include "raid.hpp"

namespace hdmon::gui {

// Worst status over all drives, VB DiskMonitor order: UNKNOWN < OK < WARNING < CRITICAL.
// No drives / only drives without SMART data -> UNKNOWN (gray).
std::string tray_status(const std::vector<Result>& results);
int gui_rank(const std::string& status);
// Strong colour for the tray circle (RGB hex, same values as the VB app).
std::string status_color(const std::string& status);   // palette::STATUS_* (#00FF00 #FFFF00 #FF0000 #8A8F98)
// Main-list row colours in SuperPing's style: card / alt-row striping (index parity), status as text colour;
// CRITICAL rows get the red tint. Hex "#RRGGBB" from palette::theme(dark).
struct RowColours { std::string bg, fg, dot; };
RowColours row_colours(const std::string& status, size_t index, bool dark);
// First cell with the status dot: "C:" -> "● C:", "▼ md0" -> "▼ ● md0", "      sdb" -> "      ● sdb".
std::string with_status_dot(const std::string& cell0);
std::string status_label(const std::string& status);   // "OK", "Warning", "Critical", "No SMART data"

// "C:" / "E: F:" (Windows letters), "/ /home" (mounts), "Disk 2" (Windows, no letter), "sda".
std::string drive_name(const Drive& d);
std::string health_text(const Assessment& a);           // "93%" or "n/a"
std::string temp_text(const Drive& d);                  // "38 °C" or "—"
std::string size_text(const Drive& d);                  // "2.0 TB" (hdmon's format)

// Drive letters first (sorted), then the rest by device, like the VB scanner.
std::vector<Result> sorted_for_display(std::vector<Result> results);

// Tray tooltip: "Hard Drive Monitor Beta V x" + one "<drive> <health>" line per drive, cut to max_len
// (Windows tray tips hold 127 characters).
std::string tooltip_text(const std::vector<Result>& results, const std::string& version, size_t max_len = 127);
std::string tooltip_scanning(const std::string& version);
std::string tooltip_failed(const std::string& version);
// "Silence until next reboot" on: " (silenced)" after the first line, still cut to max_len.
std::string tooltip_silenced(const std::string& tip, size_t max_len = 127);

// ---- RAID in the drive list
// Arrays count toward the tray colour like drives (array status = worst of array state and member health).
std::string tray_status(const std::vector<Result>& results, const std::vector<RaidArray>& arrays);
// Same as tooltip_text, plus one "<array> <state>" line per array (array members are not listed twice).
std::string tooltip_text(const std::vector<Result>& results, const std::vector<RaidArray>& arrays,
                         const std::string& version, size_t max_len = 127);

// One line of the main list. Plain drives first (display order), then each array followed by its members
// (unless collapsed). Raw disks that belong to an array only appear under it.
struct DisplayRow {
    enum Kind { DRIVE, ARRAY, MEMBER } kind = DRIVE;
    int result = -1;           // index into results (DRIVE, or MEMBER with SMART data)
    int array = -1;            // index into arrays (ARRAY and MEMBER)
    int member = -1;           // index into arrays[array].members
    bool bold = false;         // array rows
    bool expanded = true;      // array rows: ▼ when expanded, ▶ when collapsed
    std::string status;        // colour key: OK | WARNING | CRITICAL | UNKNOWN
    std::string cells[5];      // Drive, Model, Size, Temp, Health
};
std::vector<DisplayRow> display_rows(const std::vector<Result>& results, const std::vector<RaidArray>& arrays,
                                     const std::set<std::string>& collapsed_ids = {});
// Two-column Details list for an array row (name, type, backend, state, rebuild, size, members).
std::vector<std::pair<std::string, std::string>> array_detail_rows(const RaidArray& a, const std::vector<Result>& results);
// Status bar "source" part: "native SMART" / "smartctl 7.4 (fallback)" / "sample data".
std::string source_text(const std::vector<Result>& results, const json& meta);
// About dialog: smartmontools is credited only when this run actually used it.
bool used_smartctl(const std::vector<Result>& results, const json& meta);

// Two-column Details list (port of VB DriveDetails.Rows): only values the drive reports.
std::vector<std::pair<std::string, std::string>> detail_rows(const Drive& d, const Assessment& a);

// [gui] section of config.toml. Defaults: alert_on_danger = true, scan_interval_minutes = 60 (1..1440).
struct GuiSettings {
    bool alert_on_danger = true;
    int scan_interval_minutes = 60;
    bool auto_check = false;     // [update] auto_check
    int warn_drop_percent = 10;
    bool critical_only = false;  // [alerts] min_level = "critical"  // [alerts] warn_drop_percent (1..99)
    std::string theme = "dark";  // [gui] theme: "dark" (default) or "light"
};
GuiSettings load_gui_settings(const json& cfg);
// Writes the settings back with set_config_value (keeps the rest of the file).
bool save_gui_settings(const std::string& config_path, const GuiSettings& s, std::string* err);

// Column widths that add up to exactly `avail` (the list's client width without the vertical scrollbar).
// mins[i] = content-based minimum, header[i] = header text width (a column never goes below it). Extra space
// goes to column `slack`; when space is short every column shrinks in proportion to its minimum, clamped at its
// header width. If even the header widths do not fit, the header widths are returned.
std::vector<int> fit_column_widths(const std::vector<int>& mins, const std::vector<int>& header, int avail, size_t slack);

// Single-instance takeover: hdmon-gui.pid holds the running copy's pid.
// Returns the pid (> 0) or 0 when the text is not a valid pid file.
long parse_pid_file(const std::string& text);
// True only when the file name of `image` is hdmon-gui (or hdmon-gui.exe / hdmon-gui.old.exe, the copy a
// Windows self-update leaves running) or "Hard Drive Monitor" (the macOS app bundle). Linux "/path (deleted)" suffixes are ignored.
bool is_gui_image(const std::string& image);

}  // namespace hdmon::gui
