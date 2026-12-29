#include "utils.h"

#include <windows.h>

#include <shellapi.h>
#include <shlwapi.h>
#include <tlhelp32.h>
#include <wchar.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::wstring_view TrimSpaces(std::wstring_view text) {
  const auto begin = text.find_first_not_of(L" \t");
  return begin == std::wstring_view::npos
             ? std::wstring_view{}
             : text.substr(begin, text.find_last_not_of(L" \t") - begin + 1);
}

}  // namespace

// Global variable definitions
HMODULE hInstance = nullptr;

// Global constants - use functions to avoid static initialization order issues
const std::wstring& GetAppDir() {
  static std::wstring app_dir = []() {
    wchar_t path[MAX_PATH];
    ::GetModuleFileName(nullptr, path, MAX_PATH);
    ::PathRemoveFileSpec(path);
    return std::wstring(path);
  }();
  return app_dir;
}

std::string WStringToUtf8(std::wstring_view s) {
  if (s.empty()) return {};
  const int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0,
                                      nullptr, nullptr);
  if (n <= 0) return {};
  std::string out(static_cast<size_t>(n), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n, nullptr, nullptr);
  return out;
}

std::wstring Utf8ToWstring(std::string_view s) {
  if (s.empty()) return {};
  const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                      static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0) return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                        out.data(), n);
  return out;
}

const std::wstring& GetIniPath() {
  static std::wstring ini_path = GetSelfDllDir() + L"\\chrome_green.ini";
  return ini_path;
}

// Get the directory where version.dll (this DLL) is located
const std::wstring& GetSelfDllDir() {
  static std::wstring dll_dir = []() {
    wchar_t path[MAX_PATH];
    ::GetModuleFileNameW(hInstance, path, MAX_PATH);
    ::PathRemoveFileSpec(path);
    return std::wstring(path);
  }();
  return dll_dir;
}

// String manipulation functions
// Specify the delimiter and wrapper to split the string.
std::vector<std::wstring> StringSplit(std::wstring_view str,
                                      const wchar_t delim,
                                      std::wstring_view enclosure) {
  std::vector<std::wstring> result;
  auto parts = std::views::split(str, delim);
  for (const auto& part : parts) {
    std::wstring_view part_sv(part);
    if (!enclosure.empty()) {
      part_sv = TrimSpaces(part_sv);
      if (!part_sv.empty() && part_sv.front() == enclosure.front()) {
        part_sv.remove_prefix(1);
      }
      if (!part_sv.empty() && part_sv.back() == enclosure.back()) {
        part_sv.remove_suffix(1);
      }
    }
    result.emplace_back(part_sv);
  }
  return result;
}

std::vector<std::string> StringSplit(std::string_view str,
                                     const char delim,
                                     std::string_view enclosure) {
  std::vector<std::string> result;
  auto parts = std::views::split(str, delim);
  for (const auto& part : parts) {
    std::string_view part_sv(part);
    if (!enclosure.empty()) {
      if (!part_sv.empty() && part_sv.front() == enclosure.front()) {
        part_sv.remove_prefix(1);
      }
      if (!part_sv.empty() && part_sv.back() == enclosure.back()) {
        part_sv.remove_suffix(1);
      }
    }
    result.emplace_back(part_sv);
  }
  return result;
}

// Compression html.
std::string& ltrim(std::string& s) {
  auto it = std::ranges::find_if_not(
      s, [](unsigned char c) { return std::isspace(c); });
  s.erase(s.begin(), it);
  return s;
}

std::string& rtrim(std::string& s) {
  auto reversed_view = s | std::views::reverse;
  auto it = std::ranges::find_if_not(
      reversed_view, [](unsigned char c) { return std::isspace(c); });
  s.erase(it.base(), s.end());
  return s;
}

std::string& trim(std::string& s) {
  return ltrim(rtrim(s));
}

void compression_html(std::string& html) {
  auto lines = StringSplit(html, '\n');
  html.clear();
  for (auto& line : lines) {
    html += "\n";
    html += trim(line);
  }
}

bool ReplaceStringInPlace(std::string& subject,
                          std::string_view search,
                          std::string_view replace) {
  bool find = false;
  size_t pos = 0;
  while ((pos = subject.find(search, pos)) != std::string::npos) {
    subject.replace(pos, search.length(), replace);
    pos += replace.length();
    find = true;
  }
  return find;
}

bool ReplaceStringInPlace(std::wstring& subject,
                          std::wstring_view search,
                          std::wstring_view replace) {
  bool find = false;
  size_t pos = 0;
  while ((pos = subject.find(search, pos)) != std::wstring::npos) {
    subject.replace(pos, search.length(), replace);
    pos += replace.length();
    find = true;
  }
  return find;
}

// Quotes `str` the way CommandLineToArgvW (used by Chrome) parses it: a
// backslash escapes the following quotation mark, and backslashes before a
// quotation mark are doubled. `""` doubling (the old approach) breaks paths
// ending in a backslash such as `data_dir=D:\My Data\`.
// https://learn.microsoft.com/en-us/windows/win32/api/shellapi/nf-shellapi-commandlinetoargvw
std::wstring QuoteSpaceIfNeeded(const std::wstring& str) {
  if (str.find_first_of(L" \t\"") == std::wstring::npos) {
    return str;
  }

  std::wstring quoted(L"\"");
  size_t backslashes = 0;
  for (const wchar_t c : str) {
    if (c == L'"') {
      quoted.append(backslashes + 1, L'\\');
    }
    backslashes = c == L'\\' ? backslashes + 1 : 0;
    quoted += c;
  }
  quoted.append(backslashes, L'\\');
  quoted += L'"';
  return quoted;
}

std::wstring JoinArgsString(const std::vector<std::wstring>& lines,
                            std::wstring_view delimiter) {
  if (lines.empty()) {
    return L"";
  }
  return lines | std::views::transform(QuoteSpaceIfNeeded) |
         std::views::join_with(delimiter) | std::ranges::to<std::wstring>();
}

// Search memory.
std::span<uint8_t> SearchMemory(std::span<uint8_t> src,
                                std::span<const uint8_t> sub) {
  if (src.empty() || sub.empty() || src.size() < sub.size()) {
    return {};
  }
  auto it = std::search(src.begin(), src.end(),
                        std::boyer_moore_searcher(sub.begin(), sub.end()));
  if (it != src.end()) {
    return src.subspan(std::distance(src.begin(), it));
  }
  return {};
}

std::wstring GetIniString(std::wstring_view section,
                          std::wstring_view key,
                          std::wstring_view default_value) {
  std::vector<TCHAR> buffer(100);
  DWORD bytesread = 0;
  do {
    bytesread = ::GetPrivateProfileStringW(
        section.data(), key.data(), default_value.data(), buffer.data(),
        static_cast<DWORD>(buffer.size()), GetIniPath().c_str());
    if (bytesread >= buffer.size() - 1) {
      buffer.resize(buffer.size() * 2);
    } else {
      break;
    }
  } while (true);

  return std::wstring(buffer.data());
}

std::wstring CanonicalizePath(const std::wstring& path) {
  TCHAR temp[MAX_PATH];
  ::PathCanonicalize(temp, path.data());
  return std::wstring(temp);
}

std::wstring GetAbsolutePath(const std::wstring& path) {
  wchar_t buffer[MAX_PATH];
  ::GetFullPathNameW(path.c_str(), MAX_PATH, buffer, nullptr);
  return buffer;
}

std::wstring ExpandEnvironmentPath(const std::wstring& path) {
  std::vector<wchar_t> buffer(MAX_PATH);
  DWORD need = ::ExpandEnvironmentStrings(
      path.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
  if (need == 0) return {};
  if (need > buffer.size()) {
    buffer.resize(need);
    need = ::ExpandEnvironmentStrings(
        path.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
    if (need == 0) return {};
  }
  // ExpandEnvironmentStrings() 的返回值含结尾 NUL，实际字符数 = need - 1。
  // 直接按返回值构造会多带一个内嵌 NUL，污染下游 wstring。
  return std::wstring(buffer.data(), need - 1);
}

HWND GetTopWnd(HWND hwnd) {
  while (::GetParent(hwnd) && ::IsWindowVisible(::GetParent(hwnd))) {
    hwnd = ::GetParent(hwnd);
  }
  return hwnd;
}

void ExecuteCommand(int id, HWND hwnd) {
  if (hwnd == 0) {
    hwnd = GetForegroundWindow();
  }
  // A null hwnd would turn the PostMessage below into a thread message.
  if (!hwnd) {
    return;
  }
  // Browser commands are window-scoped. Callers often pass the HWND under the
  // cursor (child widget / render host); route to the top-level frame.
  if (const HWND root = ::GetAncestor(hwnd, GA_ROOT)) {
    hwnd = root;
  }
  // Post, do not Send: frequently called from the UI-thread mouse hook
  // (double-click close). A synchronous SendMessageTimeout can re-enter
  // Chrome while the hook is still on the stack and break the next
  // window gesture after close (#280).
  ::PostMessageW(hwnd, WM_SYSCOMMAND, id, 0);
}

void SendString(const std::wstring& str) {
  if (str.empty()) {
    return;
  }
  std::vector<INPUT> inputs;
  inputs.reserve(str.size() * 2);
  for (wchar_t ch : str) {
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wScan = ch;
    down.ki.dwFlags = KEYEVENTF_UNICODE;
    down.ki.dwExtraInfo = GetMagicCode();
    inputs.push_back(down);
    INPUT up = down;
    up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
    inputs.push_back(up);
  }
  ::SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
}

void LaunchCommands(const std::wstring& get_commands) {
void LaunchCommands(const std::wstring& get_commands, DWORD wait_ms) {
  auto commands = StringSplit(
      get_commands,
      L';');  // Quotes should not be used as they can cause errors with paths
              // that contain spaces. Since semicolons rarely appear in names
              // and commands, they are used as delimiters.
  if (commands.empty()) {
    return;
  }
  const std::wstring comspec = ExpandEnvironmentPath(L"%ComSpec%");
  std::vector<HANDLE> processes;
  for (const auto& command : commands) {
    if (command.empty()) {
      continue;
    }
    std::wstring expanded_path = ExpandEnvironmentPath(command);
    ReplaceStringInPlace(expanded_path, L"%app%", GetAppDir());

    // `cmd` waits for the program it runs, so waiting for `cmd` while Chrome
    // runs blocks Chrome and hid IDM's floating bar. See:
    // https://github.com/Bush2021/chrome_plus/issues/130#issuecomment-2925782726
    // `CREATE_NO_WINDOW` hides the console that `cmd` and console programs
    // share, and GUI programs keep their windows. A command that needs a
    // console opens one with `start "" <command>`. See:
    // https://learn.microsoft.com/en-us/windows/win32/procthread/process-creation-flags
    // `/s` stays out: it strips the quotes around a lone path with spaces,
    // which GetPrivateProfileString has already taken from the INI value. See:
    // https://learn.microsoft.com/en-us/windows-server/administration/windows-commands/cmd
    std::wstring command_line = LR"(cmd /d /c ")" + expanded_path + LR"(")";
    STARTUPINFOW startup_info{.cb = sizeof(STARTUPINFOW)};
    PROCESS_INFORMATION process_info{};
    if (::CreateProcessW(comspec.c_str(), command_line.data(), nullptr, nullptr,
                         FALSE, CREATE_NO_WINDOW, nullptr, nullptr,
                         &startup_info, &process_info)) {
      ::CloseHandle(process_info.hThread);
      processes.emplace_back(process_info.hProcess);
      DebugLog(L"Process {}: {}", process_info.dwProcessId, command_line);
    } else {
      DebugLog(L"Can't run {}: error {}", command_line, ::GetLastError());
    }
  }
  if (!processes.empty()) {
    ::WaitForMultipleObjects(static_cast<DWORD>(processes.size()),
                             processes.data(), TRUE, wait_ms);
  }
  for (const HANDLE process : processes) {
    // A command `cmd` can't find exits with 9009, and one still running past
    // the wait with `STILL_ACTIVE` (259).
    DWORD exit_code = 0;
    if (wait_ms > 0 && ::GetExitCodeProcess(process, &exit_code)) {
      DebugLog(L"Process {} exit code: {}", ::GetProcessId(process), exit_code);
    }
    ::CloseHandle(process);
  }
}

[[nodiscard]] bool IsChromeWindow(HWND hwnd) {
  std::array<wchar_t, 256> class_name_buffer{};
  const int length =
      ::GetClassNameW(hwnd, class_name_buffer.data(),
                      static_cast<int>(class_name_buffer.size()));
  if (length == 0) {
    return false;
  }
  const std::wstring_view class_name_view{class_name_buffer.data(),
                                          static_cast<std::size_t>(length)};
  constexpr std::wstring_view target_prefix = L"Chrome_WidgetWin_";
  return class_name_view.starts_with(target_prefix);
}

namespace {

struct ShutdownScan {
  int count = 0;
};

BOOL CALLBACK RequestShutdownEnumProc(HWND hwnd, LPARAM param) {
  auto* scan = reinterpret_cast<ShutdownScan*>(param);
  if (::GetParent(hwnd) != nullptr) {
    return TRUE;  // skip owned/child windows
  }
  if (!::IsWindowVisible(hwnd)) {
    return TRUE;
  }
  std::array<wchar_t, 64> class_name{};
  const int len = ::GetClassNameW(hwnd, class_name.data(),
                                  static_cast<int>(class_name.size()));
  if (len == 0) {
    return TRUE;
  }
  if (std::wstring_view(class_name.data(), static_cast<size_t>(len)) !=
      L"Chrome_WidgetWin_1") {
    return TRUE;  // browser frames only
  }
  DWORD pid = 0;
  ::GetWindowThreadProcessId(hwnd, &pid);
  if (pid == 0) {
    return TRUE;
  }
  std::wstring exe;
  HANDLE process =
      ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
  if (process != nullptr) {
    wchar_t path[MAX_PATH];
    DWORD size = MAX_PATH;
    if (::QueryFullProcessImageNameW(process, 0, path, &size)) {
      exe.assign(path, size);
    }
    ::CloseHandle(process);
  }
  // Scope to this install so other Chromes are never touched.
  const std::wstring want = GetAppDir() + L"\\chrome.exe";
  if (exe.empty() || ::lstrcmpiW(exe.c_str(), want.c_str()) != 0) {
    return TRUE;
  }
  ::PostMessageW(hwnd, WM_CLOSE, 0, 0);
  ++scan->count;
  return TRUE;
}

}  // namespace

int RequestBrowserShutdown() {
  ShutdownScan scan;
  ::EnumWindows(RequestShutdownEnumProc, reinterpret_cast<LPARAM>(&scan));
  return scan.count;
HWND GetChromeRootWindowAt(POINT pt) {
  const HWND hwnd = ::WindowFromPoint(pt);
  const HWND root = hwnd ? ::GetAncestor(hwnd, GA_ROOT) : nullptr;
  return root && IsChromeWindow(root) ? root : nullptr;
}

namespace {

// Modifier keys mapping
constexpr std::pair<std::wstring_view, UINT> kModifierKeys[] = {
    {L"shift", MOD_SHIFT},     {L"ctrl", MOD_CONTROL},
    {L"control", MOD_CONTROL},  // alias
    {L"alt", MOD_ALT},         {L"win", MOD_WIN},
};

// Special virtual keys mapping
constexpr std::pair<std::wstring_view, UINT> kSpecialKeys[] = {
    // Arrow keys
    {L"left", VK_LEFT},
    {L"right", VK_RIGHT},
    {L"up", VK_UP},
    {L"down", VK_DOWN},
    {L"←", VK_LEFT},
    {L"→", VK_RIGHT},
    {L"↑", VK_UP},
    {L"↓", VK_DOWN},
    // Control keys
    {L"esc", VK_ESCAPE},
    {L"escape", VK_ESCAPE},  // alias
    {L"tab", VK_TAB},
    {L"backspace", VK_BACK},
    {L"enter", VK_RETURN},
    {L"return", VK_RETURN},  // alias
    {L"space", VK_SPACE},
    // System keys
    {L"prtsc", VK_SNAPSHOT},
    {L"printscreen", VK_SNAPSHOT},  // alias
    {L"scroll", VK_SCROLL},
    {L"pause", VK_PAUSE},
    // Navigation keys
    {L"insert", VK_INSERT},
    {L"delete", VK_DELETE},
    {L"del", VK_DELETE},  // alias
    {L"home", VK_HOME},
    {L"end", VK_END},
    {L"pageup", VK_PRIOR},
    {L"pgup", VK_PRIOR},  // alias
    {L"pagedown", VK_NEXT},
    {L"pgdn", VK_NEXT},  // alias
};

constexpr bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) {
  if (a.size() != b.size())
    return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (std::towlower(a[i]) != std::towlower(b[i]))  // case-insensitive
      return false;
  }
  return true;
}

template <size_t N>
constexpr std::optional<UINT> FindInKeyMap(
    std::wstring_view key,
    const std::pair<std::wstring_view, UINT> (&map)[N]) {
  for (const auto& [name, code] : map) {
    if (EqualsIgnoreCase(key, name))
      return code;
  }
  return std::nullopt;
}

// Parse function key (F1-F24)
std::optional<UINT> ParseFunctionKey(std::wstring_view key) {
  if (key.size() < 2 || (key[0] != L'F' && key[0] != L'f'))
    return std::nullopt;

  auto num_part = key.substr(1);
  if (num_part.empty() || !std::ranges::all_of(num_part, ::iswdigit))
    return std::nullopt;

  int fx = 0;
  for (wchar_t c : num_part) {
    fx = fx * 10 + (c - L'0');
  }

  if (fx >= 1 && fx <= 24)
    return VK_F1 + fx - 1;
  return std::nullopt;
}

// Parse single character key (A-Z, 0-9, symbols)
std::optional<UINT> ParseCharacterKey(std::wstring_view key) {
  if (key.size() != 1)
    return std::nullopt;

  wchar_t ch = key[0];
  if (std::iswalnum(ch))
    return static_cast<UINT>(std::towupper(ch));

  // For other characters, use `VkKeyScan`
  SHORT scan = ::VkKeyScanW(ch);
  if (scan != -1)
    return LOBYTE(scan);

  return std::nullopt;
}

}  // namespace

UINT ParseHotkeys(std::wstring_view keys, bool no_repeat) {
  UINT modifiers = 0;
  UINT virtual_key = 0;

  for (const auto& part : std::views::split(keys, L'+')) {
    const std::wstring_view key =
        TrimSpaces(std::wstring_view(part.begin(), part.end()));
    if (key.empty())
      continue;
    if (auto mod = FindInKeyMap(key, kModifierKeys)) {
      modifiers |= *mod;
      continue;
    }
    if (auto vk = FindInKeyMap(key, kSpecialKeys)) {
      virtual_key = *vk;
      continue;
    }
    if (auto vk = ParseFunctionKey(key)) {
      virtual_key = *vk;
      continue;
    }
    if (auto vk = ParseCharacterKey(key)) {
      virtual_key = *vk;
      continue;
    }
    // Without the part that is misspelled, the rest would be another hotkey.
    return 0;
  }

  if (no_repeat)
    modifiers |= MOD_NOREPEAT;

  return MAKELPARAM(modifiers, virtual_key);
}

bool HasOtherInstallChromeRunning() {
  const DWORD self_pid = ::GetCurrentProcessId();
  const std::wstring app_dir = GetAppDir();
  if (app_dir.empty()) {
    return false;
  }

  const HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) {
    return false;
  }

  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  bool found = false;
  if (::Process32FirstW(snap, &entry)) {
    do {
      if (entry.th32ProcessID == self_pid) {
        continue;
      }
      HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                     entry.th32ProcessID);
      if (!process) {
        continue;
      }
      wchar_t path[MAX_PATH];
      DWORD size = MAX_PATH;
      const BOOL ok = ::QueryFullProcessImageNameW(process, 0, path, &size);
      ::CloseHandle(process);
      if (!ok || size == 0) {
        continue;
      }
      const std::wstring_view image(path, size);
      // Prefix match, not just AppDir\chrome.exe: Chrome may run from a
      // versioned subdirectory (e.g. <AppDir>\<version>\chrome.exe).
      if (image.size() > app_dir.size() &&
          ::_wcsnicmp(image.data(), app_dir.c_str(), app_dir.size()) == 0 &&
          image[app_dir.size()] == L'\\') {
        found = true;
        break;
      }
    } while (::Process32NextW(snap, &entry));
  }
  ::CloseHandle(snap);
  return found;
}
