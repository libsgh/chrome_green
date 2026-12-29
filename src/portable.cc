#include "portable.h"

#include <windows.h>

#include <shellapi.h>

#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <vector>

#include "appid.h"
#include "config.h"
#include "detours.h"
#include "diaglog.h"
#include "hosts_manager.h"
#include "httpserver.h"
#include "utils.h"

namespace {

bool IsWhitespace(wchar_t ch) {
  switch (ch) {
    case L' ':
    case L'\t':
    case L'\n':
    case L'\r':
      return true;
    default:
      return false;
  }
}

// Require the switch to be a whole word: whitespace or a string boundary must
// precede and follow it, so "--foo" won't match inside "--foobar".
std::wstring_view::size_type FindStandaloneSwitch(
    std::wstring_view command_line,
    std::wstring_view flag) {
  auto pos = command_line.find(flag);
  while (pos != std::wstring_view::npos) {
    const bool at_start = pos == 0 || IsWhitespace(command_line[pos - 1]);
    const auto after = pos + flag.size();
    const bool at_end =
        after >= command_line.size() || IsWhitespace(command_line[after]);
    if (at_start && at_end) {
      return pos;
    }
    pos = command_line.find(flag, pos + flag.size());
  }
  return std::wstring_view::npos;
}

void TrimTrailingWhitespace(std::wstring& text) {
  while (!text.empty() && IsWhitespace(text.back())) {
    text.pop_back();
  }
}

// Parse command line string into argument vector, skipping the executable name.
std::vector<std::wstring> ParseCommandLineArgs(const std::wstring& command_line,
                                               size_t reserve_extra = 15) {
  std::vector<std::wstring> args;
  if (command_line.empty()) {
    args.reserve(reserve_extra);
    return args;
  }

  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(command_line.c_str(), &argc);
  if (!argv) {
    args.reserve(reserve_extra);
    return args;
  }

  const size_t original_arg_count =
      argc > 0 ? static_cast<size_t>(argc - 1) : 0;
  args.reserve(original_arg_count + reserve_extra);
  for (int i = 1; i < argc; ++i) {
    args.emplace_back(argv[i]);
  }
  LocalFree(argv);

  return args;
}

// Splits `args` at each switch, so that a value can hold spaces with or without
// quotation marks around it or the whole switch. The marks aren't part of the
// argument, as on a command line.
std::vector<std::wstring> ParseConfiguredArgs(std::wstring_view args) {
  std::vector<std::wstring> result;
  const auto is_switch = [args](size_t pos) {
    return args.substr(pos).starts_with(L"--") ||
           args.substr(pos).starts_with(L"\"--");
  };
  auto start = args.find(L"--");
  if (start != std::wstring_view::npos && start > 0 &&
      args[start - 1] == L'"') {
    --start;
  }
  while (start != std::wstring_view::npos) {
    bool quoted = false;
    size_t backslashes = 0;
    auto end = start;
    while (end < args.size() &&
           (quoted || args[end] != L' ' || !is_switch(end + 1))) {
      // An odd number of backslashes makes the mark part of the text.
      if (args[end] == L'"' && backslashes % 2 == 0) {
        quoted = !quoted;
      }
      backslashes = args[end] == L'\\' ? backslashes + 1 : 0;
      ++end;
    }
    std::wstring arg(args.substr(start, end - start));
    TrimTrailingWhitespace(arg);
    if (arg.contains(L'"')) {
      arg = ParseCommandLineArgs(L"chrome.exe " + arg) |
            std::views::join_with(L' ') | std::ranges::to<std::wstring>();
    }
    result.push_back(std::move(arg));
    start = end == args.size() ? std::wstring_view::npos : end + 1;
  }
  return result;
}

// Split command line to extract `--single-argument` suffix if present.
std::pair<std::wstring, std::wstring> SplitSingleArgumentSwitch(
    const std::wstring& command_line) {
  constexpr std::wstring_view kSingleArgument = L"--single-argument";
  const auto single_argument_pos =
      FindStandaloneSwitch(command_line, kSingleArgument);

  if (single_argument_pos == std::wstring_view::npos) {
    return {command_line, L""};
  }

  std::wstring prefix = command_line.substr(0, single_argument_pos);
  std::wstring suffix = command_line.substr(single_argument_pos);
  TrimTrailingWhitespace(prefix);

  return {std::move(prefix), std::move(suffix)};
}

// Separate arguments before and after the `--` sentinel.
std::pair<std::vector<std::wstring>, std::vector<std::wstring>>
SeparateSentinelArgs(std::vector<std::wstring> args) {
  size_t sentinel_index = args.size();
  for (size_t i = 0; i < args.size(); ++i) {
    if (args[i] == L"--") {
      sentinel_index = i;
      break;
    }
  }

  if (sentinel_index == args.size()) {
    return {std::move(args), {}};
  }

  std::vector<std::wstring> trailing_args(args.begin() + sentinel_index,
                                          args.end());
  args.erase(args.begin() + sentinel_index, args.end());

  return {std::move(args), std::move(trailing_args)};
}

// Merge and process arguments, combining `--disable-features` flags.
struct ProcessedArgs {
  std::vector<std::wstring> final_args;
  bool has_user_data_dir = false;
  bool has_disk_cache_dir = false;
};

ProcessedArgs ProcessAndMergeArgs(const std::vector<std::wstring>& args) {
  ProcessedArgs result;
  result.final_args.reserve(args.size() + 4);

  std::wstring combined_features;
  const std::wstring disable_features_prefix = L"--disable-features=";

  for (const auto& arg : args) {
    if (arg.starts_with(disable_features_prefix)) {
      if (!combined_features.empty()) {
        combined_features.append(L",");
      }
      combined_features.append(arg.substr(disable_features_prefix.length()));
    } else {
      if (arg.starts_with(L"--user-data-dir=")) {
        result.has_user_data_dir = true;
      }
      if (arg.starts_with(L"--disk-cache-dir=")) {
        result.has_disk_cache_dir = true;
      }
      result.final_args.push_back(arg);
    }
  }

  // Rebuild the argument list with the final, single `--disable-features`
  // flag, since Chrome expects only one such flag.
  if (!combined_features.empty()) {
    combined_features.append(L",");
  }
  // `WinSboxNoFakeGdiInit` is force-disabled so the injected `version.dll` can
  // load inside sandboxed Chrome sub-processes: with the feature enabled, a
  // win32k-lockdown process fails to load gdi32/user32 rather than getting a
  // fake init, which breaks the injected DLL's dependencies (Chromium
  // `sandbox/policy/features.cc`). Dedupe in case a caller already had it.
  if (combined_features.find(L"WinSboxNoFakeGdiInit") == std::wstring::npos)
    combined_features.append(L"WinSboxNoFakeGdiInit");
  result.final_args.emplace_back(disable_features_prefix + combined_features);

  return result;
}

// Inject additional arguments based on config settings.
void InjectConfigPaths(std::vector<std::wstring>& args,
                       bool has_user_data_dir,
                       bool has_disk_cache_dir) {
  if (!has_user_data_dir) {
    if (auto userdata = config.GetUserDataDir(); userdata.has_value()) {
      args.emplace_back(L"--user-data-dir=" + *userdata);
    }
  }
  if (!has_disk_cache_dir) {
    if (auto diskcache = config.GetDiskCacheDir(); diskcache.has_value()) {
      args.emplace_back(L"--disk-cache-dir=" + *diskcache);
    }
  }
}

// Reassemble final command line from arguments and suffix.
std::wstring ReassembleCommandLine(const std::vector<std::wstring>& args,
                                   const std::wstring& suffix) {
  std::wstring result = JoinArgsString(args, L" ");
  if (!suffix.empty()) {
    if (!result.empty()) {
      result.push_back(L' ');
    }
    result.append(suffix);
  }
  return result;
}

std::wstring GetCommand(LPWSTR param) {
  if (!param) {
    return L"";
  }

  // The `--single-argument` switch is a special case used by the Windows Shell
  // for file associations. Standard parsers like `CommandLineToArgvW` can
  // incorrectly split the argument that follows it (typically a file path with
  // spaces). To handle this, and consistent with Chromium's implementation
  // (https://github.com/chromium/chromium/blob/51ef426ae939dfa43c870ca1808a1c74dc46ce37/base/command_line.cc#L73),
  // we split the command line here. The part before the switch will be parsed
  // and modified, while the switch and its entire argument will be appended
  // verbatim at the end. Fix
  // https://github.com/Bush2021/chrome_plus/issues/181. (upstream)
  auto [command_line, suffix] = SplitSingleArgumentSwitch(param);
  auto args = ParseCommandLineArgs(command_line);
  auto [main_args, trailing_args] = SeparateSentinelArgs(std::move(args));

  const auto& config_args = config.GetCommandLine();
  DebugLog(L"config_args: {}", config_args);
  auto parsed_config_args = ParseConfiguredArgs(config_args);
  main_args.insert(main_args.end(), parsed_config_args.begin(),
                   parsed_config_args.end());

  // Page translation: point Chromium's TranslateScript at our local shim so
  // the configured provider (Microsoft by default) is used instead of Google.
  const auto& translate = config.GetTranslateConfig();
  if (translate.enabled) {
    const std::wstring origin = L"http://127.0.0.1:" +
                                std::to_wstring(ReserveConfigServerPort()) +
                                L"/";
    bool has_script = false;
    bool has_origin = false;
    for (const auto& a : main_args) {
      if (a.starts_with(L"--translate-script-url=") ||
          a == L"--translate-script-url") {
        has_script = true;
      }
      if (a.starts_with(L"--translate-security-origin=") ||
          a == L"--translate-security-origin") {
        has_origin = true;
      }
    }
    if (!has_script) {
      main_args.push_back(L"--translate-script-url=" + origin +
                          L"translate/element.js");
    }
    if (!has_origin) {
      main_args.push_back(L"--translate-security-origin=" + origin);
    }
    AppendTranslateLog("launch: injected --translate-script-url=" +
                       WStringToUtf8(origin) + "translate/element.js" +
                       (has_script ? " (script override already present)" : "") +
                       (has_origin ? " (origin override already present)" : ""));
  } else {
    AppendTranslateLog("launch: translation disabled, no script override injected");
  }

  // Ensure --portable is present exactly once (it may already be on the line
  // when we are launched from a pinned item / shortcut).
  bool has_portable = false;
  for (const auto& a : main_args) {
    if (a == L"--portable") {
      has_portable = true;
      break;
    }
  }
  if (!has_portable) main_args.emplace_back(L"--portable");

  auto processed = ProcessAndMergeArgs(main_args);
  InjectConfigPaths(processed.final_args, processed.has_user_data_dir,
                    processed.has_disk_cache_dir);

  // Inject domain-mapping (域名映射) rules via Chromium's --host-resolver-rules.
  // This only affects this Chrome (not the system hosts), needs no
  // administrator rights, and takes effect after a restart. Guarded against a
  // user-supplied duplicate switch.
  if (auto resolver_switch = resolver::BuildResolverRulesSwitch();
      !resolver_switch.empty()) {
    // Check against a user-supplied duplicate switch.  We must look at the
    // raw argv entries here: FindStandaloneSwitch() expects a standalone flag
    // (followed by whitespace) and fails for --name=value forms, and JoinArgsString()
    // would add quotes around values containing spaces.
    bool has_resolver = false;
    for (const auto& a : processed.final_args) {
      if (a.starts_with(L"--host-resolver-rules=") ||
          a == L"--host-resolver-rules") {
        has_resolver = true;
        break;
      }
    }
    if (!has_resolver) {
      processed.final_args.push_back(resolver_switch);
    }
  }

  // Inject --test-type to suppress the "unsupported command-line flag" infobar
  // (e.g. from --host-resolver-rules / --translate-script-url). Auto-enabled
  // whenever domain mapping or translation enhancement is on; also opt-in via
  // the explicit config switch. Has side effects (some security/warning UIs,
  // including certificate-error prompts, are muted). Guarded against a
  // user-supplied duplicate switch.
  if (config.IsSuppressCmdlineWarning() || config.IsResolverEnabled() ||
      translate.enabled) {
    bool has_test_type = false;
    for (const auto& a : processed.final_args) {
      if (a == L"--test-type" || a.starts_with(L"--test-type=")) {
        has_test_type = true;
        break;
      }
    }
    if (!has_test_type) {
      processed.final_args.push_back(L"--test-type");
    }
  }

  processed.final_args.insert(processed.final_args.end(), trailing_args.begin(),
                              trailing_args.end());
  return ReassembleCommandLine(processed.final_args, suffix);
}

// Puts `process` in a job that ends it when this process ends, however this
// process ends: the job closes with its last handle, which only this process
// holds because the handle isn't inheritable. Whatever `process` starts stays
// out of the job, by default or when it asks to break away (Chrome's
// `force_breakaway_from_job_` in base/process/launch.h, which needs
// `JOB_OBJECT_LIMIT_BREAKAWAY_OK`). So startup commands, other programs Chrome
// opens and a browser it relaunches outlive this process.
// https://learn.microsoft.com/en-us/windows/win32/api/winnt/ns-winnt-jobobject_basic_limit_information
bool EndWithThisProcess(HANDLE process) {
  const HANDLE job = ::CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{
      .BasicLimitInformation = {.LimitFlags =
                                    JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
                                    JOB_OBJECT_LIMIT_BREAKAWAY_OK |
                                    JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK}};
  return job &&
         ::SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                   &limits, sizeof(limits)) &&
         ::AssignProcessToJobObject(job, process);
}

}  // namespace

void Portable(LPWSTR param) {
  wchar_t path[MAX_PATH];
  ::GetModuleFileName(nullptr, path, MAX_PATH);

  HANDLE browser_process = nullptr;
  // Build the relaunch command line inside an inner block so every local
  // std::wstring / std::vector is destroyed normally BEFORE ExitProcess().
  // ExitProcess skips C++ stack unwinding, but the MSVC Debug STL
  // (_ITERATOR_DEBUG_LEVEL=2) still validates still-live containers during
  // process teardown and aborts with "string iterators in range are from
  // different containers". Destroying them here keeps the debug build clean
  // while the release build is unaffected.
  {
    std::wstring args = GetCommand(param);
    std::wstring command_line = QuoteSpaceIfNeeded(path);
    if (!args.empty()) {
      command_line.push_back(L' ');
      command_line.append(args);
    }
    // Cap very long command lines (Chrome can append open-tab URLs etc.) so the
    // diagnostic log stays readable.
    std::wstring logged = command_line;
    if (logged.size() > 4000) {
      logged.resize(4000);
      logged += L" ...(truncated)";
    }
    DiagLog(L"[PORTABLE] relaunch command line:\n{}", logged);
    std::vector<wchar_t> command_line_buffer(command_line.begin(),
                                             command_line.end());
    command_line_buffer.emplace_back(L'\0');

    // Windows has no exec, so the browser has to stand in for this process
    // toward whoever started chrome.exe. Automation tools talk to Chrome over
    // handles it inherits: the standard handles, the C runtime descriptors 3 and
    // 4 in `lpReserved2` that `--remote-debugging-pipe` reads (Puppeteer,
    // Playwright; content/browser/devtools/devtools_pipe_handler.cc), and raw
    // handle values in `--remote-debugging-io-pipes` (ChromeDriver;
    // chrome/test/chromedriver/net/pipe_builder.cc). An inherited handle keeps
    // its value, so passing every inheritable handle on keeps all three valid.
    // A shortcut's "Run" setting, such as "Minimized", comes in `wShowWindow`.
    // https://github.com/Bush2021/chrome_plus/issues/307
    STARTUPINFOW creator{};
    ::GetStartupInfoW(&creator);
    STARTUPINFOW startup_info{
        .cb = sizeof(startup_info),
        .dwFlags = creator.dwFlags &
                   (STARTF_USESHOWWINDOW | STARTF_USESTDHANDLES),
        .wShowWindow = creator.wShowWindow,
        .cbReserved2 = creator.cbReserved2,
        .lpReserved2 = creator.lpReserved2,
        .hStdInput = creator.hStdInput,
        .hStdOutput = creator.hStdOutput,
        .hStdError = creator.hStdError};
    PROCESS_INFORMATION process_info{};
    const std::wstring& current_directory = GetAppDir();
    // Keep this pre-entry relaunch on `CreateProcessW` instead of
    // `ShellExecuteExW`. This code runs before Chromium's entry point, and the
    // crash in #252 was captured while `ShellExecuteExW` had loaded
    // shell32/Windows.Storage into that partially initialized injected chrome.exe
    // process. Chromium's normal Windows launch path also uses `CreateProcessW`
    // directly, after setting the browser process CWD to the executable
    // directory. See:
    // https://chromium.googlesource.com/chromium/src/+/HEAD/base/process/launch_win.cc#388
    // https://chromium.googlesource.com/chromium/src/+/HEAD/chrome/app/chrome_exe_main_win.cc#61
    // https://github.com/Bush2021/chrome_plus/issues/252 (upstream)
    if (!::CreateProcessW(path, command_line_buffer.data(), nullptr, nullptr,
                          TRUE, 0, nullptr, current_directory.c_str(),
                          &startup_info, &process_info)) {
      DebugLog(L"Create portable process failed: {}", GetLastError());
      return;
    }
    ::CloseHandle(process_info.hThread);
    // The tools also watch the process they started: its exit stands for the
    // browser's, and ending it ends the browser. But while this process lives on
    // as the browser's parent, IDM's download panel doesn't show. So it stays
    // only for a browser started for a program: with a DevTools switch, as these
    // tools do, or headless, as for `--screenshot` and `--print-to-pdf`, whose
    // callers wait for the file.
    // https://github.com/Bush2021/chrome_plus/issues/130
    if (!GetSwitchValue(param, L"--remote-debugging-pipe") &&
        !GetSwitchValue(param, L"--remote-debugging-port") &&
        !GetSwitchValue(param, L"--headless")) {
      ::CloseHandle(process_info.hProcess);
      ExitProcess(0);
    }
    browser_process = process_info.hProcess;
    // Wait in the executable's directory so this process doesn't hold on to the
    // creator's working directory, which the browser lets go of too
    // (`SetCwdForBrowserProcess` in chrome/app/chrome_exe_main_win.cc).
    ::SetCurrentDirectoryW(current_directory.c_str());
  }

  if (!EndWithThisProcess(browser_process)) {
    DebugLog(L"Can't tie the browser to the launcher: error {}",
             GetLastError());
  }
  ::WaitForSingleObject(browser_process, INFINITE);
  DWORD exit_code = 0;
  ::GetExitCodeProcess(browser_process, &exit_code);
  ExitProcess(exit_code);
}

// ---------------------------------------------------------------------------
// Command-line injection via GetCommandLineW hook
// ---------------------------------------------------------------------------
// Rebuilding the PEB ProcessParameters->CommandLine did NOT take effect:
// Chrome (base::CommandLine) and the CRT parse the command line through
// GetCommandLineW(), and Chrome had apparently already cached the value by the
// time we ran (a pinned/shortcut launch landed on the DEFAULT profile, i.e. the
// portable --user-data-dir was ignored). So instead we hook GetCommandLineW()
// itself and serve the rebuilt (portable) command line to every caller — the
// CRT argc-argv parsing and Chrome's base::CommandLine both go through it.
static std::wstring g_injected_cmdline;

typedef LPWSTR(WINAPI* FnGetCommandLineW)();
static FnGetCommandLineW RealGetCommandLineW = nullptr;

static LPWSTR WINAPI MyGetCommandLineW() {
  if (!g_injected_cmdline.empty())
    return const_cast<wchar_t*>(g_injected_cmdline.c_str());
  return RealGetCommandLineW();
}

static void InstallCommandLineHook() {
  static bool installed = false;
  if (installed) return;
  installed = true;
  HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
  if (!k32) return;
  RealGetCommandLineW = reinterpret_cast<FnGetCommandLineW>(
      GetProcAddress(k32, "GetCommandLineW"));
  if (!RealGetCommandLineW) return;
  DetourTransactionBegin();
  DetourUpdateThread(GetCurrentThread());
  DetourAttach(reinterpret_cast<PVOID*>(&RealGetCommandLineW),
               reinterpret_cast<PVOID>(MyGetCommandLineW));
  DetourTransactionCommit();
}

// Rebuild THIS process's command line with the full portable argument set —
// identical to what Portable()'s relaunch would produce — and serve it through
// the GetCommandLineW hook instead of relaunching.
//
// Why: a pinned / desktop shortcut that carries --portable goes straight to
// ChromeGreen() WITHOUT a relaunch, so the config-driven switches
// (--user-data-dir / --disk-cache-dir / merged --disable-features incl.
// WinSboxNoFakeGdiInit) would never be applied. Chrome would then start with
// the DEFAULT (non-portable) profile — the portable identity is lost and it can
// collide with a system Chrome on the same profile (→ flash exit).
//
// We run BEFORE Chrome's entry point (Loader → ChromeGreenCommand → this), so
// the standard base::CommandLine / CRT argc-argv parsing later picks up the
// switches exactly as if they had been passed on the real command line.
void ApplyPortableArgsToCommandLine() {
  InstallCommandLineHook();
  LPWSTR cmd = ::GetCommandLineW();  // real (not yet injected) or injected
  if (!cmd) return;

  // Idempotent: if the command line already carries the portable profile path,
  // it was either launched by Portable()'s relaunch (its REAL command line has
  // it) or already injected — do not rebuild (rebuilding duplicates switches
  // like --portable / --disable-features, which we want to avoid).
  if (GetSwitchValue(cmd, L"--user-data-dir").has_value()) return;

  int argc = 0;
  wchar_t** argv = CommandLineToArgvW(cmd, &argc);
  if (!argv || argc < 1) return;
  std::wstring exe = argv[0];
  LocalFree(argv);

  std::wstring args = GetCommand(cmd);  // full portable arg set (--portable,
                                        // --disable-features=..., config paths)
  std::wstring new_cmd = QuoteSpaceIfNeeded(exe);
  if (!args.empty()) {
    new_cmd.push_back(L' ');
    new_cmd.append(args);
  }

  // Serve the rebuilt command line to every subsequent GetCommandLineW() call
  // (CRT __wgetmainargs / base::CommandLine / Chrome internals).
  g_injected_cmdline = std::move(new_cmd);

  std::wstring logged = g_injected_cmdline;
  if (logged.size() > 4000) {
    logged.resize(4000);
    logged += L" ...(truncated)";
  }
  DiagLog(L"[PORTABLE] rebuilt command line with portable args:\n{}", logged);
}

std::optional<std::wstring> GetSwitchValue(LPWSTR param,
                                           std::wstring_view name) {
  if (!param) {
    return std::nullopt;
  }
  auto [command_line, suffix] = SplitSingleArgumentSwitch(param);
  auto [main_args, trailing_args] =
      SeparateSentinelArgs(ParseCommandLineArgs(command_line));
  for (const std::wstring_view arg : main_args) {
    if (arg == name) {
      return L"";
    }
    if (arg.starts_with(name) && arg[name.size()] == L'=') {
      return std::wstring(arg.substr(name.size() + 1));
    }
  }
  return std::nullopt;
}
