#ifndef CHROME_GREEN_SRC_UIA_H_
#define CHROME_GREEN_SRC_UIA_H_

#include <uiautomation.h>
#include <wrl/client.h>

#include <optional>
#include <string>
#include <vector>

struct TabHitResult {
  Microsoft::WRL::ComPtr<IUIAutomationElement> tab;
  int tab_count = 0;
  bool on_close_button = false;
};

[[nodiscard]] std::optional<TabHitResult>
FindTabHitResult(POINT pt, bool need_count, bool need_close_button);
// Deliberately not [[nodiscard]]: the caller has no fallback action;
// failures are logged at the failure site.
bool SelectTab(const TabHitResult& hit_result);
[[nodiscard]] bool IsWindowFullScreen(HWND hwnd);
[[nodiscard]] std::optional<int> FindTabCount(HWND hwnd);
[[nodiscard]] bool IsOnTabBar(POINT pt);
[[nodiscard]] bool IsOnBookmark(POINT pt);
[[nodiscard]] bool IsOmniboxFocused();
// True when the omnibox has no meaningful input: empty, the default
// new-tab URL, or the localized search placeholder. Used to distinguish an
// idle new-tab page from one where the user is mid-typing.
[[nodiscard]] bool IsOmniboxEmptyOrDefault(HWND hwnd);
[[nodiscard]] bool IsOnNewTab(HWND hwnd,
                              const std::vector<std::wstring>& extra_tab_names);
// keep_last_tab mode 2 only: detects an idle new-tab page WITHOUT the shared
// `new_tab_disable_name` config, so it cannot leak into the bookmark / url /
// dragdrop features that own that setting.
[[nodiscard]] bool IsOnNewTabPage(HWND hwnd);

// True when `hwnd` is an incognito (off-the-record) window.
//
// Chromium keeps incognito state out of every Win32-visible channel - class
// name, window styles, window properties and the owning process are all shared
// with regular windows - so the only place it is observable is the automation
// tree, where the profile / avatar toolbar button carries the localized
// incognito wording ("无痕模式", "Incognito", ...) only in a private window.
// The tab strip's "new tab" button is NOT a usable signal: it reports the plain
// localized NTP name in both window kinds.
[[nodiscard]] bool IsIncognitoWindow(HWND hwnd);

// Screen rectangle of the tab strip, for hit tests outside a mouse-move loop
// (resolving it per point during an OLE drag is far too costly).
[[nodiscard]] std::optional<RECT> GetTabStripRect(HWND hwnd);
// Bookmark-bar zone of one browser window in screen coordinates: the omnibox
// row, plus the bookmark bar row while the bar is visible.
struct BookmarkBarUi {
  RECT toolbar_rect{};
  std::optional<RECT> bar_rect;
};

[[nodiscard]] std::optional<BookmarkBarUi> GetBookmarkBarUi(HWND hwnd);
[[nodiscard]] bool IsBookmarkBarVisible(HWND hwnd);
[[nodiscard]] bool IsOnBookmarkBarZone(POINT pt);
// Drop the cached resolution; call after toggling the bar so the next query
// re-resolves whether it is on screen.
void InvalidateBookmarkBarUi();

#endif  // CHROME_GREEN_SRC_UIA_H_
