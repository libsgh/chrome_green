#ifndef CHROME_GREEN_SRC_UTILS_H_
#define CHROME_GREEN_SRC_UTILS_H_

#include <windows.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// Global variable declaration
extern HMODULE hInstance;

// Constants
consteval uint32_t GetMagicCode() {
  return 0x1603ABD9;
}

// Chrome command IDs
// https://source.chromium.org/chromium/chromium/src/+/main:chrome/app/chrome_command_ids.h?q=chrome_command_ids.h&ss=chromium%2Fchromium%2Fsrc
#define IDC_NEW_TAB 34014
#define IDC_CLOSE_TAB 34015
#define IDC_SELECT_NEXT_TAB 34016
#define IDC_SELECT_PREVIOUS_TAB 34017
#define IDC_SELECT_TAB_0 34018
#define IDC_SELECT_TAB_1 34019
#define IDC_SELECT_TAB_2 34020
#define IDC_SELECT_TAB_3 34021
#define IDC_SELECT_TAB_4 34022
#define IDC_SELECT_TAB_5 34023
#define IDC_SELECT_TAB_6 34024
#define IDC_SELECT_TAB_7 34025
#define IDC_SELECT_LAST_TAB 34026
#define IDC_FULLSCREEN 34030
#define IDC_SHOW_TRANSLATE 35009
#define IDC_WINDOW_CLOSE_OTHER_TABS 35023
#define IDC_CLOSE_FIND_OR_STOP 37003
#define IDC_UPGRADE_DIALOG 40024
#define IDC_NEW_WINDOW 34000
#define IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_HIDE 51025
#define IDC_BOOKMARK_BAR_SUBMENU_ALWAYS_SHOW 51026

// Global constants - use functions to avoid static initialization order issues
const std::wstring& GetAppDir();
const std::wstring& GetIniPath();
const std::wstring& GetSelfDllDir();

// String manipulation function declarations
// Specify the delimiter and wrapper to split the string.
std::vector<std::wstring> StringSplit(std::wstring_view str,
                                      const wchar_t delim,
                                      std::wstring_view enclosure = L"");
std::vector<std::string> StringSplit(std::string_view str,
                                     const char delim,
                                     std::string_view enclosure = "");

// HTML compression functions
void compression_html(std::string& html);

bool ReplaceStringInPlace(std::string& subject,
                          std::string_view search,
                          std::string_view replace);

bool ReplaceStringInPlace(std::wstring& subject,
                          std::wstring_view search,
                          std::wstring_view replace);

std::wstring QuoteSpaceIfNeeded(const std::wstring& str);

std::wstring JoinArgsString(const std::vector<std::wstring>& lines,
                            std::wstring_view delimiter);

// Memory and module search functions
std::span<uint8_t> SearchMemory(std::span<uint8_t> src,
                                std::span<const uint8_t> sub);

// Parse the INI file
std::wstring GetIniString(std::wstring_view section,
                          std::wstring_view key,
                          std::wstring_view default_value);

// Convert a UTF-16 wide string to a UTF-8 narrow string (lossless, unlike the
// naive std::string(ws.begin(), ws.end()) cast used elsewhere). Needed for
// config values that may contain non-ASCII paths (e.g. Chinese user dirs).
std::string WStringToUtf8(std::wstring_view s);

// Convert a UTF-8 narrow string to a UTF-16 wide string (lossless). Use this
// instead of std::wstring(s.begin(), s.end()), which feeds char iterators into
// a wchar_t container and trips MSVC Debug STL's "iterators from different
// containers" check (and produces garbage even in release).
std::wstring Utf8ToWstring(std::string_view s);

// Canonicalize the path
std::wstring CanonicalizePath(const std::wstring& path);

// Get the absolute path
std::wstring GetAbsolutePath(const std::wstring& path);

// Expand environment variables in the path
std::wstring ExpandEnvironmentPath(const std::wstring& path);

// Debug log function
#if defined(_DEBUG)
#include <filesystem>
#include <format>
#include <fstream>
#include <mutex>
template <typename... Args>
void DebugLog(std::wformat_string<Args...> fmt, Args&&... args) {
  static std::mutex log_mutex;
  std::lock_guard<std::mutex> lock(log_mutex);

  // Per-process id + wall-clock timestamp so multi-process startup logs are
  // attributable and time-ordered (a single Chrome launch loads version.dll
  // into several child processes, each re-running init).
  const DWORD pid = ::GetCurrentProcessId();
  SYSTEMTIME st{};
  ::GetLocalTime(&st);
  std::wstring log_content = std::format(
      L"[chrome_green][pid={}][{:02}:{:02}:{:02}] {}",
      pid, st.wHour, st.wMinute, st.wSecond,
      std::format(fmt, std::forward<Args>(args)...));

  std::filesystem::path log_path = GetAppDir();
  log_path /= L"ChromeGreen_Debug.log";

  if (std::wofstream log_file(log_path, std::ios::app); log_file.is_open()) {
    log_file.imbue(std::locale(""));
    log_file << log_content << L'\n';
  }
}
#else
inline void DebugLog(std::wstring_view, auto&&...) {}
#endif

// Window and message processing functions
HWND GetTopWnd(HWND hwnd);
void ExecuteCommand(int id, HWND hwnd = 0);
// Type a UTF-16 string as if typed on the keyboard (Unicode input events),
// used to fill the omnibox with a URL before pressing Enter.
void SendString(const std::wstring& str);
void LaunchCommands(const std::wstring& get_commands);
void LaunchCommands(const std::wstring& get_commands, DWORD wait_ms = 0);
[[nodiscard]] bool IsChromeWindow(HWND hwnd);
// Post WM_CLOSE to every visible top-level browser window of THIS install —
// the same path Chrome itself uses for a user exit (CloseAllBrowsers), so
// Chrome runs beforeunload / session save and writes exit_type=Normal.
// Returns the number of windows signalled.
int RequestBrowserShutdown();

// Returns the Chrome root window under `pt`, or nullptr when the window
// there is not part of Chrome.
[[nodiscard]] HWND GetChromeRootWindowAt(POINT pt);
// True when another process under this installation's AppDir is still alive.
// Windows spawns a short-lived chrome.exe when an external app opens a URL:
// it forwards the command line to the existing browser and exits. That process
// must not be mistaken for a browser start/restart (it would apply a pending
// update, pop the CG updater window and close the running browser).
[[nodiscard]] bool HasOtherInstallChromeRunning();
// Keyboard and mouse input functions
// Template function for sending combined key operations - kept in header
template <typename... T>
void SendKey(T&&... keys) {
  std::vector<typename std::common_type<T...>::type> keys_ = {
      std::forward<T>(keys)...};
  std::vector<INPUT> inputs{};
  inputs.reserve(keys_.size() * 2);
  for (auto& key : keys_) {
    INPUT input = {0};
    // Adjust mouse messages
    switch (key) {
      case VK_RBUTTON:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = GetSystemMetrics(SM_SWAPBUTTON) == TRUE
                               ? MOUSEEVENTF_LEFTDOWN
                               : MOUSEEVENTF_RIGHTDOWN;
        input.mi.dwExtraInfo = GetMagicCode();
        break;
      case VK_LBUTTON:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = GetSystemMetrics(SM_SWAPBUTTON) == TRUE
                               ? MOUSEEVENTF_RIGHTDOWN
                               : MOUSEEVENTF_LEFTDOWN;
        input.mi.dwExtraInfo = GetMagicCode();
        break;
      case VK_MBUTTON:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_MIDDLEDOWN;
        input.mi.dwExtraInfo = GetMagicCode();
        break;
      default:
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = (WORD)key;
        input.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
        input.ki.dwExtraInfo = GetMagicCode();
        break;
    }
    inputs.emplace_back(std::move(input));
  }
  // The last key goes up first, as a hand lets go. Alt or Shift going up while
  // Enter is still down makes Windows switch the input language.
  for (auto it = keys_.rbegin(); it != keys_.rend(); ++it) {
    const auto& key = *it;
    INPUT input = {0};
    // Adjust mouse messages
    switch (key) {
      case VK_RBUTTON:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = GetSystemMetrics(SM_SWAPBUTTON) == TRUE
                               ? MOUSEEVENTF_LEFTUP
                               : MOUSEEVENTF_RIGHTUP;
        input.mi.dwExtraInfo = GetMagicCode();
        break;
      case VK_LBUTTON:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = GetSystemMetrics(SM_SWAPBUTTON) == TRUE
                               ? MOUSEEVENTF_RIGHTUP
                               : MOUSEEVENTF_LEFTUP;
        input.mi.dwExtraInfo = GetMagicCode();
        break;
      case VK_MBUTTON:
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_MIDDLEUP;
        input.mi.dwExtraInfo = GetMagicCode();
        break;
      default:
        input.type = INPUT_KEYBOARD;
        input.ki.dwFlags = KEYEVENTF_KEYUP;
        input.ki.wVk = (WORD)key;
        input.ki.dwFlags = KEYEVENTF_EXTENDEDKEY | KEYEVENTF_KEYUP;
        input.ki.dwExtraInfo = GetMagicCode();
        break;
    }
    inputs.emplace_back(std::move(input));
  }
  SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

// Parse hotkey string like "Ctrl+Shift+A" into MAKELPARAM(modifiers, vk)
// Supports modifiers: shift, ctrl/control, alt, win
// Supports keys: F1-F24, A-Z, 0-9, arrow keys, special keys (esc, tab, etc.)
// Returns: LOWORD = modifiers, HIWORD = virtual key code, or 0 when a part of
// `keys` is neither a modifier nor a key
// no_repeat: if true, adds MOD_NOREPEAT flag (default for `RegisterHotKey`)
UINT ParseHotkeys(std::wstring_view keys, bool no_repeat = true);

#endif  // CHROME_GREEN_SRC_UTILS_H_
