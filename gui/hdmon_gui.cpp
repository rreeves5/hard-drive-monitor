// Hard Drive Monitor desktop app (hdmon-gui): C++/wxWidgets port of the VB.NET DiskMonitor tray app.
// Tray: app icon inside a status circle (worst drive's colour), both with a black stroke; drive list,
// Details, Options (incl. Updates), Help > About (main window menu bar + tray),
// danger alerts. Scanning, scoring, history, alerts, config and updates all come from hdmon_core.
// hdmon headers first: <windows.h> (pulled in by wx) defines `interface`, a Drive field name.
#include "alerts.hpp"
#include "autostart.hpp"
#include "collect.hpp"
#include "config.hpp"
#include "gui_model.hpp"
#include "tray_icon.hpp"
#include "raid.hpp"
#include "render.hpp"
#include "silence.hpp"
#include "support.hpp"
#include "update.hpp"

#include <wx/wx.h>
#include <wx/listctrl.h>
#include <wx/notebook.h>
#include <wx/notifmsg.h>
#include <wx/snglinst.h>
#include <wx/spinctrl.h>
#include <wx/statline.h>
#include <wx/taskbar.h>
#include <wx/hyperlink.h>
#include <wx/generic/hyperlink.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/settings.h>
#include <wx/mstream.h>
#include <wx/utils.h>

#include <atomic>
#ifndef __WXMSW__
#include <signal.h>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#endif
#endif
#include <algorithm>
#include <ctime>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <vector>
#include <thread>


#include "app_icon_png.h"
#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

using namespace hdmon;
namespace g = hdmon::gui;

static const char* GUI_VERSION = HDMON_GUI_VERSION;   // "Beta V x.y.z" (same as the CLI)
static wxString U(const std::string& s) { return wxString::FromUTF8(s.c_str()); }
static std::string S(const wxString& s) { return std::string(s.utf8_str()); }
static wxColour C(const std::string& hex) {
    auto c = hdmon::palette::to_rgb(hex.c_str());   // exact palette RGB, no theme adjustment
    return wxColour(c.r, c.g, c.b);
}

// Tray bitmap: the app icon with a status disc in the top-left corner (pre-rendered, pure palette RGB).
static wxBitmap tray_bitmap(const std::string& hex) {
    const int size = hdmon::palette::ICON_SIZE;
    std::vector<unsigned char> px(static_cast<size_t>(size) * size * 4);
    hdmon::tray::render(px.data(), size, hdmon::palette::to_rgb(hex.c_str()));
    wxImage img(size, size);
    img.InitAlpha();
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x) {
            const unsigned char* p = px.data() + (y * size + x) * 4;
            img.SetRGB(x, y, p[0], p[1], p[2]);
            img.SetAlpha(x, y, p[3]);
        }
    return wxBitmap(img);
}
static wxIcon tray_icon(const std::string& status) {
    wxIcon ic;
    ic.CopyFromBitmap(tray_bitmap(g::status_color(status)));
    return ic;
}
static wxIcon app_icon() {
#ifdef __WXMSW__
    return wxICON(appicon);
#else
    wxMemoryInputStream in(APP_ICON_PNG, sizeof APP_ICON_PNG);
    wxImage img(in, wxBITMAP_TYPE_PNG);
    wxIcon ic;
    if (img.IsOk()) ic.CopyFromBitmap(wxBitmap(img));
    return ic;
#endif
}

// Dark is the default. View > Dark / Light (and Options > Theme) persist [gui] theme in config.toml.
// Colours: SuperPing's palette (palette::THEME_DARK / THEME_LIGHT), so both apps look alike.
struct ThemePal {
    wxColour bg, card, card2, border, text, muted, accent, link, good, warn, bad, bad_row, bad_text, alt_row, header;
};
static bool g_dark = true;
static ThemePal make_pal(const hdmon::palette::Theme& t) {
    return ThemePal{C(t.bg), C(t.card), C(t.card2), C(t.border), C(t.text), C(t.muted), C(t.accent), C(t.link),
                    C(t.good), C(t.warn), C(t.bad), C(t.bad_row), C(t.bad_text), C(t.alt_row), C(t.header)};
}
static const ThemePal& tpal() {
    static const ThemePal dark = make_pal(hdmon::palette::THEME_DARK);
    static const ThemePal light = make_pal(hdmon::palette::THEME_LIGHT);
    return g_dark ? dark : light;
}
static wxColour mix(const wxColour& a, const wxColour& b, double t) {
    auto m = [t](int x, int y) { return static_cast<unsigned char>(x + (y - x) * t + 0.5); };
    return wxColour(m(a.Red(), b.Red()), m(a.Green(), b.Green()), m(a.Blue(), b.Blue()));
}
static wxFont ui_font(int delta = 0, bool bold = false) {
    wxFont f = wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT);
    if (delta) f.SetPointSize(f.GetPointSize() + delta);
    if (bold) f.SetWeight(wxFONTWEIGHT_BOLD);
    return f;
}

#ifdef __WXMSW__
// Popup menus (tray right-click, list right-click) follow the app's theme. wxApp::SetAppearance (wx 3.3) already
// sets the process-wide preferred app mode; this repeats it for every top-level window, including the tray icon's
// hidden message window that owns the tray menu, and flushes the cached menu theme so a View > Dark / Light switch
// shows up in the next popup instead of only after a restart. uxtheme ordinals: 135 SetPreferredAppMode
// (Windows 10 1903+), 133 AllowDarkModeForWindow, 136 FlushMenuThemes.
static void msw_dark_menus(bool dark) {
    static HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
    using SetModeFn = int(WINAPI*)(int);
    using AllowFn = BOOL(WINAPI*)(HWND, BOOL);
    using FlushFn = void(WINAPI*)();
    static auto set_mode = reinterpret_cast<SetModeFn>(GetProcAddress(ux, MAKEINTRESOURCEA(135)));
    static auto allow = reinterpret_cast<AllowFn>(GetProcAddress(ux, MAKEINTRESOURCEA(133)));
    static auto flush = reinterpret_cast<FlushFn>(GetProcAddress(ux, MAKEINTRESOURCEA(136)));
    if (set_mode) set_mode(dark ? 2 : 3);   // ForceDark / ForceLight
    for (wxWindow* w : wxTopLevelWindows) {
        HWND h = reinterpret_cast<HWND>(w->GetHWND());
        if (!h) continue;
        if (allow) allow(h, dark ? TRUE : FALSE);
        SendMessageW(h, WM_THEMECHANGED, 0, 0);
    }
    if (flush) flush();
}
#endif

static void set_dark(bool on) {
    g_dark = on;
#if wxCHECK_VERSION(3, 3, 0)
    if (wxTheApp) wxTheApp->SetAppearance(on ? wxApp::Appearance::Dark : wxApp::Appearance::Light);
#endif
#ifdef __WXGTK__
    if (GtkSettings* st = gtk_settings_get_default())
        g_object_set(st, "gtk-application-prefer-dark-theme", on ? TRUE : FALSE, nullptr);
#endif
#ifdef __WXMSW__
    msw_dark_menus(on);
#endif
}

#ifdef __WXMSW__
static void titlebar_dark(wxWindow* w, bool dark) {
    HWND h = reinterpret_cast<HWND>(w->GetHandle());
    if (!h) return;
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    static Fn fn = nullptr;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (HMODULE m = LoadLibraryW(L"dwmapi.dll"))
            fn = reinterpret_cast<Fn>(GetProcAddress(m, "DwmSetWindowAttribute"));
    }
    if (!fn) return;
    BOOL v = dark ? TRUE : FALSE;
    fn(h, 20, &v, sizeof v);   // DWMWA_USE_IMMERSIVE_DARK_MODE (Win 11 / 10 20H1+)
    fn(h, 19, &v, sizeof v);   // older pre-release value
}
#endif

// ------------------------------------------------------------------ SuperPing-style widgets
// Rounded rectangles look jagged without antialiasing; draw them through wxGCDC when the DC allows it.
static void round_rect(wxDC& dc, const wxRect& r, const wxColour& fill, const wxColour& border, double radius) {
    auto draw = [&](wxDC& d) {
        d.SetPen(border.IsOk() ? wxPen(border) : *wxTRANSPARENT_PEN);
        d.SetBrush(wxBrush(fill));
        d.DrawRoundedRectangle(r, radius);
    };
    if (auto* m = dynamic_cast<wxMemoryDC*>(&dc)) {
        wxGCDC gc(*m);
        draw(gc);
    } else if (auto* w = dynamic_cast<wxWindowDC*>(&dc)) {
        wxGCDC gc(*w);
        draw(gc);
    } else {
        draw(dc);
    }
}

// Rounded card with a 1px border; children sit inside a small margin.
class Card : public wxPanel {
public:
    explicit Card(wxWindow* parent) : wxPanel(parent, wxID_ANY) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            wxAutoBufferedPaintDC dc(this);
            wxWindow* p = GetParent();
            dc.SetBackground(wxBrush(p ? p->GetBackgroundColour() : tpal().bg));
            dc.Clear();
            wxRect r = GetClientRect();
            round_rect(dc, wxRect(r.x, r.y, r.width - 1, r.height - 1), tpal().card, tpal().border, FromDIP(6));
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { Refresh(); e.Skip(); });
    }
};

// Secondary text (notes, hints): theme's muted colour.
class MutedText : public wxStaticText {
public:
    MutedText(wxWindow* parent, const wxString& label) : wxStaticText(parent, wxID_ANY, label) {}
};

// Flat rounded button: Accent (blue, white text) for the default action, Plain (card2 + border) for the rest.
// Sends wxEVT_BUTTON with its id, so wxDialog's wxID_OK / wxID_CANCEL handling works as with wxButton.
class FlatButton : public wxPanel {
public:
    enum class Kind { Accent, Plain };
    FlatButton(wxWindow* parent, wxWindowID id, const wxString& label, Kind kind)
        : wxPanel(parent, id), label_(label), kind_(kind) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        wxClientDC dc(this);
        dc.SetFont(ui_font(0, true));
        wxSize ts = dc.GetTextExtent(label);
        SetMinSize(wxSize(std::max(FromDIP(72), ts.x + FromDIP(28)), FromDIP(28)));
        SetCursor(wxCursor(wxCURSOR_HAND));
        Bind(wxEVT_PAINT, &FlatButton::OnPaint, this);
        Bind(wxEVT_ENTER_WINDOW, [this](wxMouseEvent&) { hover_ = true; Refresh(); });
        Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { hover_ = down_ = false; Refresh(); });
        Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent&) { down_ = true; Refresh(); });
        Bind(wxEVT_LEFT_UP, [this](wxMouseEvent&) {
            bool was = down_;
            down_ = false;
            Refresh();
            if (was && IsEnabled()) Click();
        });
    }
    void Click() {
        wxCommandEvent ev(wxEVT_BUTTON, GetId());
        ev.SetEventObject(this);
        ProcessWindowEvent(ev);
    }
    bool Enable(bool e = true) override {
        bool r = wxPanel::Enable(e);
        Refresh();
        return r;
    }

private:
    void OnPaint(wxPaintEvent&) {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
        dc.Clear();
        const ThemePal& p = tpal();
        wxColour fill = kind_ == Kind::Accent ? p.accent : p.card2;
        wxColour fg = kind_ == Kind::Plain ? p.text : *wxWHITE;
        if (!IsEnabled()) {
            fill = p.card2;
            fg = p.muted;
        } else if (down_) {
            fill = mix(fill, *wxBLACK, 0.2);
        } else if (hover_) {
            fill = mix(fill, *wxWHITE, 0.12);
        }
        wxRect r = GetClientRect();
        round_rect(dc, wxRect(0, 0, r.width - 1, r.height - 1), fill,
                   IsEnabled() && kind_ != Kind::Plain ? fill : p.border, FromDIP(4));
        dc.SetFont(ui_font(0, true));
        dc.SetTextForeground(fg);
        wxSize ts = dc.GetTextExtent(label_);
        dc.DrawText(label_, (r.width - ts.x) / 2, (r.height - ts.y) / 2);
    }
    wxString label_;
    Kind kind_;
    bool hover_ = false, down_ = false;
};

// Clickable link in the theme's link colour (generic control: the native Windows one ignores colours).
static wxGenericHyperlinkCtrl* make_link(wxWindow* parent, const wxString& label, const wxString& url) {
    return new wxGenericHyperlinkCtrl(parent, wxID_ANY, label, url, wxDefaultPosition, wxDefaultSize,
                                      wxHL_DEFAULT_STYLE);
}

// Enter = default action, Esc = cancel / close (FlatButtons are panels, so wxDialog can't find them by itself).
static void dialog_keys(wxDialog* d, std::function<void()> ok, std::function<void()> cancel) {
    d->Bind(wxEVT_CHAR_HOOK, [ok, cancel](wxKeyEvent& e) {
        int k = e.GetKeyCode();
        if (k == WXK_ESCAPE) { cancel(); return; }
        if ((k == WXK_RETURN || k == WXK_NUMPAD_ENTER) && !e.HasAnyModifiers()) {
            wxWindow* f = wxWindow::FindFocus();
            auto* t = dynamic_cast<wxTextCtrl*>(f);
            if (!t || !t->IsMultiLine()) { ok(); return; }
        }
        e.Skip();
    });
}

// SuperPing's recolour(): panels take the parent's colour, inputs card2, text/checkboxes the theme text (or muted),
// wxChoice stays native (follows wxApp::SetAppearance), custom-painted widgets read the palette when they paint.
static void recolour(wxWindow* w, const wxColour& parent_bg) {
    const ThemePal& p = tpal();
    wxColour bg = parent_bg;
    if (dynamic_cast<Card*>(w)) {
        bg = p.card;
        w->SetBackgroundColour(bg);
    } else if (dynamic_cast<FlatButton*>(w)) {
        // paints itself
    } else if (auto* lc = dynamic_cast<wxListCtrl*>(w)) {
        lc->SetBackgroundColour(p.card);
        lc->SetForegroundColour(p.text);
#if wxCHECK_VERSION(3, 1, 1)
        wxItemAttr h(p.muted, p.header, ui_font(-1, true));
        lc->SetHeaderAttr(h);
#endif
    } else if (dynamic_cast<wxTextCtrl*>(w) || dynamic_cast<wxSpinCtrl*>(w)) {
        w->SetBackgroundColour(p.card2);
        w->SetForegroundColour(p.text);
    } else if (auto* hl = dynamic_cast<wxGenericHyperlinkCtrl*>(w)) {
        hl->SetBackgroundColour(parent_bg);
        hl->SetNormalColour(p.link);
        hl->SetVisitedColour(p.link);
        hl->SetHoverColour(mix(p.link, p.text, 0.3));
    } else if (dynamic_cast<wxStaticText*>(w) || dynamic_cast<wxCheckBox*>(w)) {
        w->SetBackgroundColour(parent_bg);
        w->SetForegroundColour(dynamic_cast<MutedText*>(w) ? p.muted : p.text);
    } else if (dynamic_cast<wxChoice*>(w) || dynamic_cast<wxButton*>(w)) {
        // native look; follows wxApp::SetAppearance
    } else if (dynamic_cast<wxTopLevelWindow*>(w)) {
        bg = p.bg;
        w->SetBackgroundColour(bg);
        w->SetForegroundColour(p.text);
    } else if (dynamic_cast<wxNotebook*>(w)) {
        w->SetBackgroundColour(parent_bg);
        w->SetForegroundColour(p.text);
        bg = p.card;
    } else {
        w->SetBackgroundColour(parent_bg);
        w->SetForegroundColour(p.text);
    }
    for (wxWindow* ch : w->GetChildren())
        if (!ch->IsTopLevel()) recolour(ch, bg);
}

static void apply_theme(wxWindow* top) {
    if (!top) return;
    top->Freeze();
    recolour(top, tpal().bg);
#ifdef __WXMSW__
    if (dynamic_cast<wxTopLevelWindow*>(top)) titlebar_dark(top, g_dark);
#endif
    top->Thaw();
    top->Refresh();
    top->Update();
}


struct ScanOutcome {
    std::vector<Result> results;
    std::vector<RaidArray> arrays;
    json meta = json::object();
    std::string error;
    std::vector<Alert> alerts;
    std::string finished;   // local HH:MM
};

class HdmonApp;
wxDECLARE_APP(HdmonApp);

// ------------------------------------------------------------------ dialogs
// VB SmallDialog: fixed, no min/max, centred.
class SmallDialog : public wxDialog {
public:
    SmallDialog(wxWindow* parent, const wxString& title)
        : wxDialog(parent, wxID_ANY, title, wxDefaultPosition, wxDefaultSize, wxDEFAULT_DIALOG_STYLE) {
        SetIcon(app_icon());
    }
};

class DetailsDialog : public SmallDialog {
public:
    DetailsDialog(wxWindow* parent, const Result& r)
        : DetailsDialog(parent, "Details - " + g::drive_name(r.first) + " " + r.first.model.value_or(""),
                        g::detail_rows(r.first, r.second), detail_view(r.first, r.second, Painter("never"))) {}
    DetailsDialog(wxWindow* parent, const RaidArray& a, const std::vector<Result>& results)
        : DetailsDialog(parent, "Details - RAID " + a.name, g::array_detail_rows(a, results),
                        raid_view({a}, results, Painter("never"))) {}
    DetailsDialog(wxWindow* parent, const std::string& title, const std::vector<std::pair<std::string, std::string>>& rows,
                  const std::string& report)
        : SmallDialog(parent, U(title)) {
        auto* top = new wxBoxSizer(wxVERTICAL);
        auto* nb = new wxNotebook(this, wxID_ANY);
        auto* page = new wxPanel(nb);
        auto* ps = new wxBoxSizer(wxVERTICAL);
        auto* lv = new wxListCtrl(page, wxID_ANY, wxDefaultPosition, FromDIP(wxSize(660, 270)),
                                  wxLC_REPORT | wxLC_NO_HEADER | wxLC_SINGLE_SEL | wxBORDER_NONE);
        lv->AppendColumn("", wxLIST_FORMAT_LEFT, FromDIP(210));
        lv->AppendColumn("", wxLIST_FORMAT_LEFT, FromDIP(440));
        long i = 0;
        std::string notes;
        for (auto& [k, v] : rows) {
            if (k == "Notes") { notes = v; continue; }   // long text: shown wrapped below the list
            lv->InsertItem(i, U(k));
            lv->SetItem(i, 1, U(v));
            ++i;
        }
        ps->Add(lv, 1, wxEXPAND);
        auto* nt = new MutedText(page, U(notes.empty() ? std::string() : "Notes: " + replace_all(notes, "; ", "\n")));
        nt->Wrap(FromDIP(560));
        ps->Add(nt, 0, wxALL, FromDIP(8));
        page->SetSizer(ps);
        nb->AddPage(page, "Summary");
        auto* txt = new wxTextCtrl(nb, wxID_ANY, U(report), wxDefaultPosition,
                                   wxDefaultSize, wxTE_MULTILINE | wxTE_READONLY | wxTE_DONTWRAP | wxHSCROLL);
        txt->SetFont(wxFont(wxFontInfo(9).Family(wxFONTFAMILY_TELETYPE)));
        nb->AddPage(txt, "Full report");
        top->Add(nb, 1, wxEXPAND | wxALL, FromDIP(10));
        auto* close = new FlatButton(this, wxID_OK, "Close", FlatButton::Kind::Accent);
        top->Add(close, 0, wxALIGN_RIGHT | wxRIGHT | wxBOTTOM, FromDIP(10));
        SetAffirmativeId(wxID_OK);
        SetEscapeId(wxID_OK);
        dialog_keys(this, [this] { EndModal(wxID_OK); }, [this] { EndModal(wxID_OK); });
        SetSizerAndFit(top);
        SetSize(FromDIP(wxSize(740, 500)));
        CentreOnScreen();
        apply_theme(this);
    }
};

class AboutDialog : public SmallDialog {
public:
    AboutDialog(wxWindow* parent, bool smartctl_used) : SmallDialog(parent, "About Hard Drive Monitor") {
        auto* top = new wxBoxSizer(wxVERTICAL);
        auto* head = new wxBoxSizer(wxHORIZONTAL);
        const int side = FromDIP(18);
        wxIcon ic = app_icon();
        if (ic.IsOk()) {
            wxBitmap bmp;
            bmp.CopyFromIcon(ic);
            if (bmp.IsOk()) {
                wxImage im = bmp.ConvertToImage().Rescale(FromDIP(40), FromDIP(40), wxIMAGE_QUALITY_HIGH);
                head->Add(new wxStaticBitmap(this, wxID_ANY, wxBitmap(im)), 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, FromDIP(10));
            }
        }
        auto* title = new wxStaticText(this, wxID_ANY, U(std::string("Hard Drive Monitor ") + GUI_VERSION));
        title->SetFont(wxFontInfo(14).Bold());
        head->Add(title, 0, wxALIGN_CENTER_VERTICAL);
        top->Add(head, 0, wxALL, FromDIP(16));
        top->Add(new wxStaticText(this, wxID_ANY, U("by Richard Reeves")), 0, wxLEFT | wxRIGHT, side);
        top->Add(new MutedText(this, U("\u00A9 2026 Richard Reeves")), 0, wxLEFT | wxRIGHT, side);
        top->Add(new wxStaticText(this, wxID_ANY,
                                  "SMART drive health for Windows, macOS and Linux.\n"
                                  "Successor of Disk Monitor (VB.NET, Beta 0.05)."),
                 0, wxLEFT | wxRIGHT | wxTOP, side);
        top->Add(new MutedText(this,
                               "SMART data is read natively through the operating system\n"
                               "(no extra tools needed). RAID arrays: Linux md, Storage Spaces,\n"
                               "Intel RST, AppleRAID and hardware RAID controllers."),
                 0, wxLEFT | wxRIGHT | wxTOP, side);
        if (smartctl_used) {   // credit smartmontools only when the optional fallback was actually used
            top->Add(new MutedText(this,
                                   "Some drives were read with the optional smartmontools (smartctl)\n"
                                   "fallback, which is free software licensed under the GNU GPL,\n"
                                   "version 2 or later."),
                     0, wxLEFT | wxRIGHT | wxTOP, side);
            top->Add(make_link(this, "www.smartmontools.org", "https://www.smartmontools.org"), 0, wxLEFT | wxRIGHT, side);
        }
        top->Add(make_link(this, "github.com/rreeves5/hard-drive-monitor", "https://github.com/rreeves5/hard-drive-monitor"),
                 0, wxLEFT | wxRIGHT | wxTOP, side);

        // Support (same wording as SuperPing; also at the end of hdmon --help / --version).
        top->Add(new wxStaticLine(this), 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, side);
        auto* appeal = new wxStaticText(this, wxID_ANY, U(SUPPORT_APPEAL));
        appeal->Wrap(FromDIP(360));
        top->Add(appeal, 0, wxLEFT | wxRIGHT | wxTOP, side);
        auto* label = new wxStaticText(this, wxID_ANY, U(SUPPORT_LABEL));
        label->SetFont(ui_font(0, true));
        top->Add(label, 0, wxLEFT | wxRIGHT | wxTOP, side);
        auto* links = new wxFlexGridSizer(2, FromDIP(4), FromDIP(10));
        links->Add(new wxStaticText(this, wxID_ANY, U(std::string(DONATION_CASHAPP_NAME) + ":")), 0, wxALIGN_CENTER_VERTICAL);
        links->Add(make_link(this, U(DONATION_CASHAPP_URL), U(DONATION_CASHAPP_URL)), 0, wxALIGN_CENTER_VERTICAL);
        links->Add(new wxStaticText(this, wxID_ANY, U(std::string(DONATION_X_NAME) + ":")), 0, wxALIGN_CENTER_VERTICAL);
        links->Add(make_link(this, U(DONATION_X_URL), U(DONATION_X_URL)), 0, wxALIGN_CENTER_VERTICAL);
        top->Add(links, 0, wxLEFT | wxRIGHT | wxTOP, side);

        auto* ok = new FlatButton(this, wxID_OK, "OK", FlatButton::Kind::Accent);
        top->Add(ok, 0, wxALIGN_RIGHT | wxALL, FromDIP(14));
        SetAffirmativeId(wxID_OK);
        SetEscapeId(wxID_OK);
        dialog_keys(this, [this] { EndModal(wxID_OK); }, [this] { EndModal(wxID_OK); });
        SetSizerAndFit(top);
        CentreOnScreen();
        apply_theme(this);
    }
};

static void app_set_silenced(bool on);   // HdmonApp::SetSilenced (defined after the app class)

// Alert header: red-tinted band (palette bad_row), warning icon + title in the critical text colour, a bad-red
// accent line at the bottom. Reads the palette on every paint, so a theme switch can't leave white-on-white text.
class AlertHead : public wxPanel {
public:
    AlertHead(wxWindow* parent, const wxString& title) : wxPanel(parent, wxID_ANY), title_(title) {
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        wxClientDC dc(this);
        dc.SetFont(ui_font(3, true));
        wxSize ts = dc.GetTextExtent(title_);
        SetMinSize(wxSize(ts.x + FromDIP(70), std::max(ts.y, FromDIP(24)) + FromDIP(22)));
        Bind(wxEVT_PAINT, [this](wxPaintEvent&) {
            wxAutoBufferedPaintDC dc(this);
            const ThemePal& p = tpal();
            wxRect r = GetClientRect();
            dc.SetBackground(wxBrush(p.bad_row));
            dc.Clear();
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(p.bad));
            dc.DrawRectangle(0, r.height - FromDIP(3), r.width, FromDIP(3));
            const int d = FromDIP(22), x = FromDIP(14), y = (r.height - FromDIP(3) - d) / 2;
            wxBitmap ic = tray_bitmap(g::status_color("CRITICAL"));
            wxImage im = ic.ConvertToImage().Rescale(d, d, wxIMAGE_QUALITY_HIGH);
            dc.DrawBitmap(wxBitmap(im), x, y, true);
            dc.SetFont(ui_font(3, true));
            dc.SetTextForeground(p.bad_text);
            wxSize ts = dc.GetTextExtent(title_);
            dc.DrawText(title_, x + d + FromDIP(10), (r.height - FromDIP(3) - ts.y) / 2);
        });
        Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { Refresh(); e.Skip(); });
    }

private:
    wxString title_;
};

// VB AlertForm: red header, always on top, modeless. "Silence until next reboot" sits left of OK.
class AlertDialog : public wxDialog {
public:
    AlertDialog(const std::vector<Alert>& alerts)
        : wxDialog(nullptr, wxID_ANY, "Hard Drive Monitor", wxDefaultPosition, wxDefaultSize,
                   wxDEFAULT_DIALOG_STYLE | wxSTAY_ON_TOP) {
        SetIcon(tray_icon("CRITICAL"));
        auto* top = new wxBoxSizer(wxVERTICAL);
        top->Add(new AlertHead(this, "Drive in danger"), 0, wxEXPAND);
        std::string body = alert_text(alerts);
        auto* bt = new wxStaticText(this, wxID_ANY, U(body));
        bt->Wrap(FromDIP(420));
        top->Add(bt, 1, wxALL | wxEXPAND, FromDIP(14));
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        auto* quiet = new wxCheckBox(this, wxID_ANY, "Silence until next reboot");
        quiet->SetValue(silenced());
        quiet->Bind(wxEVT_CHECKBOX, [](wxCommandEvent& e) {
            bool on = e.IsChecked();
            app_set_silenced(on);
        });
        row->Add(quiet, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(14));
        row->AddStretchSpacer();
        auto* ok = new FlatButton(this, wxID_OK, "OK", FlatButton::Kind::Accent);
        row->Add(ok, 0, wxRIGHT, FromDIP(12));
        top->Add(row, 0, wxEXPAND | wxBOTTOM, FromDIP(12));
        SetSizerAndFit(top);
        Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Destroy(); }, wxID_OK);
        Bind(wxEVT_CLOSE_WINDOW, [this](wxCloseEvent&) { Destroy(); });
        dialog_keys(this, [this] { Destroy(); }, [this] { Destroy(); });
        CentreOnScreen();
        apply_theme(this);
    }
};

class OptionsDialog : public SmallDialog {
public:
    OptionsDialog(wxWindow* parent, const g::GuiSettings& s, bool autostart)
        : SmallDialog(parent, "Options") {
        auto* top = new wxBoxSizer(wxVERTICAL);
        int pad = FromDIP(12);
        run_ = new wxCheckBox(this, wxID_ANY, "Start at login");
        run_->SetValue(autostart);
        alert_ = new wxCheckBox(this, wxID_ANY, "Alert me when a drive is in danger");
        alert_->SetValue(s.alert_on_danger);
        top->Add(run_, 0, wxLEFT | wxRIGHT | wxTOP, pad);
        top->Add(alert_, 0, wxLEFT | wxRIGHT | wxTOP, pad);
        auto* lv = new wxBoxSizer(wxHORIZONTAL);
        lv->Add(new wxStaticText(this, wxID_ANY, "Alert on:"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
        level_ = new wxChoice(this, wxID_ANY);
        level_->Append("Yellow (warning)");
        level_->Append("Red (critical only)");
        level_->SetSelection(s.critical_only ? 1 : 0);
        lv->Add(level_, 0, wxALIGN_CENTER_VERTICAL);
        top->Add(lv, 0, wxLEFT | wxRIGHT | wxTOP, pad);
        auto* wr = new wxBoxSizer(wxHORIZONTAL);
        wr->Add(new wxStaticText(this, wxID_ANY, "Warn when health drops by:"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
        drop_ = new wxSpinCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 1, 99,
                               s.warn_drop_percent);
        wr->Add(drop_, 0, wxALIGN_CENTER_VERTICAL);
        wr->Add(new wxStaticText(this, wxID_ANY, "%"), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(6));
        top->Add(wr, 0, wxLEFT | wxRIGHT | wxTOP, pad);
        auto* row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(new wxStaticText(this, wxID_ANY, "Scan every"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
        interval_ = new wxSpinCtrl(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize, wxSP_ARROW_KEYS, 1, 1440,
                                   s.scan_interval_minutes);
        row->Add(interval_, 0, wxALIGN_CENTER_VERTICAL);
        row->Add(new wxStaticText(this, wxID_ANY, "minutes"), 0, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(8));
        top->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, pad);

        auto* box = new wxStaticBoxSizer(wxVERTICAL, this, "Updates");
        wxWindow* bp = box->GetStaticBox();
        check_ = new wxCheckBox(bp, wxID_ANY, "Check for updates automatically (once a day)");
        check_->SetValue(s.auto_check);
        box->Add(check_, 0, wxALL, FromDIP(6));
        auto* crow = new wxBoxSizer(wxHORIZONTAL);
        auto* now = new FlatButton(bp, wxID_ANY, "Check now", FlatButton::Kind::Plain);
        status_ = new wxStaticText(bp, wxID_ANY, U(std::string("You have ") + GUI_VERSION + "."));
        crow->Add(now, 0, wxALIGN_CENTER_VERTICAL);
        crow->Add(status_, 1, wxALIGN_CENTER_VERTICAL | wxLEFT, FromDIP(10));
        box->Add(crow, 0, wxEXPAND | wxALL, FromDIP(6));
        auto* note = new MutedText(bp,
                                      "Off by default; it only notifies. Updates are installed only when you\n"
                                      "click Check now, and are checked with SHA-256 first.");
        box->Add(note, 0, wxLEFT | wxRIGHT | wxBOTTOM, FromDIP(6));
        auto* th = new wxBoxSizer(wxHORIZONTAL);
        th->Add(new wxStaticText(this, wxID_ANY, "Theme:"), 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, FromDIP(8));
        theme_ = new wxChoice(this, wxID_ANY);
        theme_->Append("Dark");
        theme_->Append("Light");
        theme_->SetSelection(s.theme == "light" ? 1 : 0);
        th->Add(theme_, 0, wxALIGN_CENTER_VERTICAL);
        top->Add(th, 0, wxLEFT | wxRIGHT | wxTOP, pad);
        top->Add(box, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, pad);
        now->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { CheckNow(); });

        auto* btns = new wxBoxSizer(wxHORIZONTAL);
        btns->Add(new FlatButton(this, wxID_OK, "OK", FlatButton::Kind::Accent), 0, wxRIGHT, FromDIP(8));
        btns->Add(new FlatButton(this, wxID_CANCEL, "Cancel", FlatButton::Kind::Plain), 0);
        top->Add(btns, 0, wxALIGN_RIGHT | wxALL, pad);
        SetAffirmativeId(wxID_OK);
        SetEscapeId(wxID_CANCEL);
        dialog_keys(this, [this] { EndModal(wxID_OK); }, [this] { EndModal(wxID_CANCEL); });
        SetSizerAndFit(top);
        CentreOnScreen();
        apply_theme(this);
    }

    bool RunAtStart() const { return run_->GetValue(); }
    g::GuiSettings Result() const {
        g::GuiSettings s;
        s.alert_on_danger = alert_->GetValue();
        s.critical_only = level_->GetSelection() == 1;
        s.warn_drop_percent = drop_->GetValue();
        s.scan_interval_minutes = interval_->GetValue();
        s.auto_check = check_->GetValue();
        s.theme = theme_->GetSelection() == 1 ? "light" : "dark";
        return s;
    }

private:
    wxCheckBox *run_, *alert_, *check_;
    wxSpinCtrl* interval_;
    wxSpinCtrl* drop_;
    wxChoice *level_, *theme_;
    wxStaticText* status_;

    void SetStatus(const std::string& t) {
        status_->SetLabel(U(t));
        Layout();
        Fit();
    }

    void CheckNow() {
        ReleaseInfo rel;
        CheckResult r;
        {
            wxBusyCursor busy;
            SetStatus("Checking GitHub...");
            wxYield();
            r = check_for_update(GUI_VERSION, &rel);
        }
        if (!r.ok) { SetStatus("Check failed: " + r.error); return; }
        if (!r.update_available) {
            SetStatus(std::string("Up to date (") + GUI_VERSION + "; latest release " + r.latest + ").");
            return;
        }
        SetStatus("Update available: " + r.latest);
        if (current_os() == OS::MacOS) {
            if (wxMessageBox(U(r.latest + " is available (you have " + GUI_VERSION + ").\n\nOpen the download page?"),
                             "Hard Drive Monitor update", wxYES_NO | wxICON_INFORMATION, this) == wxYES)
                wxLaunchDefaultBrowser(U(r.url));
            return;
        }
        if (wxMessageBox(U(r.latest + " is available (you have " + GUI_VERSION + ").\n\n"
                           "Download it, verify its SHA-256 checksum and install it now?"),
                         "Hard Drive Monitor update", wxYES_NO | wxNO_DEFAULT | wxICON_QUESTION, this) != wxYES)
            return;
        InstallResult ir;
        {
            wxBusyCursor busy;
            SetStatus("Downloading and verifying...");
            wxYield();
            ir = install_update(rel, UpdateFlavor::Gui);
        }
        if (!ir.ok) {
            SetStatus("Update failed.");
            wxMessageBox(U("The update was not installed:\n" + ir.message), "Hard Drive Monitor update", wxOK | wxICON_ERROR, this);
            return;
        }
        SetStatus(ir.message);
        for (auto& w : ir.warnings) ir.message += "\n\n" + w;
        if (wxMessageBox(U(ir.message + "\n\nRestart Hard Drive Monitor now to use it?"), "Hard Drive Monitor update",
                         wxYES_NO | wxICON_INFORMATION, this) == wxYES)
            EndModal(ID_RESTART);
    }

public:
    static const int ID_RESTART = wxID_HIGHEST + 77;
};

// ------------------------------------------------------------------ main window
class MainFrame : public wxFrame {
public:
    MainFrame() : wxFrame(nullptr, wxID_ANY, U(std::string("Hard Drive Monitor ") + GUI_VERSION)) {
        SetIcon(app_icon());
        // SuperPing layout: window background, the drive list inside a rounded card, muted uppercase header.
        auto* panel = new wxPanel(this);
        auto* top = new wxBoxSizer(wxVERTICAL);
        auto* card = new Card(panel);
        auto* cs = new wxBoxSizer(wxVERTICAL);
        list_ = new wxListCtrl(card, wxID_ANY, wxDefaultPosition, wxDefaultSize,
                               wxLC_REPORT | wxLC_SINGLE_SEL | wxBORDER_NONE);
        list_->AppendColumn("DRIVE", wxLIST_FORMAT_LEFT, FromDIP(150));
        list_->AppendColumn("MODEL", wxLIST_FORMAT_LEFT, FromDIP(270));
        list_->AppendColumn("SIZE", wxLIST_FORMAT_RIGHT, FromDIP(90));
        list_->AppendColumn("TEMP", wxLIST_FORMAT_RIGHT, FromDIP(70));
        list_->AppendColumn("HEALTH", wxLIST_FORMAT_RIGHT, FromDIP(350));
        cs->Add(list_, 1, wxEXPAND | wxALL, FromDIP(2));
        card->SetSizer(cs);
        top->Add(card, 1, wxEXPAND | wxALL, FromDIP(10));
        panel->SetSizer(top);
        CreateStatusBar(1);
        SetClientSize(FromDIP(wxSize(980, 300)));
        CentreOnScreen();

        list_->Bind(wxEVT_SIZE, [this](wxSizeEvent& e) { e.Skip(); CallAfter([this] { FitColumns(); }); });
        Bind(wxEVT_SHOW, [this](wxShowEvent& e) { e.Skip(); if (e.IsShown()) CallAfter([this] { FitColumns(); }); });
        list_->Bind(wxEVT_LIST_ITEM_ACTIVATED, [this](wxListEvent& e) {
            long i = e.GetIndex();
            if (i >= 0 && i < static_cast<long>(rows_.size()) && rows_[i].kind == g::DisplayRow::ARRAY) Toggle(i);
            else ShowDetails();
        });
        // A click on the ▼/▶ arrow of an array row collapses or expands it.
        list_->Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& e) {
            int flags = 0;
            long i = list_->HitTest(e.GetPosition(), flags);
            e.Skip();
            if (i >= 0 && e.GetPosition().x < FromDIP(22)) CallAfter([this, i] { Toggle(i); });
        });
        list_->Bind(wxEVT_LIST_ITEM_RIGHT_CLICK, [this](wxListEvent& e) {
            long i = e.GetIndex();
            wxMenu m;
            m.Append(wxID_INFO, "Details");
            m.Bind(wxEVT_MENU, [this](wxCommandEvent&) { ShowDetails(); }, wxID_INFO);
            if (i >= 0 && i < static_cast<long>(rows_.size()) && rows_[i].kind == g::DisplayRow::ARRAY) {
                m.Append(wxID_VIEW_LIST, rows_[i].expanded ? "Collapse" : "Expand");
                m.Bind(wxEVT_MENU, [this, i](wxCommandEvent&) { Toggle(i); }, wxID_VIEW_LIST);
            }
            PopupMenu(&m);
        });
        Bind(wxEVT_CLOSE_WINDOW, &MainFrame::OnClose, this);
        BuildMenu();
        ApplyTheme();
    }

    void ShowScan(const std::vector<Result>& results, const std::vector<RaidArray>& arrays, bool have, bool scanning,
                  const std::string& status) {
        SetTitle(U(std::string("Hard Drive Monitor ") + GUI_VERSION + (scanning ? " - scanning..." : "")));
        SetStatusText(U(status));
        if (!have) return;
        results_ = results;
        arrays_ = arrays;
        Fill();
    }

    // SuperPing-style rows: card / alt-row striping, a coloured "●" status dot before the name, the row text in the
    // status colour (OK green, warning amber, no data muted) and critical rows tinted red. Array rows: bold, ▼/▶
    // arrow, state text ("Degraded", "Rebuilding 45.0%") in the Health column; members indented under it.
    void Fill() {
        long keep = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
        rows_ = g::display_rows(results_, arrays_, collapsed_);
        list_->Freeze();
        list_->DeleteAllItems();
        wxFont bold = list_->GetFont();
        bold.SetWeight(wxFONTWEIGHT_BOLD);
        for (long i = 0; i < static_cast<long>(rows_.size()); ++i) {
            const auto& r = rows_[i];
            list_->InsertItem(i, U(g::with_status_dot(r.cells[0])));
            for (int c = 1; c < 5; ++c) list_->SetItem(i, c, U(r.cells[c]));
            g::RowColours rc = g::row_colours(r.status, static_cast<size_t>(i), g_dark);
            list_->SetItemBackgroundColour(i, C(rc.bg));
            list_->SetItemTextColour(i, C(rc.fg));
            if (r.bold) list_->SetItemFont(i, bold);
        }
        if (keep >= 0 && keep < list_->GetItemCount()) list_->SetItemState(keep, wxLIST_STATE_SELECTED, wxLIST_STATE_SELECTED);
        list_->Thaw();
        FitColumns();
    }

    // Columns always fill the list exactly: no horizontal scrollbar, no blank gap right of Health.
    void FitColumns() {
        int avail = list_->GetClientSize().GetWidth();     // client area: excludes a visible vertical scrollbar
        if (avail <= 0) return;
        const int pad = FromDIP(14);
        wxFont bold = list_->GetFont();
        bold.SetWeight(wxFONTWEIGHT_BOLD);
        std::vector<int> mins(5, 0), hdr(5, 0);
        for (int c = 0; c < 5; ++c) {
            wxListItem it;
            it.SetMask(wxLIST_MASK_TEXT);
            list_->GetColumn(c, it);
            hdr[c] = list_->GetTextExtent(it.GetText()).GetWidth() + pad;
        }
        wxClientDC dc(list_);
        for (const auto& r : rows_) {
            dc.SetFont(r.bold ? bold : list_->GetFont());
            for (int c = 0; c < 5; ++c) {
                std::string t = c == 0 ? g::with_status_dot(r.cells[0]) : r.cells[c];
                mins[c] = std::max(mins[c], dc.GetTextExtent(U(t)).GetWidth() + pad);
            }
        }
        auto w = g::fit_column_widths(mins, hdr, avail, 1);                // Model takes the slack
        for (int c = 0; c < 5; ++c)
            if (list_->GetColumnWidth(c) != w[c]) list_->SetColumnWidth(c, w[c]);
    }

    void Toggle(long i) {
        if (i < 0 || i >= static_cast<long>(rows_.size()) || rows_[i].kind != g::DisplayRow::ARRAY) return;
        const std::string& id = arrays_[rows_[i].array].id;
        if (!collapsed_.erase(id)) collapsed_.insert(id);
        Fill();
    }

    bool SelectFirstArray() {
        for (long i = 0; i < static_cast<long>(rows_.size()); ++i)
            if (rows_[i].kind == g::DisplayRow::ARRAY) {
                list_->SetItemState(i, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
                return true;
            }
        return false;
    }
    void SelectFirst() {
        if (list_->GetItemCount() > 0) list_->SetItemState(0, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED, wxLIST_STATE_SELECTED | wxLIST_STATE_FOCUSED);
    }
    void ShowDetails();
    void ApplyTheme();
    void SyncThemeMenu();

private:
    wxListCtrl* list_;
    std::vector<Result> results_;
    std::vector<RaidArray> arrays_;
    std::vector<g::DisplayRow> rows_;
    std::set<std::string> collapsed_;
    void OnClose(wxCloseEvent&);
    void BuildMenu();
};

// ------------------------------------------------------------------ tray
enum { ID_OPEN = wxID_HIGHEST + 1, ID_SCAN, ID_OPTIONS, ID_ABOUT, ID_SILENCE, ID_EXIT,
       ID_THEME_DARK = wxID_HIGHEST + 30, ID_THEME_LIGHT };
class TrayIcon : public wxTaskBarIcon {
public:
    TrayIcon();
    wxMenu* MakeMenu();

protected:
    wxMenu* CreatePopupMenu() override { return MakeMenu(); }
};

// ------------------------------------------------------------------ app
class HdmonApp : public wxApp {
public:
    bool OnInit() override;
    int OnExit() override;
#ifdef __WXOSX__
    void MacReopenApp() override { ShowWindow(); }
#endif

    void ShowWindow();
    void ShowOptions();
    void ShowAbout();
    void ScanNow();
    void ExitApp();
    void ChooseTheme(const std::string& theme);
    // Open alert windows (modeless) follow a theme switch too.
    void ApplyThemeAll() {
        for (wxWindow* w : wxTopLevelWindows)
            if (w != frame_ && dynamic_cast<AlertDialog*>(w)) apply_theme(w);
    }
    void SetSilenced(bool on) {   // alert window checkbox + tray menu item
        hdmon::set_silenced(on);
        Refresh();
    }
    void ShowTrayMenu() {
        if (tray_) {
            std::unique_ptr<wxMenu> m(tray_->MakeMenu());
            tray_->PopupMenu(m.get());
        }
    }

private:
    std::vector<std::string> from_json_;
    std::string config_, db_, open_;
    bool show_ = false;
    std::unique_ptr<wxSingleInstanceChecker> single_;
    TrayIcon* tray_ = nullptr;
    MainFrame* frame_ = nullptr;
    wxTimer timer_;
    std::thread worker_;
    std::atomic<bool> scanning_{false};
    bool dialog_open_ = false;
    bool have_ = false;
    ScanOutcome last_;
    g::GuiSettings settings_;

    json Config() const {
        try { return load_config(config_); } catch (...) { return default_config(); }
    }
    void ApplyTimer() { timer_.Start(settings_.scan_interval_minutes * 60 * 1000); }
    std::string StatusLine() const;
    void Refresh();
    void OnScanDone(ScanOutcome out);
    void Notify(const std::string& title, const std::string& body, bool error);
    void Restart();
    wxWindow* Owner() { return frame_ && frame_->IsShown() ? frame_ : nullptr; }
};

wxIMPLEMENT_APP_NO_MAIN(HdmonApp);

static void app_set_silenced(bool on) {
    wxGetApp().CallAfter([on] { wxGetApp().SetSilenced(on); });
}

TrayIcon::TrayIcon() {
    Bind(wxEVT_TASKBAR_LEFT_DCLICK, [](wxTaskBarIconEvent&) { wxGetApp().CallAfter([] { wxGetApp().ShowWindow(); }); });
#ifdef __WXGTK__
    Bind(wxEVT_TASKBAR_LEFT_DOWN, [](wxTaskBarIconEvent&) { wxGetApp().CallAfter([] { wxGetApp().ShowWindow(); }); });
#endif
}

wxMenu* TrayIcon::MakeMenu() {
    auto* m = new wxMenu;
    m->Append(ID_OPEN, "Open");
#ifdef __WXMSW__
    // Bold "Open" via the native default item. A custom item font would make wx owner-draw the whole menu, which
    // stays light in dark mode; the native menu follows the app theme (set_dark / msw_dark_menus).
    ::SetMenuDefaultItem(reinterpret_cast<HMENU>(m->GetHMenu()), ID_OPEN, FALSE);
#endif
    m->Append(ID_SCAN, "Scan Now");
    m->Append(ID_OPTIONS, "Options");
    m->Append(ID_ABOUT, "About");
    m->AppendSeparator();
    m->AppendCheckItem(ID_SILENCE, "Silence until next reboot")->Check(silenced());
    m->AppendSeparator();
    m->Append(ID_EXIT, "Exit");
    m->Bind(wxEVT_MENU, [](wxCommandEvent& e) {
        int id = e.GetId();
        wxGetApp().CallAfter([id] {
            auto& app = wxGetApp();
            if (id == ID_OPEN) app.ShowWindow();
            else if (id == ID_SCAN) app.ScanNow();
            else if (id == ID_OPTIONS) app.ShowOptions();
            else if (id == ID_ABOUT) app.ShowAbout();
            else if (id == ID_SILENCE) app.SetSilenced(!silenced());
            else if (id == ID_EXIT) app.ExitApp();
        });
    });
    return m;
}

void MainFrame::ShowDetails() {
    long sel = list_->GetNextItem(-1, wxLIST_NEXT_ALL, wxLIST_STATE_SELECTED);
    if (sel < 0 || sel >= static_cast<long>(rows_.size())) return;
    const auto& r = rows_[sel];
    if (r.kind == g::DisplayRow::ARRAY || (r.kind == g::DisplayRow::MEMBER && r.result < 0)) {
        DetailsDialog dlg(this, arrays_[r.array], results_);
        dlg.ShowModal();
        return;
    }
    if (r.result < 0) return;
    DetailsDialog dlg(this, results_[r.result]);
    dlg.ShowModal();
}
// Menu bar: File (Scan Now, Options, Exit) and Help > About (the tray menu keeps its own About item).
void MainFrame::BuildMenu() {
    auto* file = new wxMenu;
    file->Append(wxID_REFRESH, "&Scan Now\tF5");
    file->Append(wxID_PREFERENCES, "&Options");
    file->AppendSeparator();
    file->Append(wxID_EXIT, "E&xit");
    auto* view = new wxMenu;
    view->AppendRadioItem(ID_THEME_DARK, "&Dark");
    view->AppendRadioItem(ID_THEME_LIGHT, "&Light");
    auto* help = new wxMenu;
    help->Append(wxID_ABOUT, "&About Hard Drive Monitor");
    auto* bar = new wxMenuBar;
    bar->Append(file, "&File");
    bar->Append(view, "&View");
    bar->Append(help, "&Help");
    SetMenuBar(bar);
    Bind(wxEVT_MENU, [](wxCommandEvent&) { wxGetApp().CallAfter([] { wxGetApp().ScanNow(); }); }, wxID_REFRESH);
    Bind(wxEVT_MENU, [](wxCommandEvent&) { wxGetApp().CallAfter([] { wxGetApp().ShowOptions(); }); }, wxID_PREFERENCES);
    Bind(wxEVT_MENU, [](wxCommandEvent&) { wxGetApp().CallAfter([] { wxGetApp().ShowAbout(); }); }, wxID_ABOUT);
    Bind(wxEVT_MENU, [](wxCommandEvent&) { wxGetApp().CallAfter([] { wxGetApp().ExitApp(); }); }, wxID_EXIT);
    Bind(wxEVT_MENU, [](wxCommandEvent&) { wxGetApp().CallAfter([] { wxGetApp().ChooseTheme("dark"); }); }, ID_THEME_DARK);
    Bind(wxEVT_MENU, [](wxCommandEvent&) { wxGetApp().CallAfter([] { wxGetApp().ChooseTheme("light"); }); }, ID_THEME_LIGHT);
    SyncThemeMenu();
}

void MainFrame::SyncThemeMenu() {
    if (wxMenuBar* b = GetMenuBar()) {
        if (wxMenuItem* d = b->FindItem(ID_THEME_DARK)) d->Check(g_dark);
        if (wxMenuItem* l = b->FindItem(ID_THEME_LIGHT)) l->Check(!g_dark);
    }
}

void MainFrame::ApplyTheme() {
    apply_theme(this);
    SyncThemeMenu();
    Fill();
}

void MainFrame::OnClose(wxCloseEvent& e) {
    // Like the VB app: closing the window leaves the tray icon running. Without a tray, closing quits.
    if (wxTaskBarIcon::IsAvailable() && e.CanVeto()) { Hide(); e.Veto(); return; }
    wxGetApp().CallAfter([] { wxGetApp().ExitApp(); });
    e.Skip();
}

// ------------------------------------------------------------------ single instance: a new start kills the old copy
static std::string pid_path() { return data_dir() + "/hdmon-gui.pid"; }

static void kill_old_instance() {
    long pid = g::parse_pid_file(read_file(pid_path()));
    if (pid <= 0 || pid == static_cast<long>(wxGetProcessId())) return;
    std::string image;
#ifdef __WXMSW__
    HANDLE p = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!p) return;
    wchar_t buf[MAX_PATH * 2];
    DWORD n = MAX_PATH * 2;
    if (QueryFullProcessImageNameW(p, 0, buf, &n) && g::is_gui_image(S(wxString(buf, n)))) {
        TerminateProcess(p, 1);
        WaitForSingleObject(p, 2000);
    }
    CloseHandle(p);
#else
    char buf[4096];
#ifdef __APPLE__
    int n = proc_pidpath(static_cast<int>(pid), buf, sizeof buf);
#else
    ssize_t n = readlink(("/proc/" + std::to_string(pid) + "/exe").c_str(), buf, sizeof buf);
#endif
    if (n <= 0 || !g::is_gui_image(std::string(buf, static_cast<size_t>(n)))) return;
    kill(static_cast<pid_t>(pid), SIGTERM);
    for (int i = 0; i < 20 && kill(static_cast<pid_t>(pid), 0) == 0; ++i) wxMilliSleep(100);
    kill(static_cast<pid_t>(pid), SIGKILL);
#endif
}

bool HdmonApp::OnInit() {
    SetAppName("hard-drive-monitor");
    SetAppDisplayName("Hard Drive Monitor");
    for (int i = 1; i < argc; ++i) {
        std::string a = S(argv[i]);
        auto next = [&]() -> std::string { return i + 1 < argc ? S(argv[++i]) : std::string(); };
        if (a == "--from-json") from_json_.push_back(next());
        else if (a == "--config") config_ = next();
        else if (a == "--db") db_ = next();
        else if (a == "--open") open_ = next();
        else if (a == "--show") show_ = true;
    }
    if (config_.empty()) config_ = config_path();
    if (db_.empty()) db_ = default_db();
    wxInitAllImageHandlers();

    single_ = std::make_unique<wxSingleInstanceChecker>("hard-drive-monitor-gui-" + wxGetUserId());
    if (from_json_.empty() && single_->IsAnotherRunning()) {   // old copy running: kill it, take over
        kill_old_instance();
        for (int i = 0; i < 30 && single_->IsAnotherRunning(); ++i) {
            wxMilliSleep(100);
            single_ = std::make_unique<wxSingleInstanceChecker>("hard-drive-monitor-gui-" + wxGetUserId());
        }
    }
    if (from_json_.empty() && single_->IsAnotherRunning()) {
        wxMessageBox("Hard Drive Monitor is already running in the system tray.",
                     U(std::string("Hard Drive Monitor ") + GUI_VERSION));
        return false;
    }
    if (from_json_.empty()) {
        make_dirs(data_dir());
        write_file(pid_path(), std::to_string(static_cast<long>(wxGetProcessId())) + "\n");
    }
    cleanup_old_binaries();   // Windows: hdmon-gui.old.exe from a previous update
    SetExitOnFrameDelete(false);
    settings_ = g::load_gui_settings(Config());
    set_dark(settings_.theme != "light");

    // Update notices (opt-in [update] auto_check) go through the tray instead of notify-send.
    update_hooks().notify = [this](const std::string& t, const std::string& b) {
        CallAfter([this, t, b] { Notify(t, b, false); });
        return std::make_pair(true, std::string("tray"));
    };

    if (wxTaskBarIcon::IsAvailable()) {
        tray_ = new TrayIcon();
        tray_->SetIcon(tray_icon("UNKNOWN"),
                       U(silenced() ? g::tooltip_silenced(g::tooltip_scanning(GUI_VERSION)) : g::tooltip_scanning(GUI_VERSION)));
#ifdef __WXMSW__
        wxNotificationMessage::UseTaskBarIcon(tray_);
#endif
    }
    timer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { ScanNow(); });
    ApplyTimer();
    if (show_ || !tray_) ShowWindow();
    ScanNow();
    if (!open_.empty()) {
        CallAfter([this] {
            if (open_ == "options") ShowOptions();
            else if (open_ == "about") ShowAbout();
            else if (open_ == "tray-menu") ShowTrayMenu();
            else if (open_ == "details" || open_ == "raid") {
                ShowWindow();
                // details need data: retry until the first scan finished
                auto* t = new wxTimer();
                t->Bind(wxEVT_TIMER, [this, t](wxTimerEvent&) {
                    if (!have_) return;
                    t->Stop();
                    if (open_ == "raid" ? frame_->SelectFirstArray() : (frame_->SelectFirst(), true)) frame_->ShowDetails();
                    t->CallAfter([t] { delete t; });
                });
                t->Start(200);
            }
        });
    }
    return true;
}

int HdmonApp::OnExit() {
    timer_.Stop();
    if (from_json_.empty() && g::parse_pid_file(read_file(pid_path())) == static_cast<long>(wxGetProcessId()))
        std::remove(pid_path().c_str());
    if (worker_.joinable()) worker_.join();
    return wxApp::OnExit();
}

void HdmonApp::ShowWindow() {
    if (!frame_) {
        frame_ = new MainFrame();
        SetTopWindow(frame_);   // theme-change messages go to the real window, not the tray's hidden one
    }
    frame_->ShowScan(last_.results, last_.arrays, have_, scanning_, StatusLine());
    frame_->Show();
    if (frame_->IsIconized()) frame_->Iconize(false);
    frame_->Raise();
}

void HdmonApp::ShowOptions() {
    if (dialog_open_) return;
    dialog_open_ = true;
    settings_ = g::load_gui_settings(Config());
    bool was = autostart_enabled();
    int rc;
    g::GuiSettings res;
    bool run;
    {
        OptionsDialog dlg(Owner(), settings_, was);
        rc = dlg.ShowModal();
        res = dlg.Result();
        run = dlg.RunAtStart();
    }
    dialog_open_ = false;
    if (rc == OptionsDialog::ID_RESTART) { Restart(); return; }
    if (rc != wxID_OK) return;
    std::string err;
    if (run != was || run) {   // re-registering also refreshes the path if the app moved (VB behaviour)
        if (!set_autostart(run, self_exe_path(), &err))
            wxMessageBox(U("Could not change Start at login:\n" + err), "Options", wxOK | wxICON_WARNING, Owner());
    }
    if (!g::save_gui_settings(config_, res, &err))
        wxMessageBox(U("Could not save the options:\n" + err), "Options", wxOK | wxICON_WARNING, Owner());
    settings_ = res;
    set_dark(settings_.theme != "light");
    if (frame_) frame_->ApplyTheme();
    ApplyThemeAll();
    ApplyTimer();
}

void HdmonApp::ShowAbout() {
    if (dialog_open_) return;
    dialog_open_ = true;
    {
        AboutDialog dlg(Owner(), g::used_smartctl(last_.results, last_.meta));
        dlg.ShowModal();
    }
    dialog_open_ = false;
}

void HdmonApp::ChooseTheme(const std::string& theme) {
    settings_.theme = theme == "light" ? "light" : "dark";
    std::string err;
    g::save_gui_settings(config_, settings_, &err);
    set_dark(settings_.theme != "light");
    if (frame_) frame_->ApplyTheme();
    ApplyThemeAll();
}

void HdmonApp::Notify(const std::string& title, const std::string& body, bool error) {
    std::string b = body.size() > 250 ? body.substr(0, 247) + "..." : body;
#ifdef __WXMSW__
    if (tray_) { tray_->ShowBalloon(U(title), U(b), 15000, error ? wxICON_ERROR : wxICON_INFORMATION); return; }
#endif
    wxNotificationMessage n(U(title), U(b), nullptr, error ? wxICON_ERROR : wxICON_INFORMATION);
    n.Show(15);
}

void HdmonApp::ScanNow() {
    if (scanning_.exchange(true)) return;
    if (worker_.joinable()) worker_.join();
    Refresh();
    json cfg = Config();
    auto from = from_json_;
    std::string db = db_;
    worker_ = std::thread([this, cfg, from, db] {
        ScanOutcome out;
        try {
            Scan sc = scan(cfg, from);
            out.results = std::move(sc.results);
            out.arrays = std::move(sc.arrays);
            out.meta = std::move(sc.meta);
            if (from.empty()) {   // like the CLI: --from-json runs are not recorded
                History h(db);
                Changes ach;
                Changes ch = h.record(out.results, jstr(out.meta, "source").value_or("live"), "", &out.arrays, &ach);
                out.alerts = build_alerts(out.results, ch);
                for (auto& a : build_array_alerts(out.arrays, out.results, ach)) out.alerts.push_back(a);
                out.alerts = filter_alerts(cfg, out.alerts);   // [alerts] min_level
                if (!out.alerts.empty() && truthy(jget(jget(cfg, "email"), "enabled")) &&
                    g::load_gui_settings(cfg).alert_on_danger) {
                    send_email(cfg, "Hard Drive Monitor", alert_text(out.alerts));
                }
                scheduled_update_check(cfg, db, true, static_cast<int64_t>(std::time(nullptr)), UpdateFlavor::Gui);
            }
        } catch (const std::exception& e) {
            out.error = e.what();
        }
        out.finished = local_now_hms().substr(11, 5);
        wxGetApp().CallAfter([out] { wxGetApp().OnScanDone(out); });
    });
}

std::string HdmonApp::StatusLine() const {
    if (scanning_) return "Scanning drives...";
    if (!last_.error.empty()) return "Last scan failed: " + replace_all(last_.error, "\n", " ");
    if (!have_) return "";
    std::string s = "Last scan " + last_.finished + "  \u00B7  " + std::to_string(last_.results.size()) + " drive(s)" +
                    (last_.arrays.empty() ? std::string() : ", " + std::to_string(last_.arrays.size()) + " RAID array(s)") +
                    "  \u00B7  worst: " + g::status_label(g::tray_status(last_.results, last_.arrays));
    std::string src = g::source_text(last_.results, last_.meta);
    if (!src.empty()) s += "  \u00B7  " + src;
    if (auto w = jstr(last_.meta, "warning")) s += "  \u00B7  " + *w;
    for (auto& [d, a] : last_.results)
        for (auto& n : d.notes)
            if (contains(n, "Needs elevated rights")) return s + "  \u00B7  some drives need admin/root rights: " + elevation_hint();
    return s;
}

void HdmonApp::Refresh() {
    if (tray_) {
        const size_t limit = current_os() == OS::Windows ? 127 : 1000;
        const bool quiet = silenced();
        auto tip = [&](const std::string& t) { return U(quiet ? g::tooltip_silenced(t, limit) : t); };
        if (scanning_ && !have_) tray_->SetIcon(tray_icon("UNKNOWN"), tip(g::tooltip_scanning(GUI_VERSION)));
        else if (!last_.error.empty()) tray_->SetIcon(tray_icon("UNKNOWN"), tip(g::tooltip_failed(GUI_VERSION)));
        else if (have_)
            tray_->SetIcon(tray_icon(g::tray_status(last_.results, last_.arrays)),
                           tip(g::tooltip_text(last_.results, last_.arrays, GUI_VERSION, quiet ? std::string::npos : limit)));
    }
    if (frame_) frame_->ShowScan(last_.results, last_.arrays, have_, scanning_, StatusLine());
}

void HdmonApp::OnScanDone(ScanOutcome out) {
    if (worker_.joinable()) worker_.join();
    scanning_ = false;
    bool ok = out.error.empty();
    auto alerts = out.alerts;
    last_ = std::move(out);
    if (ok) have_ = true;
    else last_.results.clear(), have_ = true;
    Refresh();
    settings_ = g::load_gui_settings(Config());
    std::vector<Alert> danger, info;
    for (auto& a : alerts) (a.severity == "OK" ? info : danger).push_back(a);   // OK = RAID rebuild complete
    if (!alerts.empty() && silenced()) {   // "Silence until next reboot": recorded in history.db, no pop-ups
        std::fprintf(stderr, "hdmon-gui: %zu alert(s) silenced until next reboot\n", alerts.size());
        return;
    }
    if (!danger.empty() && settings_.alert_on_danger) {
        Notify("Hard Drive Monitor", alert_text(danger), true);
        auto* dlg = new AlertDialog(danger);
        dlg->Show();
        dlg->Raise();
    }
    if (!info.empty() && settings_.alert_on_danger) Notify("Hard Drive Monitor", alert_text(info), false);
}

void HdmonApp::Restart() {
    std::string exe = self_exe_path();
    single_.reset();   // let the new copy start
    wxExecute(U("\"" + exe + "\""), wxEXEC_ASYNC);
    ExitApp();
}

void HdmonApp::ExitApp() {
    timer_.Stop();
    if (tray_) {
        tray_->RemoveIcon();
        tray_->Destroy();
        tray_ = nullptr;
    }
    if (frame_) {
        frame_->Destroy();
        frame_ = nullptr;
    }
    ExitMainLoop();
}

// ------------------------------------------------------------------ entry points
#ifdef __WXMSW__
int WINAPI WinMain(HINSTANCE h, HINSTANCE prev, LPSTR, int show) {
    for (int i = 1; i < __argc; ++i) {
        std::string a = __argv[i];
        if (a == "--version") {
            // GUI subsystem: print to a parent console if there is one.
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                FILE* f = nullptr;
                freopen_s(&f, "CONOUT$", "w", stdout);
            }
            std::printf("Hard Drive Monitor (hdmon-gui) %s\n%s\n\n%s", GUI_VERSION, COPYRIGHT_ASCII, SUPPORT_TEXT);
            std::fflush(stdout);
            return 0;
        }
    }
    return wxEntry(h, prev, nullptr, show);
}
#else
int main(int argc, char** argv) {
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--version") {
            std::printf("Hard Drive Monitor (hdmon-gui) %s\n%s\n\n%s", GUI_VERSION, COPYRIGHT_ASCII, SUPPORT_TEXT);
            return 0;
        }
        if (a == "-h" || a == "--help") {
            std::printf("usage: hdmon-gui [--show] [--from-json FILE_OR_DIR]... [--config FILE] [--db FILE]\n"
                        "                 [--open options|about|details|raid|tray-menu] [--version]\n\n"
                        "Hard Drive Monitor desktop app: tray icon (app icon inside a status circle), drive list,\n"
                        "hourly background scans. The command-line tool is `hdmon`.\n\n%s", SUPPORT_TEXT);
            return 0;
        }
    }
    return wxEntry(argc, argv);
}
#endif
