#include <windows.h>

#include <psapi.h>
#include <shobjidl.h>

#include <atomic>
#include <string>
#include <thread>

#include "detours.h"

#include "aboutpage.h"
#include "actionhotkey.h"
#include "appid.h"
#include "config.h"
#include "contextualsearch.h"
#include "dragdrop.h"
#include "green.h"
#include "hijack.h"
#include "hosts_manager.h"
#include "hotkey.h"
#include "inputhook.h"
#include "keycapture.h"
#include "keymapping.h"
#include "httpserver.h"
#include "policies.h"
#include "portable.h"
#include "tabbookmark.h"
#include "tools.h"
#include "upgradenotification.h"
#include "updater.h"
#include "utils.h"
#include "version.h"

using Startup = int (*)();
constexpr DWORD kExitCommandsWaitMs = 3000;
static std::atomic<bool> should_run_exit_cmd = false;
Startup ExeMain = nullptr;
auto RawExitProcess = ExitProcess;

namespace {

// The ID of the user data directory this process owns as a browser, empty when
// it doesn't own one yet. `ProcessSingleton::Create` in
// chrome/browser/process_singleton_win.cc titles a message window with the
// directory. `base/win/message_window.cc` names the class, which other windows
// of the process share, but their titles aren't directories.
std::wstring GetDirectoryId(const std::wstring& path) {
  const HANDLE directory =
      ::CreateFileW(path.c_str(), 0,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                    nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (directory == INVALID_HANDLE_VALUE) {
    return L"";
  }
  // The file index and the volume serial number identify a file on a computer:
  // https://learn.microsoft.com/en-us/windows/win32/api/fileapi/ns-fileapi-by-handle_file_information
  BY_HANDLE_FILE_INFORMATION info{};
  const BOOL succeeded = ::GetFileInformationByHandle(directory, &info);
  ::CloseHandle(directory);
  if (!succeeded) {
    return L"";
  }
  return std::to_wstring(info.dwVolumeSerialNumber) + L"-" +
         std::to_wstring(info.nFileIndexHigh) + L"-" +
         std::to_wstring(info.nFileIndexLow);
}

std::wstring FindOwnedUserDataDirId() {
  constexpr wchar_t kWindowClass[] = L"Chrome_MessageWindow";
  for (HWND window =
           ::FindWindowExW(HWND_MESSAGE, nullptr, kWindowClass, nullptr);
       window;
       window = ::FindWindowExW(HWND_MESSAGE, window, kWindowClass, nullptr)) {
    DWORD process_id = 0;
    ::GetWindowThreadProcessId(window, &process_id);
    if (process_id != ::GetCurrentProcessId()) {
      continue;
    }
    wchar_t title[MAX_PATH] = {};
    ::GetWindowTextW(window, title, MAX_PATH);
    std::wstring directory_id = GetDirectoryId(title);
    if (!directory_id.empty()) {
      return directory_id;
    }
  }
  return L"";
}

std::wstring WaitForOwnedUserDataDirId() {
  constexpr DWORD kPollMs = 50;
  std::wstring directory_id = FindOwnedUserDataDirId();
  while (directory_id.empty()) {
    ::Sleep(kPollMs);
    directory_id = FindOwnedUserDataDirId();
  }
  return directory_id;
}

// Every `--portable` process gets here, including one that only hands its
// command line to the browser on the same user data directory. The startup and
// exit commands belong to the browser, and a process that hands off exits
// without owning the directory, so this waits on a thread for that ownership.
// `ShutdownPostThreadsStop` in chrome/browser/lifetime/browser_shutdown.cc
// relaunches the browser while the old one is still exiting, so ownership also
// isn't enough: the old browser may not have finished its exit commands. The
// mutex orders the two. Its name comes from the directory's ID because Chrome
// locks a file inside the directory, which makes every spelling of its path one
// browser.
void RunStartupCommands() {
  if (config.GetLaunchOnStartup().empty() &&
      config.GetLaunchOnExit().empty()) {
    return;
  }
  std::thread([] {
    const std::wstring directory_id = WaitForOwnedUserDataDirId();
    const std::wstring mutex_name = L"Local\\chromegreen-launch-" + directory_id;
    const HANDLE mutex = ::CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    if (!mutex || ::WaitForSingleObject(mutex, INFINITE) == WAIT_FAILED) {
      return;
    }
    should_run_exit_cmd = true;
    LaunchCommands(config.GetLaunchOnStartup());
    // A mutex goes with the thread that owns it, so this thread has to outlive
    // the browser. Its end abandons the mutex, and the next browser's wait
    // returns WAIT_ABANDONED, which here means only that the holder is gone.
    // https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects
    ::Sleep(INFINITE);
  }).detach();
}

// ExitProcess ends every other thread before DLL_PROCESS_DETACH, and with them
// the owner of the mutex. A relaunched browser would then run its startup
// commands ahead of the exit commands, which may be a `taskkill` of what those
// startup commands started. So run the exit commands here, and let the mutex
// go only when they finish.
// https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-exitprocess
DECLSPEC_NORETURN void WINAPI MyExitProcess(UINT exit_code) {
  if (should_run_exit_cmd.exchange(false)) {
    LaunchCommands(config.GetLaunchOnExit(), kExitCommandsWaitMs);
  }
  RawExitProcess(exit_code);
}

void InstallExitProcessHook() {
  DetourTransactionBegin();
  DetourUpdateThread(GetCurrentThread());
  DetourAttach(reinterpret_cast<LPVOID*>(&RawExitProcess),
               reinterpret_cast<void*>(MyExitProcess));
  const auto status = DetourTransactionCommit();
  if (status != NO_ERROR) {
    DebugLog(L"InstallExitProcessHook failed: {}", status);
  }
}

}  // namespace

void ChromeGreen() {
  // Let the Portable() launcher exit before reserving the config port, so the
  // HTTP server binds the same port baked into --translate-script-url.
  WaitForParentLauncherExit();

  // Force Chrome's AppUserModelID to our install-unique id and register the
  // matching icon, so the taskbar button groups with pinned shortcuts.
  SetAppId();

  // Portable hijack patch.
  MakeGreen();

  // Ignore enterprise policies.
  IgnorePolicies();

  // Initialize key mapping and translate key
  KeyMapping();

  // Register the boss-key hotkey (global, works even when Chrome is hidden).
  GetHotkey();

  // Enhancement of the tab bar / bookmarks (ported from chrome_plus).
  // Must run before InstallInputHooks() so its handlers are registered first.
  TabBookmark();

  // OLE drop-target hook: dropped links open in a background tab.
  DragLinkNewTab();

  // Action hotkeys: configured shortcuts that open a new window or batch-open
  // a list of URLs as tabs. Must run before InstallInputHooks().
  ActionHotkeys();

  // Backend-assisted hotkey capture: a highest-priority keyboard handler that
  // swallows keys while the config page is recording, so Chrome's own
  // accelerators never steal the capture. Must run before InstallInputHooks().
  InitKeyCapture();

  // Install input hooks (must be called after all handlers are registered).
  InstallInputHooks();

  // Reserve a per-install config port BEFORE patching the about page, so the
  // config-page links baked into chrome://settings/about match the port the
  // HTTP server will actually bind (and survive an occupied base port).
  ReserveConfigServerPort();

  // Inject the about-page card + CSS via the locale pak (browser only).
  // Runs after ReserveConfigServerPort() so the baked config URL matches the
  // port the HTTP server will bind.
  PatchAboutPage();

  // Redirect contextual-search (selection right-click translate) to our local
  // server. Runs after ReserveConfigServerPort() so the patched URL carries
  // the same port the HTTP server will bind.
  if (config.GetTranslateConfig().enabled) {
    PatchContextualSearchTemplate();
  }

  // Suppress Chrome's false "out of date" upgrade notification.
  SuppressFalseUpgradeNotification();

  // Initialize the updater (HTTP server + auto-check).
  InitUpdater();

  // Start the background domain-mapping (域名映射) subscription refresh thread.
  resolver::StartResolverRefresh();
}

void ChromeGreenCommand(LPWSTR param) {
  if (!GetSwitchValue(param, L"--portable").has_value()) {
    Portable(param);
  } else {
    // Launched with --portable (pinned item / desktop shortcut): make sure the
    // configured portable paths (--user-data-dir / --disk-cache-dir) are on
    // THIS process's command line too. Without this the shortcut would use the
    // default (non-portable) profile and the portable identity would be lost.
    ApplyPortableArgsToCommandLine();
    ChromeGreen();
    InstallExitProcessHook();
    RunStartupCommands();
  }
}

int Loader() {
  // Only main interface.
  LPWSTR param = GetCommandLineW();
  // A switch without a value also means the browser (`GetProcessType` in
  // chrome/install_static/install_util.cc). Match whole arguments, not substrings:
  // a URL can contain e.g. `content-type=` or `--portable`.
  const std::wstring process_type =
      GetSwitchValue(param, L"--type").value_or(L"");
  if (process_type.empty()) {
    // Only the first browser process of this install may apply a pending
    // update. External apps opening a URL spawn a short-lived chrome.exe that
    // forwards the URL to the running browser and exits; treating it as a
    // startup would pop the CG updater window and kill the live instance.
    if (!HasOtherInstallChromeRunning()) {
      ApplyPendingUpdate();
    }
    ChromeGreenCommand(param);
  }

  // Return to the main function.
  int r = ExeMain();
  return r;
}

void InstallLoader() {
  // Get the address of the original entry point of the main module.
  MODULEINFO mi;
  GetModuleInformation(GetCurrentProcess(), GetModuleHandle(nullptr), &mi,
                       sizeof(MODULEINFO));
  ExeMain = reinterpret_cast<Startup>(mi.EntryPoint);

  DetourTransactionBegin();
  DetourUpdateThread(GetCurrentThread());
  DetourAttach(reinterpret_cast<LPVOID*>(&ExeMain),
               reinterpret_cast<void*>(Loader));
  auto status = DetourTransactionCommit();
  if (status != NO_ERROR) {
    DebugLog(L"InstallLoader failed: {}", status);
  }
}

__declspec(dllexport) void portable() {}

BOOL WINAPI DllMain(HINSTANCE hModule, DWORD dwReason, LPVOID pv) {
  if (dwReason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hModule);
    hInstance = hModule;

    // Maintain the original function of system DLLs.
    LoadSysDll(hModule);

    InstallLoader();
  } else if (dwReason == DLL_PROCESS_DETACH) {
    ShutdownUpdater();
  }
  return TRUE;
}
