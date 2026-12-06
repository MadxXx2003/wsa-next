// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: layout, window placement and painting.
#include "gui/MainWindow.h"
#include "gui/MainWindowDetail.h"
#include "support/Settings.h"
#include "support/Signature.h"
#include "support/Text.h"
#include <algorithm>
#include <cmath>
#include <format>

namespace WN::Ui {
using namespace MainWindowDetail;
namespace {

constexpr std::size_t kMinComponentRows = 7;
constexpr float kReleaseH = kPad + kTitleH + kMetaH + 12 + 3 * kRowH + 2 * 6 + 12 + 4 + 12 + kButtonH + kPad;

float LowerCardsHeight(std::size_t components) {
    const float system = kPad + kHeaderH + 8 + 6 * kSystemRowH + kPad - 6;  // the sixth: Google Play
    const float list = kPad + kHeaderH + 8 + static_cast<float>(std::max(components, kMinComponentRows)) * kComponentRowH + kPad;
    return std::max(system, list);
}

D2D1_COLOR_F LevelColor(Level level) {
    return level == Level::Error     ? Color::Critical
           : level == Level::Warning ? Color::Caution
           : level == Level::Success ? Color::Success
                                     : Color::Text2;
}

}  // namespace

float MainWindow::ContentHeight(bool withLog) const {
    const std::size_t components = m_manifest ? m_manifest->components.size() : 0;
    return 4 + kBarH + 6 + kReleaseH + 10 + LowerCardsHeight(components) + 6 + 28 + kMargin + (withLog ? kLogH : 0);
}

float MainWindow::ButtonWidth() const {
    float widest = m_fonts.F(kButtonW);
    // One width for every button of the right-hand columns, the two on the menu bar's line included.
    for (UINT id : {CmdCancel, CmdLaunch, CmdInstall, CmdChangeFolder, CmdBtToggle, CmdUpdateApp, CmdApps, CmdSupport}) {
        wchar_t text[128]{};
        GetWindowTextW(GetDlgItem(m_hwnd, static_cast<int>(id)), text, static_cast<int>(std::size(text)));
        const auto look = m_looks.find(id);
        const float icon = look != m_looks.end() && look->second.icon ? m_fonts.F(22) : 0;
        widest = std::max(widest, TextWidth(m_fonts, Font::Body, text) + icon + m_fonts.F(30));
    }
    return std::ceil(widest);
}

void MainWindow::Layout() {
    if (!m_log.hwnd()) return;
    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    const auto& f = m_fonts;
    // The apps panel, while open, stands beside everything else at the right; W is the width left
    // of it (the menu bar, the cards, the log).
    m_appsWidth = m_apps.IsOpen() ? static_cast<int>(std::lround(AppsWidth(static_cast<float>(rc.right)))) : 0;
    const float W = static_cast<float>(rc.right - m_appsWidth), H = static_cast<float>(rc.bottom);
    const float m = f.F(kMargin), p = f.F(kPad), bw = ButtonWidth(), bh = f.F(kButtonH), gap = f.F(kGap), row = f.F(kRowH);
    auto place = [&](UINT id, D2D1_RECT_F r) {
        SetWindowPos(GetDlgItem(m_hwnd, static_cast<int>(id)), nullptr, static_cast<int>(std::lround(r.left)),
                     static_cast<int>(std::lround(r.top)), static_cast<int>(std::lround(r.right - r.left)),
                     static_cast<int>(std::lround(r.bottom - r.top)), SWP_NOZORDER | SWP_NOACTIVATE);
    };

    m_menu.Layout(f.F(6), f.F(4), f.F(kBarH));
    // On the menu bar's line, centred on the menu's text: "Support" right above the card's right-hand
    // column (Change, Bluetooth, Repair) and, while a newer WSA-Next is out, "Update app" above the
    // next one (Launch) - the same width and the same edges, in every language. "Apps" takes the
    // next free column to the left: above Launch, or above Cancel while "Update app" is there.
    {
        const float h = f.F(26), mid = f.F(4 + kBarH / 2), right = W - m - p;
        auto column = [&](UINT id, float index) {
            place(id, {right - (index + 1) * bw - index * gap, mid - h / 2, right - index * (bw + gap), mid + h / 2});
        };
        column(CmdSupport, 0);
        column(CmdUpdateApp, 1);
        column(CmdApps, m_appUpdate.empty() ? 1.0f : 2.0f);
        ShowWindow(GetDlgItem(m_hwnd, CmdUpdateApp), m_appUpdate.empty() ? SW_HIDE : SW_SHOWNA);
        // The apps panel is a card like the others: the cards' margin at the right and the foot,
        // its top on the line of these buttons' tops, its left the cards' margin away from them.
        m_apps.Place({rc.right - m_appsWidth, static_cast<LONG>(std::lround(mid - h / 2)), rc.right - static_cast<LONG>(std::lround(m)),
                      rc.bottom - static_cast<LONG>(std::lround(m))});
    }
    float y = f.F(4 + kBarH + 6);

    // Release card
    const float left = m + p, right = W - m - p;
    m_releaseCard = {m, y, W - m, y + f.F(kReleaseH)};
    float cy = y + p;
    m_titleRect = {left, cy, right, cy + f.F(kTitleH)};
    cy += f.F(kTitleH);
    m_metaRect = {left, cy, right, cy + f.F(kMetaH)};
    cy += f.F(kMetaH + 12);
    m_labelWidth = f.F(80);
    for (UINT id : {IDS_LABEL_SOURCE, IDS_LABEL_FOLDER, IDS_LABEL_DOWNLOAD})
        m_labelWidth = std::max(m_labelWidth, std::ceil(TextWidth(f, Font::Label, Text::Get(id)) + f.F(16)));
    m_rowSource = {left, cy, right, cy + row};
    place(CmdSourceMenu, {left + m_labelWidth, cy, right, cy + row});
    cy += row + f.F(6);
    m_rowFolder = {left, cy, right - bw - gap, cy + row};
    place(CmdChangeFolder, {right - bw, cy, right, cy + row});
    cy += row + f.F(6);
    m_rowDownload = {left, cy, right - bw - gap, cy + row};
    place(CmdBtToggle, {right - bw, cy, right, cy + row});
    cy += row + f.F(12);
    m_progressRect = {left, cy, right, cy + f.F(4)};
    cy += f.F(4 + 12);
    place(CmdInstall, {right - bw, cy, right, cy + bh});
    place(CmdLaunch, {right - 2 * bw - gap, cy, right - bw - gap, cy + bh});
    place(CmdCancel, {right - 3 * bw - 2 * gap, cy, right - 2 * bw - 2 * gap, cy + bh});
    m_statusRect = {left, cy, right - 3 * bw - 2 * gap - f.F(12), cy + bh};

    // Log expander and log at the bottom. The cards above keep the height their rows need; the log
    // takes what is left, up to its own height (the smallest window leaves it kLogMinH).
    const float spare = H - f.F(ContentHeight(false)) - f.F(4);
    const float logH = m_logVisible ? std::max(f.F(60), std::min({f.F(kLogH), H * 0.4f, spare})) : 0;
    const float expanderH = f.F(28);
    const float expanderTop = H - m - logH - expanderH - (m_logVisible ? f.F(4) : 0);
    place(CmdExpand, {m - f.F(4), expanderTop, m + f.F(160), expanderTop + expanderH});
    if (m_logVisible) {
        m_logCard = {m, expanderTop + expanderH + f.F(4), W - m, H - m};
        place(kIdLog, Inset(m_logCard, f.F(4), f.F(4)));
    }

    // This PC (left) and Components (right) share the space between.
    y = m_releaseCard.bottom + f.F(10);
    const float bottom = std::max(y + f.F(80), expanderTop - f.F(6));
    const float split = m + (W - 2 * m - f.F(10)) * 0.46f;
    m_systemCard = {m, y, split, bottom};
    m_componentsCard = {split + f.F(10), y, W - m, bottom};

    // Google Play registration: a compact button at the right of the card's sixth row.
    {
        HWND button = GetDlgItem(m_hwnd, CmdRegister);
        wchar_t text[64]{};
        GetWindowTextW(button, text, static_cast<int>(std::size(text)));
        m_registerWidth = std::ceil(TextWidth(f, Font::Body, text) + f.F(22 + 30));
        const float rowTop = y + p + f.F(kHeaderH + 8 + 5 * kSystemRowH);
        const float top = rowTop + (f.F(kSystemRowH) - bh) / 2;
        place(CmdRegister, {split - p - m_registerWidth, top, split - p, top + bh});
        // Not over the card's edge when a screen is too low for the whole card (a maximized window).
        const bool fits = top + bh <= m_systemCard.bottom - f.F(4);
        ShowWindow(button, ShowsGooglePlay() && fits ? SW_SHOWNA : SW_HIDE);
    }
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

bool MainWindow::ShowsGooglePlay() const {
    // An installed WSA-Next whose release (as the source offers it) carries Google's apps.
    return m_system && m_system->package && (!m_manifest || m_manifest->variant.find(L"Google") != std::wstring::npos);
}

void MainWindow::SetLogVisible(bool visible, bool resizeWindow) {
    if (visible == m_logVisible) return;
    m_logVisible = visible;
    Settings::WriteDword(L"LogVisible", visible ? 1 : 0);
    if (visible) m_unread = 0;
    m_looks[CmdExpand].expanded = visible;
    m_looks[CmdExpand].badge.clear();
    ShowWindow(m_log.hwnd(), visible ? SW_SHOW : SW_HIDE);
    ButtonStateChanged(CmdExpand);
    if (resizeWindow && !IsZoomed(m_hwnd) && !IsIconic(m_hwnd)) {
        // Grow / shrink the window by the log height (like "More details" in the copy dialog).
        RECT wr{};
        GetWindowRect(m_hwnd, &wr);
        const int delta = m_fonts.S(static_cast<int>(kLogH)) * (visible ? 1 : -1);
        MONITORINFO mi{sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        int height = wr.bottom - wr.top + delta;
        int top = wr.top;
        if (top + height > mi.rcWork.bottom) top = std::max<int>(mi.rcWork.top, mi.rcWork.bottom - height);
        height = std::min<int>(height, mi.rcWork.bottom - mi.rcWork.top);
        SetWindowPos(m_hwnd, nullptr, wr.left, top, wr.right - wr.left, height, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    Layout();
    InvalidateRect(GetDlgItem(m_hwnd, CmdExpand), nullptr, FALSE);
}

namespace {

// The work area (the screen without the taskbar) of the monitor a rectangle is on, or nearest to.
RECT WorkArea(const RECT& r) {
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi);
    return mi.rcWork;
}

bool Inside(const RECT& r, const RECT& area) {
    return r.left >= area.left && r.top >= area.top && r.right <= area.right && r.bottom <= area.bottom;
}

// `r`, no larger than `area`, centred on it.
RECT CentredIn(const RECT& r, const RECT& area) {
    const LONG w = std::min(r.right - r.left, area.right - area.left), h = std::min(r.bottom - r.top, area.bottom - area.top);
    const LONG x = area.left + (area.right - area.left - w) / 2, y = area.top + (area.bottom - area.top - h) / 2;
    return {x, y, x + w, y + h};
}

}  // namespace

void MainWindow::RestorePlacement(int showCommand) {
    const UINT dpi = GetDpiForWindow(m_hwnd);
    RECT window{0, 0, MulDiv(720, static_cast<int>(dpi), 96), MulDiv(static_cast<int>(ContentHeight(m_logVisible)), static_cast<int>(dpi), 96)};
    AdjustWindowRectExForDpi(&window, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi);
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
    window = CentredIn(window, mi.rcWork);

    // The saved place (screen pixels) and the work area of the screen it was on. The same screen,
    // the window wholly on it: there again. Another screen (one unplugged, another resolution) or
    // partly off it: the saved size, no larger than the screen, centred on the nearest screen.
    // Older settings name no screen: centred too, once.
    int sx = 0, sy = 0, sw = 0, sh = 0;
    RECT was{};
    const std::wstring saved = Settings::Read(L"WindowRect");
    const int read = swscanf_s(saved.c_str(), L"%d %d %d %d %ld %ld %ld %ld", &sx, &sy, &sw, &sh, &was.left, &was.top, &was.right, &was.bottom);
    if (read >= 4 && sw > 200 && sh > 200) {
        const RECT r{sx, sy, sx + sw, sy + sh};
        const RECT work = WorkArea(r);
        const bool sameScreen = read == 8 && EqualRect(&was, &work);
        window = sameScreen && Inside(r, work) ? r : CentredIn(r, work);
    }
    SetWindowPos(m_hwnd, nullptr, window.left, window.top, window.right - window.left, window.bottom - window.top, SWP_NOZORDER | SWP_NOACTIVATE);
    Layout();
    ShowWindow(m_hwnd, showCommand == SW_SHOWMINIMIZED || showCommand == SW_MINIMIZE ? SW_SHOWNORMAL : showCommand);
    UpdateWindow(m_hwnd);
}

// A screen unplugged or plugged in, its resolution or the taskbar changed: a window no longer
// wholly on its screen is centred on it (maximized and minimized ones Windows places itself).
void MainWindow::KeepOnScreen() {
    if (IsZoomed(m_hwnd) || IsIconic(m_hwnd)) return;
    RECT r{};
    GetWindowRect(m_hwnd, &r);
    const RECT work = WorkArea(r);
    if (Inside(r, work)) return;
    const RECT centred = CentredIn(r, work);
    SetWindowPos(m_hwnd, nullptr, centred.left, centred.top, centred.right - centred.left, centred.bottom - centred.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

// A share of the window, within bounds (the window's minimum leaves the cards theirs, WM_GETMINMAXINFO).
float MainWindow::AppsWidth(float client) const {
    return std::clamp(client * kAppsShare, m_fonts.F(kAppsMinW), m_fonts.F(kAppsMaxW));
}

namespace {

// Snapped to a side or a corner of the screen (Windows 10 2004 and later): its size is Windows'.
bool Arranged(HWND hwnd) {
    using Function = BOOL(WINAPI*)(HWND);
    static const auto function = reinterpret_cast<Function>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "IsWindowArranged"));
    return function && function(hwnd);
}

}  // namespace

// The panel stands beside the cards: opening it widens the window by the panel's width (to the left
// as well, where the screen ends), closing it narrows the window back - to exactly where it was if
// nothing moved it meanwhile. A maximized or snapped window keeps its size: the cards make room.
void MainWindow::FitApps(bool open) {
    if (IsIconic(m_hwnd)) return;
    // Maximized, the window changes the place it restores to instead of itself. That place is in
    // work-area coordinates; m_beforeApps and m_withApps are screen ones, as the window's own.
    const bool zoomed = IsZoomed(m_hwnd);
    WINDOWPLACEMENT wp{sizeof wp};
    if (zoomed && !GetWindowPlacement(m_hwnd, &wp)) {
        Layout();
        return;
    }
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    const LONG dx = mi.rcWork.left - mi.rcMonitor.left, dy = mi.rcWork.top - mi.rcMonitor.top;
    RECT now{}, wr{};
    GetWindowRect(m_hwnd, &now);
    if (zoomed) {
        wr = wp.rcNormalPosition;
        OffsetRect(&wr, dx, dy);
    } else {
        wr = now;
    }
    auto apply = [&](const RECT& r) {
        if (zoomed) {
            wp.rcNormalPosition = r;
            OffsetRect(&wp.rcNormalPosition, -dx, -dy);
            SetWindowPlacement(m_hwnd, &wp);
        } else {
            SetWindowPos(m_hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
    };
    if (open) {
        m_appsGrowth = 0;
        if (zoomed || !Arranged(m_hwnd)) {
            RECT client{};
            GetClientRect(m_hwnd, &client);
            // Grown by g, the client area is client + g wide and the panel takes AppsWidth of that:
            // g = share * (client + g), within the panel's bounds. (The frame is as wide maximized.)
            const float cards = static_cast<float>(wr.right - wr.left - (now.right - now.left - client.right));
            const float grow = std::clamp(cards * kAppsShare / (1.0f - kAppsShare), m_fonts.F(kAppsMinW), m_fonts.F(kAppsMaxW));
            const RECT work = WorkArea(wr);
            const LONG width = std::min<LONG>(wr.right - wr.left + std::lround(grow), work.right - work.left);
            const LONG left = std::max(work.left, std::min(wr.left, work.right - width));
            m_beforeApps = wr;
            m_appsGrowth = width - (wr.right - wr.left);
            m_withApps = {left, wr.top, left + width, wr.bottom};
            apply(m_withApps);
            if (!zoomed) GetWindowRect(m_hwnd, &m_withApps);  // where Windows put it
        }
    } else if (m_appsGrowth > 0) {
        // Untouched since, it goes back exactly; resized, it loses what the panel takes.
        if (EqualRect(&wr, &m_withApps)) apply(m_beforeApps);
        else apply({wr.left, wr.top, wr.right - (zoomed ? m_appsGrowth : m_appsWidth), wr.bottom});
        m_appsGrowth = 0;
    }
    Layout();
}

void MainWindow::SavePlacement() {
    WINDOWPLACEMENT wp{sizeof wp};
    if (!GetWindowPlacement(m_hwnd, &wp)) return;
    // The normal place is in work-area coordinates (they differ while the taskbar is at the top or
    // the left): in screen ones, as RestorePlacement sets it, with the work area of its screen.
    MONITORINFO mi{sizeof mi};
    GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    RECT r = wp.rcNormalPosition;
    OffsetRect(&r, mi.rcWork.left - mi.rcMonitor.left, mi.rcWork.top - mi.rcMonitor.top);
    // The next start opens without the apps panel: where the window was before it grew for it, or
    // (resized since) without the width the panel takes.
    if (m_apps.IsOpen() && m_appsGrowth > 0) {
        if (EqualRect(&r, &m_withApps)) r = m_beforeApps;
        else r.right -= IsZoomed(m_hwnd) ? m_appsGrowth : m_appsWidth;
    }
    const RECT work = WorkArea(r);
    Settings::Write(L"WindowRect", std::format(L"{} {} {} {} {} {} {} {}", r.left, r.top, r.right - r.left, r.bottom - r.top, work.left,
                                               work.top, work.right, work.bottom));
}

void MainWindow::Paint() {
    PaintScope ps(m_hwnd);
    RECT client{};
    GetClientRect(m_hwnd, &client);
    m_tips.Cut().clear();
    Ui::Paint(ps.dc(), client, m_fonts, [&](Canvas& c) {
        c.CollectCut(&m_tips.Cut());
        c.Clear(Graphics::Get().Base());
        m_menu.Paint(c);
        PaintReleaseCard(c);
        PaintSystemCard(c);
        PaintComponentsCard(c);
        if (m_logVisible) {
            c.Fill(m_logCard, Color::Card, m_fonts.F(kRadius));
            c.Stroke(m_logCard, Color::CardStroke, m_fonts.F(kRadius));
        }
    });
}

void MainWindow::PaintReleaseCard(Canvas& c) {
    const auto& f = m_fonts;
    c.Fill(m_releaseCard, Color::Card, f.F(kRadius));
    c.Stroke(m_releaseCard, Color::CardStroke, f.F(kRadius));

    // Title with a green Android mark, installed release on the right.
    const float dot = f.F(5);
    c.Circle({m_titleRect.left + dot, (m_titleRect.top + m_titleRect.bottom) / 2}, dot, Color::AccentText);
    const D2D1_RECT_F title{m_titleRect.left + 3 * dot, m_titleRect.top, m_titleRect.right, m_titleRect.bottom};
    c.Text(Text::Get(IDS_CARD_RELEASE), title, Font::Title, Color::Text);
    c.Text(InstalledText(), m_titleRect, Font::Caption, m_state.version.empty() ? Color::Text3 : Color::Success, Align::Right);
    c.Text(MetaText(), {title.left, m_metaRect.top, m_metaRect.right, m_metaRect.bottom}, Font::Caption,
           m_manifest || m_manifestError.empty() ? Color::Text2 : Color::Caution);

    auto label = [&](const D2D1_RECT_F& r, UINT id) {
        c.Text(Text::Get(id), {r.left, r.top, r.left + m_labelWidth, r.bottom}, Font::Label, Color::Text3);
    };
    label(m_rowSource, IDS_LABEL_SOURCE);
    label(m_rowFolder, IDS_LABEL_FOLDER);
    c.Text(m_folder.wstring(), {m_rowFolder.left + m_labelWidth, m_rowFolder.top, m_rowFolder.right, m_rowFolder.bottom}, Font::Body,
           Color::Text);
    label(m_rowDownload, IDS_LABEL_DOWNLOAD);
    c.Text(SummaryText(), {m_rowDownload.left + m_labelWidth, m_rowDownload.top, m_rowDownload.right, m_rowDownload.bottom}, Font::Body,
           Color::Text);

    // Progress: track, determinate fill (animated) or an indeterminate sliding segment.
    const D2D1_RECT_F& t = m_progressRect;
    const float radius = (t.bottom - t.top) / 2;
    c.Fill(t, Color::Track, radius);
    const D2D1_COLOR_F fill = m_failed ? Color::Critical : (m_finished && !m_busy) ? Color::Success : Color::AccentText;
    if ((m_busy || m_refreshing) && m_progress.permille < 0) {
        const float width = t.right - t.left, segment = width * 0.28f;
        const float phase = static_cast<float>((GetTickCount64() - m_animStart) % 1600) / 1600.0f;
        const float x = t.left - segment + (width + segment) * phase;
        c.PushClip(t);
        c.Fill({std::max(x, t.left), t.top, std::min(x + segment, t.right), t.bottom}, fill, radius);
        c.PopClip();
    } else if (m_shown > 0.001f) {
        c.Fill({t.left, t.top, t.left + (t.right - t.left) * std::min(m_shown, 1.0f), t.bottom}, fill, radius);
    }
    c.Text(m_status, m_statusRect, Font::Caption, LevelColor(m_statusLevel));
}

void MainWindow::PaintSystemCard(Canvas& c) {
    const auto& f = m_fonts;
    const D2D1_RECT_F& card = m_systemCard;
    c.Fill(card, Color::Card, f.F(kRadius));
    c.Stroke(card, Color::CardStroke, f.F(kRadius));
    const float left = card.left + f.F(kPad), right = card.right - f.F(kPad);
    float y = card.top + f.F(kPad);
    c.Text(Text::Get(IDS_CARD_SYSTEM), {left, y, right, y + f.F(kHeaderH)}, Font::Strong, Color::Text);
    y += f.F(kHeaderH + 8);

    // A row: status mark, label, value; the note (what the installation will change) sits right of the label.
    for (const SystemRow& row : SystemRows()) {
        const D2D1_COLOR_F color = row.mark == RowMark::Ok ? Color::Success : row.mark == RowMark::Todo ? Color::Caution
                                   : row.mark == RowMark::Bad || row.mark == RowMark::Alert ? Color::Critical : Color::Text3;
        const wchar_t glyph = row.mark == RowMark::Ok ? Icon::StatusOk : row.mark == RowMark::Bad ? Icon::StatusError
                              : row.mark == RowMark::Alert ? Icon::StatusWarn : row.mark == RowMark::Todo ? Icon::Info : Icon::Refresh;
        const float icon = f.F(22);
        c.Text(std::wstring(1, glyph), {left, y + f.F(2), left + icon, y + f.F(20)}, Font::IconSmall, color, Align::Left);
        const std::wstring label = Text::Get(row.label);
        c.Text(label, {left + icon, y, right, y + f.F(18)}, Font::Label, Color::Text3);
        if (!row.note.empty()) {
            const float x = left + icon + c.Width(label, Font::Label) + f.F(12);
            c.Text(row.note, {x, y, right, y + f.F(18)}, Font::Caption, Color::Caution, Align::Right);
        }
        const float reserve = row.label == IDS_SYS_GOOGLE ? m_registerWidth + f.F(8) : 0;  // the Register button
        c.Text(row.value, {left + icon, y + f.F(18), right - reserve, y + f.F(kSystemRowH - 4)}, Font::Body,
               row.mark == RowMark::Bad || row.mark == RowMark::Alert ? Color::Critical : Color::Text);
        y += f.F(kSystemRowH);
    }
}

std::vector<MainWindow::SystemRow> MainWindow::SystemRows() const {
    std::vector<SystemRow> rows;
    auto row = [&](UINT label, std::wstring value, RowMark mark, std::wstring note = {}) {
        rows.push_back({label, std::move(value), mark, std::move(note)});
    };
    if (!m_system) {
        for (UINT id : {IDS_SYS_WINDOWS, IDS_SYS_VMP, IDS_SYS_DEVMODE, IDS_SYS_PACKAGE, IDS_SYS_BLUETOOTH})
            row(id, Text::Get(IDS_SYS_READING), RowMark::Wait);
        return rows;
    }
    const Core::SystemInfo& s = *m_system;
    if (!s.Supported()) row(IDS_SYS_WINDOWS, s.Version(), RowMark::Bad, Text::Get(IDS_SYS_UNSUPPORTED));
    else if (s.NeedsPatch()) row(IDS_SYS_WINDOWS, s.Version(), RowMark::Todo, Text::Get(IDS_SYS_PATCH));
    else row(IDS_SYS_WINDOWS, s.Version(), RowMark::Ok);

    if (s.virtualizationOff) row(IDS_SYS_VMP, Text::Get(IDS_SYS_VIRT_OFF), RowMark::Alert, Text::Get(IDS_SYS_VIRT_HINT));
    else if (!s.virtualMachinePlatform) row(IDS_SYS_VMP, Text::Get(IDS_UNKNOWN), RowMark::Wait);
    else if (*s.virtualMachinePlatform) row(IDS_SYS_VMP, Text::Get(IDS_SYS_ENABLED), RowMark::Ok);
    else row(IDS_SYS_VMP, Text::Get(IDS_SYS_DISABLED), RowMark::Todo, Text::Get(IDS_SYS_VMP_OFF));
    if (s.developerMode) row(IDS_SYS_DEVMODE, Text::Get(IDS_SYS_DEVMODE_ON), RowMark::Ok);
    else row(IDS_SYS_DEVMODE, Text::Get(IDS_SYS_DEVMODE_DISABLED), RowMark::Todo, Text::Get(IDS_SYS_DEVMODE_OFF));

    std::error_code ec;
    const std::wstring replaced = Text::Get(IDS_SYS_PKG_REPLACED);
    if (!s.package) row(IDS_SYS_PACKAGE, Text::Get(IDS_SYS_PKG_NONE), RowMark::Todo);
    else if (!s.package->developmentMode) row(IDS_SYS_PACKAGE, Text::Format(IDS_SYS_PKG_STORE, s.package->version), RowMark::Todo, replaced);
    else if (std::filesystem::equivalent(s.package->location, m_folder, ec)) row(IDS_SYS_PACKAGE, Text::Format(IDS_SYS_PKG_OURS, s.package->version), RowMark::Ok);
    else row(IDS_SYS_PACKAGE, Text::Format(IDS_SYS_PKG_FOLDER, s.package->version, s.package->location.wstring()), RowMark::Todo, replaced);

    // Bluetooth for Android: the PC's adapter through the background bridge.
    if (!m_btKnown) {
        row(IDS_SYS_BLUETOOTH, Text::Get(IDS_SYS_READING), RowMark::Wait);
    } else if (!m_btAdapter) {
        row(IDS_SYS_BLUETOOTH, Text::Get(IDS_SYS_BT_NONE), RowMark::Wait);
    } else if (!Signature::OfficialFeatures()) {
        row(IDS_SYS_BLUETOOTH, Text::Get(IDS_SYS_BT_UNOFFICIAL), RowMark::Wait);
    } else if (m_release == Core::Release::State::Checking) {
        row(IDS_SYS_BLUETOOTH, Text::Get(IDS_SYS_BT_CHECKING), RowMark::Wait);
    } else if (m_release == Core::Release::State::Unsigned || m_release == Core::Release::State::Modified) {
        row(IDS_SYS_BLUETOOTH, Text::Get(IDS_SYS_BT_RELEASE), RowMark::Wait);
    } else if (m_btRunning) {
        row(IDS_SYS_BLUETOOTH, Text::Get(m_btConnected ? IDS_SYS_BT_CONNECTED : IDS_SYS_BT_ON), m_btConnected ? RowMark::Ok : RowMark::Wait,
            m_btAutostart ? Text::Get(IDS_SYS_BT_AUTOSTART) : std::wstring());
    } else {
        row(IDS_SYS_BLUETOOTH, Text::Get(IDS_SYS_BT_OFF), RowMark::Todo, Text::Get(IDS_SYS_BT_HINT));
    }

    // Google Play: Google lets an uncertified installation sign in once its device ID is registered.
    if (ShowsGooglePlay()) {
        if (m_googleWaiting) row(IDS_SYS_GOOGLE, Text::Get(IDS_SYS_GOOGLE_WAIT), RowMark::Wait);
        else if (m_googleRegistered) row(IDS_SYS_GOOGLE, Text::Get(IDS_SYS_GOOGLE_DONE), RowMark::Ok);
        else row(IDS_SYS_GOOGLE, Text::Get(IDS_SYS_GOOGLE_TODO), RowMark::Todo);
    }
    return rows;
}

std::wstring MainWindow::InstalledText() const {
    return m_state.version.empty() ? Text::Get(IDS_INSTALLED_NONE) : Text::Format(IDS_INSTALLED_META, m_state.version);
}

std::wstring MainWindow::MetaText() const {
    if (m_manifest) return Text::Format(IDS_RELEASE_META, m_manifest->version, m_manifest->android, m_manifest->variant);
    return m_manifestError.empty() ? Text::Get(IDS_RELEASE_NONE) : m_manifestError;
}

std::wstring MainWindow::SummaryText() const {
    if (!m_manifest) return L"\x2014";
    if (m_plan.UpToDate()) return Text::Get(IDS_SUMMARY_NONE);
    if (!m_state.components.empty() && m_plan.older) return Text::Get(IDS_SUMMARY_NEWER);
    return Text::Format(IDS_SUMMARY_DOWNLOAD, FormatBytes(m_plan.downloadBytes), FormatBytes(m_plan.diskBytes));
}

UINT MainWindow::ComponentState(const Core::PlanItem& item) const {
    if (!item.needed) return IDS_COMP_INSTALLED;
    return m_state.components.contains(item.component->id) ? IDS_COMP_UPDATE : IDS_COMP_NEW;
}

void MainWindow::PaintComponentsCard(Canvas& c) {
    const auto& f = m_fonts;
    const D2D1_RECT_F& card = m_componentsCard;
    c.Fill(card, Color::Card, f.F(kRadius));
    c.Stroke(card, Color::CardStroke, f.F(kRadius));
    const float left = card.left + f.F(kPad), right = card.right - f.F(kPad);
    float y = card.top + f.F(kPad);
    c.Text(Text::Get(IDS_CARD_COMPONENTS), {left, y, right, y + f.F(kHeaderH)}, Font::Strong, Color::Text);
    y += f.F(kHeaderH + 8);
    if (!m_manifest) {
        c.Paragraph(Text::Get(IDS_COMPONENTS_EMPTY), {left, y, right, card.bottom - f.F(kPad)}, Font::Caption, Color::Text3);
        return;
    }
    c.PushClip({card.left, y, card.right, card.bottom - f.F(6)});
    // The state pills share one width, wide enough for the longest state in this language.
    float badgeW = f.F(78);
    for (const UINT id : {IDS_COMP_INSTALLED, IDS_COMP_UPDATE, IDS_COMP_NEW}) badgeW = std::max(badgeW, c.Width(Text::Get(id), Font::Caption) + f.F(16));
    const float sizeW = f.F(70);
    for (const Core::PlanItem& item : m_plan.items) {
        const Core::Component& comp = *item.component;
        const UINT stateId = ComponentState(item);
        const D2D1_COLOR_F stateColor = stateId == IDS_COMP_INSTALLED ? Color::Success : stateId == IDS_COMP_UPDATE ? Color::AccentText : Color::Text2;
        const D2D1_RECT_F rowRect{left, y, right, y + f.F(kComponentRowH)};
        c.Text(ComponentName(comp), {rowRect.left, rowRect.top, rowRect.right - badgeW - sizeW - f.F(8), rowRect.bottom}, Font::Body, Color::Text);
        c.Text(FormatBytes(comp.packedSize), {rowRect.right - badgeW - sizeW, rowRect.top, rowRect.right - badgeW - f.F(8), rowRect.bottom},
               Font::Caption, Color::Text3, Align::Right);
        // State as a small pill.
        const float pillH = f.F(18);
        const D2D1_RECT_F pill{rowRect.right - badgeW, (rowRect.top + rowRect.bottom - pillH) / 2, rowRect.right,
                               (rowRect.top + rowRect.bottom + pillH) / 2};
        c.Fill(pill, D2D1_COLOR_F{stateColor.r, stateColor.g, stateColor.b, 0.14f}, pillH / 2);
        c.Text(Text::Get(stateId), pill, Font::Caption, stateColor, Align::Center);
        y += f.F(kComponentRowH);
    }
    c.PopClip();
}

}  // namespace WN::Ui
