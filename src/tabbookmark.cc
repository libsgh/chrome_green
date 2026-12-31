#include "tabbookmark.h"

#include <windows.h>

#include <atomic>
#include <optional>
#include <string_view>

#include "config.h"
#include "dragdrop.h"
#include "inputhook.h"
#include "uia.h"
#include "utils.h"

namespace {

constexpr UINT kDefaultDpi = 96;
POINT lbutton_down_point = {-1, -1};
POINT mbutton_down_point = {-1, -1};

constexpr UINT_PTR kHoverTabTimerId = 0x68764254;  // 'hvBT'
// Non-null while a dwell timer is armed on that top-level window.
HWND hover_tab_root = nullptr;
// Screen position of the last WM_MOUSEMOVE handled by HandleHoverTab.
// Windows posts a synthetic same-position WM_MOUSEMOVE to the window under
// the cursor whenever the HWND arrangement beneath it may have changed
// (https://devblogs.microsoft.com/oldnewthing/20031001-00/?p=42343), and a
// tab switch does exactly that by showing/hiding
// `Chrome_RenderWidgetHostHWND`. Chromium drops such moves too, see
// `HWNDMessageHandler::OnMouseRange` in ui/views/win/hwnd_message_handler.cc.
std::optional<POINT> last_hover_move_point;
// Anchor of the last wheel-driven tab switch. While set, hover activation is
// suspended: rolling the wheel nudges the cursor a pixel or two, which would
// otherwise re-arm the dwell and select the tab still under the cursor,
// reverting the switch the user just made. Cleared once the cursor travels
// beyond the jitter threshold.
std::optional<POINT> wheel_switch_point;
// Whether the wheel switched tabs with the right button held, whose release
// then opens no menu.
bool wheel_tab_ing_with_rbutton = false;

// Smooth wheels and touchpads send one turn in many small steps. Returns how
// many whole notches `delta` completes, positive away from the person.
// (`BrowserRootView::OnMouseWheel` in
// chrome/browser/ui/views/frame/browser_root_view.cc)
int TakeWheelNotches(int delta) {
  // Chrome forgets the rest of a notch when the mouse leaves instead.
  constexpr ULONGLONG kMaxPauseMs = 1000;
  static int turned = 0;
  static ULONGLONG last_ticks = 0;
  const ULONGLONG now = GetTickCount64();
  if ((turned > 0) != (delta > 0) || now - last_ticks > kMaxPauseMs) {
    turned = 0;
  }
  last_ticks = now;
  turned += delta;
  const int notches = turned / WHEEL_DELTA;
  turned %= WHEEL_DELTA;
  return notches;
}

enum class KeepTabTrigger {
  kRightClick = 0,
  kMiddleClick,
  kCloseButton,
  kDoubleClick,
  kKeyboardShortcut,
  kCount,
};

// This implements tick fault tolerance to prevent users from directly closing
// the window when they click too fast. Also uses pre-computed `tab_count` to
// avoid redundant `FindPageTabPane` traversal.
bool IsNeedKeep(int tab_count, KeepTabTrigger trigger) {
  // `tab_count` will be 0 if `config.IsKeepLastTabEnabled()` is false.
  if (tab_count == 0) {
    return false;
  }

  bool keep_tab = (tab_count == 1);
  static ULONGLONG
      last_closing_tab_ticks[static_cast<int>(KeepTabTrigger::kCount)] = {};
  const int trigger_index = static_cast<int>(trigger);
  const ULONGLONG now = GetTickCount64();
  const ULONGLONG tick = now - last_closing_tab_ticks[trigger_index];
  last_closing_tab_ticks[trigger_index] = now;
  if (tick > 50 && tick <= 250 && tab_count == 2) {
    keep_tab = true;
  }
  return keep_tab;
}

// Decides whether to intercept the "close last tab" gesture to keep the
// window open, given the tri-state keep_last_tab mode.
//   0 = close window; 1 = always keep (open new tab);
//   2 = keep unless the only remaining tab is an idle new-tab page.
bool ShouldKeepLastTab(HWND hwnd, int tab_count, KeepTabTrigger trigger) {
  if (tab_count == 0) {
    return false;
  }
  const int mode = config.GetKeepLastTabMode();
  if (mode == 0) {
    return false;
  }
  if (mode != 2) {
    return IsNeedKeep(tab_count, trigger);
  }
  // mode 2: only the "exactly one tab left" case is special.
  if (tab_count != 1) {
    return IsNeedKeep(tab_count, trigger);
  }
  // Last remaining tab: close the window only when it is an idle new-tab
  // page. If the user is mid-typing in the omnibox, keep the window so the
  // in-progress input is not discarded. Uses IsOnNewTabPage (not the shared
  // new_tab_disable_name config) so bookmark / url / dragdrop are unaffected.
  if (IsOnNewTabPage(hwnd) &&
      (!IsOmniboxFocused() || IsOmniboxEmptyOrDefault(hwnd))) {
    return false;
  }
  return IsNeedKeep(tab_count, trigger);
}

bool IsAnyMouseButtonPressed() {
  return IsKeyPressed(VK_LBUTTON) || IsKeyPressed(VK_RBUTTON) ||
         IsKeyPressed(VK_MBUTTON);
}

// https://github.com/Bush2021/chrome_plus/issues/226
UINT GetWindowDpiSafe(HWND hwnd) {
  // `GetDpiForWindow` requires Windows 10, version 1607 or later.
  const HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (!user32) {
    return kDefaultDpi;
  }
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  const auto fn = reinterpret_cast<GetDpiForWindowFn>(
      GetProcAddress(user32, "GetDpiForWindow"));
  if (!fn) {
    return kDefaultDpi;
  }
  const UINT dpi = fn(hwnd);
  return dpi ? dpi : kDefaultDpi;
}

void CancelHoverTabTimer() {
  if (!hover_tab_root) {
    return;
  }
  KillTimer(hover_tab_root, kHoverTabTimerId);
  hover_tab_root = nullptr;
}

void CALLBACK HoverTabTimerProc(HWND hwnd, UINT, UINT_PTR event_id, DWORD) {
  // SetTimer is periodic, not one-shot; kill it immediately so a dwell only
  // ever fires once, before any of the checks below can early-return.
  KillTimer(hwnd, event_id);
  // KillTimer does not flush a WM_TIMER already generated, so a stale fire
  // for a previously canceled window may still land here; do not clobber the
  // bookkeeping of a timer since armed on another window.
  if (hover_tab_root == hwnd) {
    hover_tab_root = nullptr;
  }

  // A stale fire may also land after a wheel switch already canceled the
  // timer; hover stays suspended until real cursor movement, so activating
  // here would revert the switch.
  if (wheel_switch_point) {
    return;
  }

  // The timer firing only proves the mouse went quiet; the window, cursor,
  // and capture state must all be re-checked here since they may have
  // changed since the timer was armed.
  if (IsAnyMouseButtonPressed() || GetCapture() != nullptr) {
    return;
  }

  POINT pt;
  if (!GetCursorPos(&pt)) {
    return;
  }

  const HWND point_window = WindowFromPoint(pt);
  const HWND point_root =
      point_window ? GetAncestor(point_window, GA_ROOT) : nullptr;
  if (point_root != hwnd) {
    return;
  }

  if (GetForegroundWindow() != hwnd) {
    return;
  }

  const auto hit = FindTabHitResult(pt, false, true);
  if (!hit || hit->on_close_button) {
    return;
  }

  SelectTab(*hit);
}

void HandleHoverTab(const MOUSEHOOKSTRUCT* pmouse) {
  if (!config.IsHoverTab()) {
    return;
  }

  // A same-position move is synthetic (see `last_hover_move_point`), not
  // hover intent; leave any pending dwell untouched.
  if (last_hover_move_point && last_hover_move_point->x == pmouse->pt.x &&
      last_hover_move_point->y == pmouse->pt.y) {
    return;
  }
  last_hover_move_point = pmouse->pt;

  if (wheel_switch_point) {
    // Scale by DPI the same way as the drag threshold in `HandleDrag`.
    constexpr UINT kWheelJitterThreshold = 8;
    const UINT dx = std::abs(pmouse->pt.x - wheel_switch_point->x);
    const UINT dy = std::abs(pmouse->pt.y - wheel_switch_point->y);
    const UINT dpi = GetWindowDpiSafe(pmouse->hwnd);
    const UINT threshold = MulDiv(kWheelJitterThreshold, dpi, kDefaultDpi);
    if (dx <= threshold && dy <= threshold) {
      return;
    }
    wheel_switch_point.reset();
  }

  if (IsAnyMouseButtonPressed() || GetCapture() != nullptr) {
    CancelHoverTabTimer();
    return;
  }

  // Moves over web content target the Chrome_RenderWidgetHostHWND child, so
  // this class gate keeps the hot path off the page area entirely with no
  // UIA involvement; tab-strip moves target the Chrome_WidgetWin_* frame
  // itself.
  if (!IsChromeWindow(pmouse->hwnd)) {
    CancelHoverTabTimer();
    return;
  }

  const HWND root = GetAncestor(pmouse->hwnd, GA_ROOT);
  if (!root) {
    CancelHoverTabTimer();
    return;
  }

  if (root != hover_tab_root) {
    CancelHoverTabTimer();
  }

  // Re-issuing SetTimer with the same hwnd/id restarts the countdown, which
  // is exactly the stationary-dwell semantics: any movement resets the
  // clock. A zero delay is clamped by the system to USER_TIMER_MINIMUM.
  if (SetTimer(root, kHoverTabTimerId, config.GetHoverTabDelay(),
               HoverTabTimerProc)) {
    hover_tab_root = root;
  } else {
    hover_tab_root = nullptr;
  }
}

// --- bookmark bar auto-hide ---

constexpr UINT_PTR kBookmarkBarTimerId = 0x626D4252;  // 'bmBR'
HWND bookmark_bar_zone_root = nullptr;
std::atomic<bool> bookmark_bar_auto_hide_was_on{false};

void CALLBACK BookmarkBarTimerProc(HWND hwnd, UINT, UINT_PTR event_id,
                                   DWORD) {
  KillTimer(hwnd, event_id);

  if (IsAnyMouseButtonPressed() || GetCapture() != nullptr) {
    return;
  }

  POINT pt;
  if (!GetCursorPos(&pt)) {
    return;
  }

  const auto zone = GetBookmarkBarUi(hwnd);
  if (!zone) {
    return;
  }
  if (PtInRect(&zone->toolbar_rect, pt) ||
      (zone->bar_rect && PtInRect(&*zone->bar_rect, pt))) {
    // Cursor re-entered the zone before the timer fired.
    return;
  }

  ExecuteCommand(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_HIDE, hwnd);
  InvalidateBookmarkBarUi();
}

void HandleBookmarkBarAutoHide(const MOUSEHOOKSTRUCT* pmouse) {
  SyncBookmarkBarWithConfig();
  if (!config.IsBookmarkBarAutoHide()) {
    return;
  }

  HWND root = nullptr;
  if (IsChromeWindow(pmouse->hwnd)) {
    root = GetAncestor(pmouse->hwnd, GA_ROOT);
  }
  const bool inside = root && IsOnBookmarkBarZone(pmouse->pt);

  if (inside) {
    KillTimer(root, kBookmarkBarTimerId);
    if (!IsBookmarkBarVisible(root)) {
      ExecuteCommand(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW, root);
      InvalidateBookmarkBarUi();
    }
  } else if (bookmark_bar_zone_root) {
    // Left the zone: arm a re-validating hide on the window left behind.
    SetTimer(bookmark_bar_zone_root, kBookmarkBarTimerId,
             config.GetBookmarkBarAutoHideDelay(), BookmarkBarTimerProc);
  }
  bookmark_bar_zone_root = inside ? root : nullptr;
}

// A popup menu (or dropdown/bubble) keeps the context from when it opened.
// Switching tabs underneath it would leave a stale menu over another tab, so
// suppress wheel tab switching until the popup is dismissed.
struct MenuPopupScan {
  DWORD pid = 0;
  HWND root = nullptr;
  bool found = false;
};

BOOL CALLBACK EnumMenuPopupProc(HWND hwnd, LPARAM lParam) {
  auto* scan = reinterpret_cast<MenuPopupScan*>(lParam);
  if (scan->found || !::IsWindowVisible(hwnd)) return TRUE;
  DWORD pid = 0;
  ::GetWindowThreadProcessId(hwnd, &pid);
  if (pid != scan->pid) return TRUE;
  if ((::GetWindowLongW(hwnd, GWL_STYLE) & WS_POPUP) == 0) return TRUE;
  wchar_t name[64];
  const int len = ::GetClassNameW(hwnd, name, sizeof(name) / sizeof(name[0]));
  if (len == 0) return TRUE;
  const std::wstring_view class_name(name, static_cast<std::size_t>(len));
  if (class_name != L"#32768" &&
      !class_name.starts_with(L"Chrome_WidgetWin_")) {
    return TRUE;
  }
  bool owned_by_root = false;
  for (HWND owner = ::GetWindow(hwnd, GW_OWNER); owner;
       owner = ::GetWindow(owner, GW_OWNER)) {
    if (owner == scan->root) {
      owned_by_root = true;
      break;
    }
  }
  // Views popups are not always created with an owner window; the active popup
  // is still a menu/dropdown whose context must be preserved.
  if (owned_by_root || hwnd == ::GetForegroundWindow()) {
    scan->found = true;
    return FALSE;
  }
  return TRUE;
}

bool HasOpenMenuPopup(HWND root) {
  if (!root) return false;
  MenuPopupScan scan{::GetCurrentProcessId(), root, false};
  ::EnumWindows(EnumMenuPopupProc, reinterpret_cast<LPARAM>(&scan));
  return scan.found;
}

// Use the mouse wheel to switch tabs
bool HandleMouseWheel(LPARAM lParam, const MOUSEHOOKSTRUCT* pmouse) {
  if (!config.IsWheelTab() && !config.IsWheelTabWhenPressRightButton()) {
    return false;
  }

  const auto* pwheel = reinterpret_cast<const MOUSEHOOKSTRUCTEX*>(lParam);
  const int delta = GET_WHEEL_DELTA_WPARAM(pwheel->mouseData);

  auto switch_tabs = [&](HWND hwnd) {
    // Check before TakeWheelNotches so accumulated deltas cannot fire a burst
    // of switches once the popup closes.
    if (HasOpenMenuPopup(hwnd)) return false;
    const int notches = TakeWheelNotches(delta);
    for (int i = 0; i < std::abs(notches); ++i) {
      ExecuteCommand(
          notches > 0 ? IDC_SELECT_PREVIOUS_TAB : IDC_SELECT_NEXT_TAB, hwnd);
    }
    if (notches == 0) {
      return false;
    }
    // Suspend hover re-arm until real cursor movement (see
    // `wheel_switch_point`). Only a switch with the right button held keeps
    // its menu closed (#198).
    wheel_switch_point = pmouse->pt;
    wheel_tab_ing_with_rbutton = IsKeyPressed(VK_RBUTTON);
    return true;
  };

  // If it is used to switch tabs when the right button is held.
  if (config.IsWheelTabWhenPressRightButton() && IsKeyPressed(VK_RBUTTON)) {
    if (const HWND window = GetTopWnd(GetFocus())) {
      return switch_tabs(window);
    }
  }

  // If the mouse wheel is used to switch tabs when the mouse is on the tab bar.
  if (config.IsWheelTab() && IsOnTabBar(pmouse->pt)) {
    // The wheel also turns over a window that isn't in front.
    if (const HWND window = GetChromeRootWindowAt(pmouse->pt)) {
      return switch_tabs(window);
    }
  }

  return false;
}

// Double-click to close tab.
bool HandleDoubleClick(const MOUSEHOOKSTRUCT* pmouse) {
  if (!config.IsDoubleClickClose()) {
    return false;
  }

  const POINT pt = pmouse->pt;
  HWND hwnd = WindowFromPoint(pt);
  const HWND root = hwnd ? GetAncestor(hwnd, GA_ROOT) : nullptr;
  const auto hit = FindTabHitResult(pt, config.IsKeepLastTabEnabled(), true);
  if (!hit || hit->on_close_button) {
    return false;
  }
  if (hit->tab_count == 1) {
    if (ShouldKeepLastTab(root ? root : hwnd, hit->tab_count,
                          KeepTabTrigger::kDoubleClick)) {
      ExecuteCommand(IDC_NEW_TAB, hwnd);
      ExecuteCommand(IDC_WINDOW_CLOSE_OTHER_TABS, hwnd);
    } else {
      ExecuteCommand(IDC_CLOSE_TAB, hwnd);
    }
  } else {
    ExecuteCommand(IDC_CLOSE_TAB, hwnd);
  }
  return true;
}

// Right-click to close tab (Hold Shift to show the original menu).
bool HandleRightClick(const MOUSEHOOKSTRUCT* pmouse) {
  if (IsKeyPressed(VK_SHIFT) || !config.IsRightClickClose()) {
    return false;
  }

  const POINT pt = pmouse->pt;
  HWND hwnd = WindowFromPoint(pt);
  const HWND root = hwnd ? GetAncestor(hwnd, GA_ROOT) : nullptr;
  const auto hit = FindTabHitResult(pt, config.IsKeepLastTabEnabled(), false);
  if (!hit) {
    return false;
  }
  if (ShouldKeepLastTab(root ? root : hwnd, hit->tab_count,
                        KeepTabTrigger::kRightClick)) {
    ExecuteCommand(IDC_NEW_TAB, hwnd);
    ExecuteCommand(IDC_WINDOW_CLOSE_OTHER_TABS, hwnd);
  } else {
    // Attempt new SendKey function which includes a `dwExtraInfo`
    // value (GetMagicCode()).
    SendKey(VK_MBUTTON);
  }
  return true;
}

// Preserve the last tab when the middle button is clicked on the tab.
bool HandleMiddleClick(const MOUSEHOOKSTRUCT* pmouse) {
  if (!config.IsKeepLastTabEnabled()) {
    return false;
  }

  const POINT pt = pmouse->pt;
  HWND hwnd = WindowFromPoint(pt);
  const HWND root = hwnd ? GetAncestor(hwnd, GA_ROOT) : nullptr;
  const auto hit = FindTabHitResult(pt, config.IsKeepLastTabEnabled(), false);
  if (!hit) {
    return false;
  }

  // Chrome closes a tab only when the button goes down and up on it
  // (`Tab::OnMouseReleased` in chrome/browser/ui/views/tabs/tab.cc).
  RECT rect;
  if (FAILED(hit->tab->get_CurrentBoundingRectangle(&rect)) ||
      !PtInRect(&rect, mbutton_down_point)) {
    return false;
  }

  if (ShouldKeepLastTab(root ? root : hwnd, hit->tab_count,
                        KeepTabTrigger::kMiddleClick)) {
    ExecuteCommand(IDC_NEW_TAB, hwnd);
    ExecuteCommand(IDC_WINDOW_CLOSE_OTHER_TABS, hwnd);
    return true;
  }
  return false;
}

bool HandleCloseButton(const MOUSEHOOKSTRUCT* pmouse) {
  if (!config.IsKeepLastTabEnabled()) {
    return false;
  }

  const POINT pt = pmouse->pt;
  HWND hwnd = WindowFromPoint(pt);
  const HWND root = hwnd ? GetAncestor(hwnd, GA_ROOT) : nullptr;
  const auto hit = FindTabHitResult(pt, config.IsKeepLastTabEnabled(), true);
  if (!hit || !hit->on_close_button) {
    return false;
  }
  if (!ShouldKeepLastTab(root ? root : hwnd, hit->tab_count,
                         KeepTabTrigger::kCloseButton)) {
    return false;
  }
  ExecuteCommand(IDC_NEW_TAB, hwnd);
  ExecuteCommand(IDC_WINDOW_CLOSE_OTHER_TABS, hwnd);
  return true;
}

// Check if mouse movement is a drag operation.
// Since `MouseProc` hook doesn't handle any drag-related events,
// this detection can return early to avoid interference.
bool HandleDrag(const MOUSEHOOKSTRUCT* pmouse) {
  // https://source.chromium.org/chromium/chromium/src/+/main:ui/views/view.cc;l=127;drc=f67ec84a19893049f899352c79fa990872da2ff7
  constexpr UINT kDragThreshold = 8;
  const UINT dx = std::abs(pmouse->pt.x - lbutton_down_point.x);
  const UINT dy = std::abs(pmouse->pt.y - lbutton_down_point.y);
  if (dx <= kDragThreshold && dy <= kDragThreshold) {
    return false;
  }

  const UINT dpi = GetWindowDpiSafe(WindowFromPoint(pmouse->pt));
  // We scale it manually since `GetSystemMetricsForDpi` does not work for some
  // reason, see https://github.com/AvaloniaUI/Avalonia/issues/12112
  const UINT threshold = MulDiv(kDragThreshold, dpi, kDefaultDpi);
  const bool is_drag = (dx > threshold || dy > threshold);
  return is_drag;
}

// Open bookmarks in a new tab.
bool HandleBookmark(const MOUSEHOOKSTRUCT* pmouse) {
  const int mode = config.GetBookmarkNewTabMode();
  if (IsKeyPressed(VK_CONTROL) || IsKeyPressed(VK_SHIFT) || mode == 0) {
    return false;
  }

  const POINT pt = pmouse->pt;
  if (!IsOnBookmark(pt)) {
    return false;
  }

  if (!config.IsNewTabDisable() ||
      !IsOnNewTab(GetForegroundWindow(), config.GetDisableTabNames())) {
    // The middle-click below carries no coordinates, so Windows fires it at the
    // live cursor. The cursor can drift off `pt` between the mouse-up and this
    // injection when the hand keeps moving after release, which in a vertical
    // bookmark menu lands the click on the adjacent item. Re-anchor to the
    // validated point so the click opens the bookmark that was actually under
    // the cursor on release.
    SetCursorPos(pt.x, pt.y);
    if (mode == 1) {
      SendKey(VK_SHIFT, VK_MBUTTON);
    } else if (mode == 2) {
      SendKey(VK_MBUTTON);
    }
    return true;
  }
  return false;
}

// Mouse handler for tab and bookmark operations
bool TabBookmarkMouseHandler(WPARAM wParam, LPARAM lParam) {
  PMOUSEHOOKSTRUCT pmouse = reinterpret_cast<PMOUSEHOOKSTRUCT>(lParam);

  // Set when a tab-closing handler succeeds. While active, subsequent messages
  // in the same click sequence are swallowed to prevent Windows' consecutive
  // DBLCLK messages from closing extra tabs or crashing vertical tabs.
  // Cleared on the next button-down of the same button. The NC variants must
  // clear too: caption gestures (drag, caption buttons) start with
  // `WM_NCLBUTTONDOWN`, and a flag that only `WM_LBUTTONDOWN` clears outlives
  // the close gesture and swallows the next gesture's `WM_LBUTTONUP` -- a dead
  // first click on caption buttons, or a window that keeps dragging after
  // release (#280).
  static bool closing_tab_by_dblclk = false;
  static bool closing_tab_by_middle = false;
  static bool closing_tab_by_right = false;
  // Windows pairs two nearby clicks into one double-click by time and distance
  // alone, even when the first landed on the new-tab button (or other non-tab
  // chrome) and the second on a tab that shifted under the cursor. Only treat
  // DBLCLK as close when the preceding LBUTTONDOWN was on a tab body (#280).
  static bool last_lbutton_down_on_tab = false;

  switch (wParam) {
    case WM_MOUSEMOVE:
      HandleHoverTab(pmouse);
      HandleBookmarkBarAutoHide(pmouse);
      // A link drop cannot open its tab inline (OLE modal loop), so the next
      // mouse move after the drag is what actually starts it.
      FlushPendingDragDrop();
      return false;
    case WM_LBUTTONDOWN:
    case WM_NCLBUTTONDOWN:
      CancelHoverTabTimer();
      closing_tab_by_dblclk = false;
      last_lbutton_down_on_tab = false;
      if (wParam == WM_LBUTTONDOWN) {
        // Simply record the position of `LBUTTONDOWN` for drag detection
        lbutton_down_point = pmouse->pt;
        // Gate on the config so clicks pay the UIA hit test only when
        // double-click close can consume the result.
        if (config.IsDoubleClickClose()) {
          const auto hit = FindTabHitResult(pmouse->pt, false, true);
          last_lbutton_down_on_tab = hit && !hit->on_close_button;
        }
      }
      return false;
    case WM_MBUTTONDOWN:
    case WM_NCMBUTTONDOWN:
      CancelHoverTabTimer();
      mbutton_down_point = pmouse->pt;
      closing_tab_by_middle = false;
      return false;
    case WM_RBUTTONDOWN:
    case WM_NCRBUTTONDOWN:
      CancelHoverTabTimer();
      closing_tab_by_right = false;
      return false;
    case WM_LBUTTONUP:
      if (closing_tab_by_dblclk) {
        return true;
      }
      if (HandleDrag(pmouse)) {
        return false;
      } else if (HandleBookmark(pmouse)) {
        return true;
      } else if (HandleCloseButton(pmouse)) {
        closing_tab_by_dblclk = true;
        return true;
      }
      return false;
    case WM_NCLBUTTONUP:
      // The trailing UP of a double-click close arrives as an NC message when
      // the close leaves caption area (empty tab strip) under the cursor;
      // swallow it like the client-area UP. Any later NC UP belongs to a new
      // gesture whose button-down already cleared the flag.
      return closing_tab_by_dblclk;
    case WM_RBUTTONUP:
      if (closing_tab_by_right) {
        return true;
      }
      if (wheel_tab_ing_with_rbutton) {
        // Swallow the first RBUTTONUP that follows a wheel-based tab switch to
        // suppress Chrome's context menu; the RBUTTONUP arrives after
        // WM_MOUSEWHEEL.
        wheel_tab_ing_with_rbutton = false;
        return true;
      } else if (HandleRightClick(pmouse)) {
        closing_tab_by_right = true;
        return true;
      }
      return false;
    case WM_MOUSEWHEEL:
      // An explicit wheel switch inside the dwell window must not be
      // overridden by the pending hover activation.
      CancelHoverTabTimer();
      return HandleMouseWheel(lParam, pmouse);
    case WM_LBUTTONDBLCLK:
      if (closing_tab_by_dblclk) {
        // Windows generates consecutive WM_LBUTTONDBLCLK for rapid clicks
        // at the same position (no WM_LBUTTONDOWN in between). Swallow
        // them to ensure one double-click gesture closes exactly one tab.
        return true;
      }
      // Require the first click of the double-click pair to be on a tab.
      // Otherwise "new tab, then a quick click on a tab" becomes a system
      // DBLCLK and would close that tab.
      if (!last_lbutton_down_on_tab) {
        return false;
      }
      if (HandleDoubleClick(pmouse)) {
        // Swallow the double-click so Chrome does not process it on the
        // now-destroyed tab (prevents crash on vertical tabs, issue #220).
        // Also keep the flag active to suppress the following WM_LBUTTONUP
        // (orphan UP in the DOWN-UP-DBLCLK-UP sequence) and any further
        // consecutive DBLCLK messages from rapid clicking.
        closing_tab_by_dblclk = true;
        return true;
      }
      return false;
    case WM_MBUTTONUP:
      if (closing_tab_by_middle) {
        return true;
      }
      if (HandleMiddleClick(pmouse)) {
        closing_tab_by_middle = true;
        return true;
      }
      return false;
    case WM_MBUTTONDBLCLK:
      return closing_tab_by_middle;
    case WM_RBUTTONDBLCLK:
      return closing_tab_by_right;
  }
  return false;
}

bool HandleKeepTab(WPARAM wParam, LPARAM lParam) {
  if (!config.IsKeepLastTabEnabled()) {
    return false;
  }

  // AltGr holds down Ctrl and Alt: with W it types a letter on some layouts.
  if ((wParam != 'W' && wParam != VK_F4) || !IsKeyPressed(VK_CONTROL) ||
      IsKeyPressed(VK_SHIFT) || IsKeyPressed(VK_MENU)) {
    return false;
  }

  HWND foreground = GetForegroundWindow();
  HWND root_owner = GetAncestor(foreground, GA_ROOTOWNER);
  HWND hwnd = root_owner ? root_owner : foreground;

  const auto tab_count = FindTabCount(hwnd);

  // Unknown tab count means this may be a popup or extension window without
  // visible tab UI. Do not apply keep-last-tab; let Chrome handle the close
  // normally.
  if (!tab_count.has_value()) {
    return false;
  }

  // Chrome closes one tab however long the keys are held (`IsCommandRepeatable`
  // in chrome/browser/ui/accelerator_table.cc), but only when Windows marks the
  // repeats. In fullscreen the page comes first, and it can use each of them.
  if (HIWORD(lParam) & KF_REPEAT) {
    return *tab_count == 1 || !IsWindowFullScreen(hwnd);
  }

  const bool need_keep =
      ShouldKeepLastTab(hwnd, tab_count.value(), KeepTabTrigger::kKeyboardShortcut);
  if (!need_keep) {
    return false;
  }

  ExecuteCommand(IDC_NEW_TAB, hwnd);
  ExecuteCommand(IDC_WINDOW_CLOSE_OTHER_TABS, hwnd);
  return true;
}

bool HandleOpenUrlNewTab(WPARAM wParam) {
  int mode = config.GetOpenUrlNewTabMode();
  if (mode == 0 || wParam != VK_RETURN || IsKeyPressed(VK_MENU)) {
    return false;
  }

  if (config.IsNewTabDisable() &&
      IsOnNewTab(GetForegroundWindow(), config.GetDisableTabNames())) {
    return false;
  }

  if (!IsOmniboxFocused()) {
    return false;
  }

  if (mode == 1) {
    SendKey(VK_MENU, VK_RETURN);
  } else if (mode == 2) {
    SendKey(VK_SHIFT, VK_MENU, VK_RETURN);
  }
  return true;
}

// Keyboard handler for tab and bookmark operations
bool TabBookmarkKeyboardHandler(WPARAM wParam, LPARAM lParam) {
  // Only handle key down events
  if (lParam & 0x80000000) {
    return false;
  }

  // Keyboard tab switching or typing during the dwell window supersedes
  // hover intent.
  CancelHoverTabTimer();

  if (HandleKeepTab(wParam, lParam)) {
    return true;
  }

  if (HandleOpenUrlNewTab(wParam)) {
    return true;
  }

  return false;
}

}  // namespace

// Undoes the "always hide" that auto-hide wrote. The command is window-scoped,
// so every open browser window needs its own.
void ShowBookmarkBarInAllWindows() {
  EnumWindows(
      [](HWND hwnd, LPARAM) -> BOOL {
        if (IsChromeWindow(hwnd) && IsWindowVisible(hwnd)) {
          ExecuteCommand(IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW, hwnd);
        }
        return TRUE;
      },
      0);
}

void SyncBookmarkBarWithConfig() {
  const bool enabled = config.IsBookmarkBarAutoHide();

  if (!enabled) {
    if (bookmark_bar_zone_root) {
      KillTimer(bookmark_bar_zone_root, kBookmarkBarTimerId);
      bookmark_bar_zone_root = nullptr;
    }
    // Only on the on->off edge, so the user's own Ctrl+Shift+B is not fought.
    if (bookmark_bar_auto_hide_was_on.exchange(false)) {
      ShowBookmarkBarInAllWindows();
    }
    return;
  }
  bookmark_bar_auto_hide_was_on.store(true);
}

// The mouse hook records every left-button press, which is where a drag (and
// therefore a dragged link) starts. dragdrop.cc replays a Ctrl+click there.
POINT GetDragStartPoint() {
  return lbutton_down_point;
}

void TabBookmark() {
  RegisterMouseHandler(TabBookmarkMouseHandler, HandlerPriority::kNormal);
  RegisterKeyboardHandler(TabBookmarkKeyboardHandler, HandlerPriority::kNormal);
}
