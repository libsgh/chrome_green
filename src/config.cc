#include "config.h"

#include <windows.h>

#include <algorithm>
#include <optional>
#include <ranges>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "utils.h"

// Defined in update.cc; AddDebugLog() no-ops while this is false.
extern bool g_enable_debug_log;

namespace {

std::wstring_view TrimSpaces(std::wstring_view text) {
  const auto begin = text.find_first_not_of(L" \t");
  return begin == std::wstring_view::npos
             ? std::wstring_view{}
             : text.substr(begin, text.find_last_not_of(L" \t") - begin + 1);
}

std::vector<std::pair<std::wstring, std::wstring>> GetIniSection(
    const wchar_t* section) {
  // The most that Windows returns.
  std::vector<wchar_t> buffer(32767);
  ::GetPrivateProfileSectionW(section, buffer.data(),
                              static_cast<DWORD>(buffer.size()),
                              GetIniPath().c_str());
  std::vector<std::pair<std::wstring, std::wstring>> entries;
  for (const wchar_t* line = buffer.data(); *line; line += wcslen(line) + 1) {
    const std::wstring_view entry(line);
    const auto equals = entry.find(L'=');
    if (equals == std::wstring_view::npos) {
      continue;
    }
    const std::wstring_view key = TrimSpaces(entry.substr(0, equals));
    if (!key.empty()) {
      entries.emplace_back(key, TrimSpaces(entry.substr(equals + 1)));
    }
  }
  return entries;
}

}  // namespace

Config& Config::Instance() {
  static Config instance;
  return instance;
}

Config::Config() {
  LoadConfig();
}

void Config::LoadConfig() {
  // If the INI is missing, materialize a full default file first so it exists
  // on disk (and is editable) after the first launch.
  EnsureIniExists();

  // general
  command_line_ = LoadCommandLine();
  launch_on_startup_ = GetIniString(L"general", L"launch_on_startup", L"");
  launch_on_exit_ = GetIniString(L"general", L"launch_on_exit", L"");
  user_data_dir_raw_ = GetIniString(L"general", L"data_dir", L"%app%\\..\\Data");
  disk_cache_dir_raw_ = GetIniString(L"general", L"cache_dir", L"%app%\\..\\Cache");
  user_data_dir_ = LoadDirPath(L"data");
  disk_cache_dir_ = LoadDirPath(L"cache");
  cg_data_dir_raw_ = GetIniString(L"general", L"cg_data_dir", L"%app%\\..\\Cache");
  cg_data_dir_ = LoadCgDataDir();
  if (cg_data_dir_)
    cg_data_root_ = *cg_data_dir_ + L"\\ChromeGreenData";
  else
    cg_data_root_.reset();
  translate_key_ = GetIniString(L"general", L"translate_key", L"");
  translate_.enabled =
      ::GetPrivateProfileIntW(L"translate", L"enabled", 1,
                              GetIniPath().c_str()) != 0;
  translate_.provider = GetIniString(L"translate", L"provider", L"microsoft");
  if (translate_.provider != L"bilibili" &&
      translate_.provider != L"mymemory" &&
      translate_.provider != L"custom" && translate_.provider != L"ai") {
    translate_.provider = L"microsoft";
  }
  translate_.fallback =
      ::GetPrivateProfileIntW(L"translate", L"fallback", 0,
                              GetIniPath().c_str()) != 0;
  translate_.api_key = GetIniString(L"translate", L"api_key", L"");
  translate_.ai_url = GetIniString(
      L"translate", L"ai_url", L"https://api.openai.com/v1/chat/completions");
  translate_.ai_model = GetIniString(L"translate", L"ai_model", L"gpt-4o-mini");
  translate_.custom_url = GetIniString(L"translate", L"custom_url", L"");
  translate_.custom_method =
      GetIniString(L"translate", L"custom_method", L"POST");
  translate_.custom_headers = GetIniString(
      L"translate", L"custom_headers", L"Content-Type: application/json");
  translate_.custom_body = GetIniString(
      L"translate", L"custom_body",
      L"{\"text\":\"{text}\",\"from\":\"{from}\",\"to\":\"{to}\"}");
  translate_.custom_result_path =
      GetIniString(L"translate", L"custom_result_path", L"");
  translate_.use_cors_proxy =
      ::GetPrivateProfileIntW(L"translate", L"use_cors_proxy", 0,
                              GetIniPath().c_str()) != 0;
  translate_.cors_proxy_url =
      GetIniString(L"translate", L"cors_proxy_url",
                   L"https://corsproxy.io/?url={url}");
  translate_.log_text =
      ::GetPrivateProfileIntW(L"translate", L"log_text", 0,
                              GetIniPath().c_str()) != 0;
  boss_key_ = GetIniString(L"general", L"boss_key", L"");
  open_new_window_ = GetIniString(L"general", L"open_new_window", L"");
  open_url_group_ = GetIniString(L"general", L"open_url_group", L"");
  // URL group: [url_group] section, numbered keys 1,2,3,... (capped to avoid
  // an infinite loop if the section is malformed).
  url_group_.clear();
  for (int i = 1; i <= 256; ++i) {
    std::wstring value = GetIniString(L"url_group", std::to_wstring(i), L"");
    if (value.empty()) {
      break;
    }
    url_group_.push_back(std::move(value));
  }
  open_clipboard_ = GetIniString(L"general", L"open_clipboard", L"");
  clipboard_mode_ =
      GetPrivateProfileIntW(L"general", L"clipboard_mode", 0,
                            GetIniPath().c_str());
  if (clipboard_mode_ < 0 || clipboard_mode_ > 3) {
    clipboard_mode_ = 0;
  }
  std::wstring theme_w = GetIniString(L"general", L"theme", L"auto");
  theme_ = std::string(theme_w.begin(), theme_w.end());
  std::wstring lang_w = GetIniString(L"general", L"language", L"auto");
  language_ = std::string(lang_w.begin(), lang_w.end());
  win32k_ = ::GetPrivateProfileIntW(L"general", L"win32k", 0,
                                    GetIniPath().c_str()) != 0;
  ignore_policies_ = ::GetPrivateProfileIntW(L"general", L"ignore_policies", 0,
                                             GetIniPath().c_str()) != 0;
  suppress_false_upgrade_notification_ =
      ::GetPrivateProfileIntW(L"general",
                              L"suppress_false_upgrade_notification", 0,
                              GetIniPath().c_str()) != 0;
  show_password_ = ::GetPrivateProfileIntW(L"general", L"show_password", 1,
                                           GetIniPath().c_str()) != 0;
  debug_log_ = ::GetPrivateProfileIntW(L"general", L"debug_log", 0,
                                       GetIniPath().c_str()) != 0;
  suppress_cmdline_warning_ =
      ::GetPrivateProfileIntW(L"general", L"suppress_cmdline_warning", 0,
                              GetIniPath().c_str()) != 0;
  open_config_after_update_ =
      ::GetPrivateProfileIntW(L"general", L"open_config_after_update", 0,
                              GetIniPath().c_str()) != 0;
  fix_taskbar_menu_ =
      ::GetPrivateProfileIntW(L"general", L"fix_taskbar_menu", 1,
                              GetIniPath().c_str()) != 0;

  // tabs (ported from chrome_plus tabbookmark)
  keep_last_tab_mode_ = ::GetPrivateProfileIntW(L"tabs", L"keep_last_tab", 1,
                                                GetIniPath().c_str());
  if (keep_last_tab_mode_ < 0 || keep_last_tab_mode_ > 2) {
    keep_last_tab_mode_ = 1;
  }
  double_click_close_ = ::GetPrivateProfileIntW(L"tabs", L"double_click_close",
                                                1, GetIniPath().c_str()) != 0;
  right_click_close_ = ::GetPrivateProfileIntW(L"tabs", L"right_click_close", 0,
                                               GetIniPath().c_str()) != 0;
  wheel_tab_ = ::GetPrivateProfileIntW(L"tabs", L"wheel_tab", 1,
                                       GetIniPath().c_str()) != 0;
  wheel_tab_when_press_rbutton_ =
      ::GetPrivateProfileIntW(L"tabs", L"wheel_tab_when_press_rbutton", 1,
                              GetIniPath().c_str()) != 0;
  hover_tab_ = ::GetPrivateProfileIntW(L"tabs", L"hover_tab", 0,
                                       GetIniPath().c_str()) != 0;
  hover_tab_delay_ = LoadHoverTabDelay();
  bookmark_bar_auto_hide_ =
      ::GetPrivateProfileIntW(L"tabs", L"bookmark_bar_auto_hide", 0,
                              GetIniPath().c_str()) != 0;
  bookmark_bar_auto_hide_delay_ = LoadBookmarkBarAutoHideDelay();
  drag_link_new_tab_ =
      ::GetPrivateProfileIntW(L"tabs", L"drag_link_new_tab", 0,
                              GetIniPath().c_str()) != 0;
  open_url_new_tab_ = LoadOpenUrlNewTabMode();
  bookmark_new_tab_ = LoadBookmarkNewTabMode();
  new_tab_disable_ = ::GetPrivateProfileIntW(L"tabs", L"new_tab_disable", 1,
                                             GetIniPath().c_str()) != 0;
  disable_tab_name_ = GetIniString(L"tabs", L"new_tab_disable_name", L"");
  disable_tab_names_ = StringSplit(disable_tab_name_, L',', L"\"");

  // keymapping
  LoadKeyMappings();

  // update
  update_channel_ = ParseChannel(
      GetIniString(L"update", L"channel", L"stable"));
  // Architecture is auto-detected from the running process (see DetectArch)
  update_arch_ = DetectArch();
  auto_check_ = ::GetPrivateProfileIntW(L"update", L"auto_check", 0,
                                         GetIniPath().c_str()) != 0;
  check_interval_ = ::GetPrivateProfileIntW(L"update", L"check_interval", 24,
                                             GetIniPath().c_str());
  auto_download_ = ::GetPrivateProfileIntW(L"update", L"auto_download", 0,
                                            GetIniPath().c_str()) != 0;
  keep_installer_ = ::GetPrivateProfileIntW(L"update", L"keep_installer", 0,
                                             GetIniPath().c_str()) != 0;
  keep_old_versions_ = ::GetPrivateProfileIntW(L"update", L"keep_old_versions", 0,
                                                GetIniPath().c_str()) != 0;
  std::wstring proxy_w = GetIniString(L"update", L"proxy", L"");
  update_proxy_ = std::string(proxy_w.begin(), proxy_w.end());
  std::wstring proxy_type_w = GetIniString(L"update", L"proxy_type", L"HTTP");
  update_proxy_type_ = std::string(proxy_type_w.begin(), proxy_type_w.end());
  proxy_chrome_download_ =
      ::GetPrivateProfileIntW(L"update", L"proxy_chrome_download", 0,
                              GetIniPath().c_str()) != 0;
  download_source_ = ::GetPrivateProfileIntW(L"update", L"download_source", 1,
                                              GetIniPath().c_str());
  self_update_channel_ =
      ::GetPrivateProfileIntW(L"update", L"self_update_channel", 1,
                              GetIniPath().c_str());
  if (self_update_channel_ != 0 && self_update_channel_ != 2)
    self_update_channel_ = 1;
  graceful_close_ = ::GetPrivateProfileIntW(L"update", L"graceful_close", 1,
                                            GetIniPath().c_str()) != 0;
  graceful_close_timeout_ =
      ::GetPrivateProfileIntW(L"update", L"graceful_close_timeout", 30,
                              GetIniPath().c_str());
  if (graceful_close_timeout_ < 5) graceful_close_timeout_ = 5;
  if (graceful_close_timeout_ > 120) graceful_close_timeout_ = 120;
  restore_session_after_update_ =
      ::GetPrivateProfileIntW(L"update", L"restore_session_after_update", 1,
                              GetIniPath().c_str()) != 0;
  // Auto-detect architecture from the running process
  update_arch_ = DetectArch();

  // resolver_rules (域名映射): read the [resolver_rules] section.
  resolver_enabled_ =
      ::GetPrivateProfileIntW(L"resolver_rules", L"enabled", 0,
                              GetIniPath().c_str()) != 0;
  resolver_refresh_interval_ =
      ::GetPrivateProfileIntW(L"resolver_rules", L"refresh_interval", 0,
                              GetIniPath().c_str());
  resolver_max_total_ =
      ::GetPrivateProfileIntW(L"resolver_rules", L"max_total", 800,
                              GetIniPath().c_str());
  if (resolver_max_total_ <= 0) resolver_max_total_ = 800;
  resolver_subs_.clear();
  for (int i = 1; i <= 256; ++i) {
    std::wstring idx = std::to_wstring(i);
    std::wstring name =
        GetIniString(L"resolver_rules", L"sub_" + idx + L"_name", L"");
    if (name.empty()) continue;  // tolerate gaps left by removals
    ResolverSubscription sub;
    sub.name = std::move(name);
    sub.url = GetIniString(L"resolver_rules", L"sub_" + idx + L"_url", L"");
    sub.enabled = ::GetPrivateProfileIntW(
                      L"resolver_rules", (L"sub_" + idx + L"_enabled").c_str(),
                      0, GetIniPath().c_str()) != 0;
    std::wstring lr = GetIniString(L"resolver_rules",
                                   L"sub_" + idx + L"_last_refresh", L"0");
    sub.last_refresh = wcstoll(lr.c_str(), nullptr, 10);
    sub.rule_count = ::GetPrivateProfileIntW(
        L"resolver_rules", (L"sub_" + idx + L"_rule_count").c_str(), 0,
        GetIniPath().c_str());
    sub.cache = GetIniString(L"resolver_rules", L"sub_" + idx + L"_cache",
                             (L"sub_" + idx).c_str());
    resolver_subs_.push_back(std::move(sub));
  }

  // Sync the global debug-log gate so AddDebugLog() reflects the current ini
  // value (POST /api/config calls ReloadConfig() which re-runs LoadConfig()).
  g_enable_debug_log = debug_log_;

  // Upgrade migration: move legacy data locations into the current
  // ChromeGreenData subdir (idempotent — no-op once migrated).
  MigrateLegacyCgData();
}

// `GetPrivateProfileString` drops a quotation mark from each end of the value,
// also when they belong to two switches, so take the value as it is written.
std::wstring Config::LoadCommandLine() {
  const auto entries = GetIniSection(L"general");
  const auto entry = std::ranges::find_if(entries, [](const auto& candidate) {
    return ::_wcsicmp(candidate.first.c_str(), L"command_line") == 0;
  });
  if (entry == entries.end()) {
    return {};
  }
  std::wstring value = entry->second;
  // One pair around everything can hold several switches, whose values can have
  // quotation marks of their own.
  if (value.size() > 1 && value.front() == L'"' && value.back() == L'"') {
    const size_t second = value.find(L'"', 1);
    if (second == value.size() - 1 || value[second - 1] == L'=') {
      value = value.substr(1, value.size() - 2);
    }
  }
  return value;
}

UpdateArch Config::DetectArch() {
#if defined(_M_ARM64)
  return UpdateArch::kARM64;
#elif defined(_M_X64)
  return UpdateArch::kX64;
#else
  return UpdateArch::kX86;
#endif
}

void Config::EnsureIniExists() {
  const std::wstring& path = GetIniPath();
  // File already present — nothing to do.
  if (::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
    return;
  }

  // Generate the full default INI with explanatory comments (modeled on
  // chrome++.ini). Defaults here MUST match the fallbacks in LoadConfig().
  // Note: ignore_policies, suppress_false_upgrade_notification and
  // show_password default to ON (1) per product decision.
  const wchar_t* kTemplate = LR"(; ChromeGreen 配置文件 (version.dll)，采用 INI 格式
; 以分号 (;) 开始的行是注释，不影响配置
; 开关类设置：0 关闭，1 开启
; 若选项留空或不存在，则使用默认配置；删除本文件会在下次启动时重新生成
; 路径支持 Windows 环境变量，例如 %appdata%
; 特别地，%app% 代表 chrome.exe 所在目录
; 若路径包含空格，请用双引号 ("") 包裹

[general]

; 用户数据目录（留空使用内置默认：%app%\..\Data；none 表示使用浏览器默认路径）
data_dir=%app%\..\Data

; 磁盘缓存目录（留空使用内置默认：%app%\..\Cache）
cache_dir=%app%\..\Cache

; ChromeGreen 自身数据目录（其下固定子目录 ChromeGreenData 存放 favicons、更新状态等，不含 ini 配置）
; 默认同缓存目录；支持 %app%\..\Cache 这样的相对写法，也支持 Windows 绝对路径
cg_data_dir=%app%\..\Cache

; 追加 Chromium 命令行开关，注意空格，不要换行
; 例如：command_line=--disable-features=OutdatedBuildDetector
command_line=

; 随浏览器启动的程序或命令
launch_on_startup=

; 浏览器退出时执行的程序或命令，多个用分号 (;) 分隔
launch_on_exit=

; 老板键：自定义快捷键，按下隐藏所有 Chrome 窗口，再次按下恢复（并随之静音/恢复静音）
; 可用按键：Ctrl、Alt、Shift、Win、F1-F12、0-9、A-Z、方向键等；填写格式示例：Ctrl+Alt+B
boss_key=

; 翻译快捷键：自定义网页翻译的快捷键，格式同老板键
translate_key=

; 打开新窗口的快捷键，格式同老板键；按下后打开一个新的 Chrome 窗口
open_new_window=

; 批量打开一组标签页的快捷键，格式同老板键；按下后按 [url_group] 列表逐个在新标签页打开
open_url_group=

; 从剪切板打开一组标签页的快捷键，格式同老板键
open_clipboard=

; 剪切板内容的处理方式。0 关闭，1 提取链接，2 文本搜索（即使是链接也按搜索处理），3 链接+文本搜索
clipboard_mode=0

; 免验证查看已保存的密码（无需系统登录密码即可显示密码明文）。0 关闭，1 开启
show_password=1

; 调试日志：开启时配置页显示“日志”导航与页面，并在后台记录运行日志。0 关闭（默认），1 开启
debug_log=0

; 屏蔽“不受支持的命令行标记”提示：开启后注入 --test-type（例如域名映射用到 --host-resolver-rules 时免弹警告）。注意副作用：部分安全/警告提示会被静默（含证书错误提示）。0 关闭（默认），1 开启
suppress_cmdline_warning=0

; 更新后自动打开配置页：应用内更新完成并重启 Chrome 时，自动在新标签页打开 ChromeGreen 配置页。0 关闭（默认），1 开启
open_config_after_update=0

; 修复任务栏右键上下文菜单（实验性）：开启后在该安装专属标识下注册本地化的跳转列表任务
;（新窗口/无痕窗口/最近打开的标签页），使任务栏右键菜单正确显示。关闭后，固定到任务栏的便携
; Chrome 右键菜单仅显示“取消固定”。0 关闭，1 开启（默认，实验性功能）
fix_taskbar_menu=1

; 强制启用 win32k 支持（仅当 ChromeGreen 导致 Chrome 启动崩溃时启用）。0 关闭，1 开启
win32k=0

; 阻止从注册表读取 Chrome 企业版策略。0 关闭，1 开启
ignore_policies=1

; 抑制 Chrome 错误的“已过期”升级提示（便携版无更新组件，该提示无法通过重启消除）。0 关闭，1 开启
suppress_false_upgrade_notification=1

; 界面主题：auto / light / dark
theme=auto

; 界面语言：auto / zh-CN / en
language=auto

[keymapping]
; 按键映射：源按键=目标按键 或 源按键=command:命令ID
; 按键同老板键；命令ID 见 chromium chrome_command_ids.h
; 示例：F2=Ctrl+PageUp（F2 切换上一个标签页）
; 示例：Alt+Shift+S=command:40015（打开设置）

[translate]
; 网页翻译：开启后用本地 element.js 替换 Google 翻译脚本，需重启 Chrome 生效
; 0 关闭（回退 Google 原生脚本），1 开启（默认）
enabled=1
; 翻译服务：microsoft=微软免费端点(默认，无需 key) / bilibili=B站 Index Translate(无需 key)
; / mymemory=MyMemory(无需 key) / custom=自定义 HTTP 接口 / ai=OpenAI 兼容大模型接口
provider=microsoft
; 失败自动回退：0 关闭（默认），1 开启。主服务失败或返回空时依次尝试其他免 key 服务
fallback=0
; ai / custom 共用的密钥（microsoft / bilibili / mymemory 留空）
api_key=
; ai 接口地址与模型（OpenAI 兼容 /v1/chat/completions，可填 DeepSeek、Ollama 等）
ai_url=https://api.openai.com/v1/chat/completions
ai_model=gpt-4o-mini
; custom 自定义接口：占位符 {text} {from} {to} 会被 JSON 转义后替换
custom_url=
custom_method=POST
; 每行一个请求头，例如 Content-Type: application/json
custom_headers=Content-Type: application/json
custom_body={"text":"{text}","from":"{from}","to":"{to}"}
; 返回 JSON 中译文的路径，点号分隔，数字为数组下标，例如 0.translations.0.text
custom_result_path=
; URL 也支持 {text} {from} {to} 占位符（自动 URL 编码）。示例：
;   谷歌免费：custom_url=https://translate.googleapis.com/translate_a/single?client=gtx&dt=t&q={text}&sl={from}&tl={to}
;             custom_method=GET   custom_result_path=0.0.0
;   MyMemory：custom_url=https://api.mymemory.translated.net/get?q={text}&langpair={from}|{to}
;             custom_method=GET   custom_result_path=responseData.translatedText
; CORS 代理：默认 0 不走代理。开启后 custom / ai 请求经代理转发，规避目标接口的跨域限制。
; 代理地址支持占位符 {url}（编码后的目标 URL）与 {rawurl}（原始 URL），例如：
;   https://corsproxy.io/?url={url}   /   https://api.allorigins.win/raw?url={url}
; 注意：密钥会随请求经过代理，请仅使用可信代理。
use_cors_proxy=0
cors_proxy_url=https://corsproxy.io/?url={url}
; 日志脱敏：默认 0 只记录长度/语言/状态，不把选中原文或译文写入日志；
; 1 = 排障时记录原文（可能包含敏感文本，请勿长期开启）
log_text=0

[update]
; 更新通道：stable / beta / dev / canary
channel=stable
; 是否自动检查更新。0 关闭，1 开启
auto_check=1
; 自动检查间隔（小时）
check_interval=24
; 发现新版本是否自动下载。0 关闭，1 开启
auto_download=0
; 保留安装包。0 关闭，1 开启
keep_installer=0
; 保留旧版本。0 关闭，1 开启
keep_old_versions=0
; 更新代理地址（留空不使用）
proxy=
; 代理类型：HTTP / SOCKS5 / GH_PROXY（GH_PROXY 通过公共镜像加速 GitHub 访问，既代理自更新下载也代理版本检查，Chrome 下载不走代理）
proxy_type=HTTP
; 下载 Chrome 时也走代理。0 关闭，1 开启（GH_PROXY 类型下此选项无效）
proxy_chrome_download=0
; 下载源：0=edgedl 1=dl.google.com(默认) 2=www.google.com 3=redirector.gvt1.com
download_source=1
; ChromeGreen 自身（version.dll）更新源：0 = GitHub，1 = Gitee（默认），2 = CNB
; Gitee / CNB 通道下 GH_PROXY 代理不生效（这些镜像仅代理 GitHub）
self_update_channel=1
; 更新时先正常关闭 Chrome（向所有浏览器窗口发送关闭请求，等待其自然退出），
; 超时或失败后再强制结束；可避免下次启动弹出“未正常关闭/恢复”提示。0 关闭，1 开启
graceful_close=1
; 等待 Chrome 自然退出的最长时间（秒，5-120）；期间“离开网站”确认框会等待用户操作
graceful_close_timeout=30
; 更新重启后恢复上次浏览的标签页（无视“启动时打开新标签页”设置），
; 通过 --restore-last-session 实现；仅在正常关闭或退出标记已修正时生效。0 关闭，1 开启
restore_session_after_update=1

; 域名映射（仅作用于 Chrome 自身，不影响系统 hosts 文件或其它程序）
; 通过 Chromium --host-resolver-rules 在启动参数注入，需重启 Chrome 生效
[resolver_rules]
; 总开关。0 关闭，1 开启
enabled=0
; 定时刷新间隔（小时），0 = 仅手动刷新
refresh_interval=0
; 规则总数硬上限（命令行长度限制），超出则无法添加/刷新订阅
max_total=800

; 订阅源（编号段，sub_N_name/url/enabled/last_refresh/rule_count/cache）
; 添加订阅后由程序自动写入，无需手填；下方仅为格式示例
;sub_1_name=GitHub Hosts
;sub_1_url=https://raw.githubusercontent.com/example/hosts/master/hosts
;sub_1_enabled=1
;sub_1_last_refresh=0
;sub_1_rule_count=0
;sub_1_cache=sub_1

; 标签页增强（移植自 chrome_plus tabbookmark，在配置页“标签页增强配置”中设置）
[tabs]
; 关闭最后一个标签时的行为：0=关闭浏览器窗口，1=打开一个新标签，2=如果是新标签页则关闭浏览器窗口
keep_last_tab=1
; 双击标签关闭。0 关闭，1 开启
double_click_close=1
; 右键标签关闭（按住 Shift 显示原菜单）。0 关闭，1 开启
right_click_close=0
; 鼠标滚轮在标签栏上切换标签页。0 关闭，1 开启
wheel_tab=1
; 按住右键时滚轮切换标签页。0 关闭，1 开启
wheel_tab_when_press_rbutton=1
; 悬停（停留）在标签上激活它。0 关闭，1 开启
hover_tab=0
; 悬停激活延迟（毫秒，0-5000），仅 hover_tab=1 时生效
hover_tab_delay=400
; 自动隐藏书签栏：鼠标位于搜索框或书签栏上时显示，移开后收起。0 关闭，1 开启
bookmark_bar_auto_hide=0
; 鼠标移开后收起的延迟毫秒数（100-5000）
bookmark_bar_auto_hide_delay=300
; 在页面内容区拖拽链接松开时，在后台新标签打开（原标签页不动）。0 关闭，1 开启
drag_link_new_tab=0
; 地址栏回车在新标签打开网址：0 关闭，1 = Alt+Enter，2 = Shift+Alt+Enter
open_url_new_tab=0
; 书签在新标签打开：0 关闭，1 = 中键+Shift 点击，2 = 中键点击
open_bookmark_new_tab=0
; 对标题包含下列任一名称（逗号分隔）的标签禁用新标签增强（地址栏、书签、拖拽链接）。0 关闭，1 开启
new_tab_disable=1
new_tab_disable_name=

; 批量打开的网址列表（每行一个，配合上方 open_url_group 快捷键使用）
; 此处仅作示例，取消注释并填写后，按下该快捷键会逐个在新标签页打开
[url_group]
;1=https://www.google.com
;2=https://www.bing.com
)";

  // Normalize line endings to CRLF (the source raw string uses LF).
  std::wstring content(kTemplate);
  std::wstring crlf;
  crlf.reserve(content.size() + content.size() / 8);
  for (std::size_t i = 0; i < content.size(); ++i) {
    if (content[i] == L'\n' && (i == 0 || content[i - 1] != L'\r')) {
      crlf += L'\r';
    }
    crlf += content[i];
  }

  // Write UTF-16LE with BOM so the file stays Unicode across machines and is
  // safe for non-ASCII (e.g. Chinese) paths.
  HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    return;
  }
  const BYTE bom[2] = {0xFF, 0xFE};
  DWORD written = 0;
  ::WriteFile(h, bom, 2, &written, nullptr);
  ::WriteFile(h, crlf.data(),
              static_cast<DWORD>(crlf.size() * sizeof(wchar_t)), &written,
              nullptr);
  ::CloseHandle(h);
}

void Config::LoadKeyMappings() {
  // Reset first: LoadConfig() is also called on reload (POST /api/config), so
  // stale entries must be dropped — otherwise an emptied [keymapping] section
  // (which returns chars_read==0) would leave the old mappings lingering in
  // memory and the config page would re-show them after a "clear" save.
  key_mappings_.clear();
  std::vector<wchar_t> buffer(4096);
  const DWORD chars_read = ::GetPrivateProfileSectionW(
      L"keymapping", buffer.data(), static_cast<DWORD>(buffer.size()),
      GetIniPath().c_str());

  if (chars_read == 0) {
    return;
  }

  const wchar_t* current = buffer.data();
  while (*current != L'\0') {
    const std::wstring_view line(current);
    current += line.length() + 1;

    const auto eq_pos = line.find(L'=');
    if (eq_pos == std::wstring_view::npos || eq_pos == 0) {
      continue;
    }

    std::wstring_view key = line.substr(0, eq_pos);
    std::wstring_view value = line.substr(eq_pos + 1);

    while (!key.empty() && (key.back() == L' ' || key.back() == L'\t')) {
      key.remove_suffix(1);
    }
    while (!value.empty() &&
           (value.front() == L' ' || value.front() == L'\t')) {
      value.remove_prefix(1);
    }

    if (!key.empty() && !value.empty()) {
      key_mappings_.emplace_back(std::wstring(key), std::wstring(value));
    }
  }
}

std::optional<std::wstring> Config::LoadDirPath(const std::wstring& dir_type) {
  std::wstring path = CanonicalizePath(GetAppDir() + L"\\..\\" + dir_type);
  std::wstring dir_key = dir_type + L"_dir";
  std::wstring dir_buffer = GetIniString(L"general", dir_key, path);

  if (dir_buffer == L"none") {
    return std::nullopt;
  }

  if (dir_buffer.empty()) {
    dir_buffer = path;
  }

  std::wstring expanded_path = ExpandEnvironmentPath(dir_buffer);
  ReplaceStringInPlace(expanded_path, L"%app%", GetAppDir());
  return GetAbsolutePath(expanded_path);
}

std::optional<std::wstring> Config::LoadCgDataDir() {
  std::wstring dir_buffer =
      GetIniString(L"general", L"cg_data_dir", L"%app%\\..\\Cache");
  if (dir_buffer.empty()) dir_buffer = L"%app%\\..\\Cache";
  std::wstring expanded = ExpandEnvironmentPath(dir_buffer);
  ReplaceStringInPlace(expanded, L"%app%", GetAppDir());
  return GetAbsolutePath(expanded);
}

bool Config::CopyDirRecursive(const std::wstring& src,
                              const std::wstring& dst) {
  CreateDirectoryW(dst.c_str(), nullptr);
  WIN32_FIND_DATAW fd{};
  std::wstring pattern = src + L"\\*";
  HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return false;
  do {
    if (wcscmp(fd.cFileName, L".") == 0 ||
        wcscmp(fd.cFileName, L"..") == 0) {
      continue;
    }
    std::wstring s = src + L"\\" + fd.cFileName;
    std::wstring d = dst + L"\\" + fd.cFileName;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
      CopyDirRecursive(s, d);
    } else {
      CopyFileW(s.c_str(), d.c_str(), FALSE);  // FALSE = overwrite target
      DeleteFileW(s.c_str());                  // delete source after copy
    }
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  RemoveDirectoryW(src.c_str());  // src is now empty — remove it
  return true;
}

void Config::MigrateCgDataOnDirChange(
    const std::optional<std::wstring>& old_root,
    const std::optional<std::wstring>& new_root) {
  if (!old_root || !new_root || *old_root == *new_root) return;
  std::wstring src = *old_root + L"\\ChromeGreenData";
  std::wstring dst = *new_root + L"\\ChromeGreenData";
  // GetFileAttributesW is INVALID_FILE_ATTRIBUTES when missing — avoids an
  // extra shlwapi dependency.
  if (GetFileAttributesW(src.c_str()) == INVALID_FILE_ATTRIBUTES) return;
  CreateDirectoryW((*new_root).c_str(), nullptr);
  CopyDirRecursive(src, dst);  // move whole ChromeGreenData (favicons + state)
}

void Config::MigrateLegacyCgData() {
  if (!cg_data_root_) return;
  const std::wstring& root = *cg_data_root_;
  // 1) Legacy update state: <DLL>\..\Data\chrome_green_update.json
  std::wstring legacy_update =
      GetSelfDllDir() + L"\\..\\Data\\chrome_green_update.json";
  std::wstring new_update = root + L"\\chrome_green_update.json";
  if (GetFileAttributesW(legacy_update.c_str()) != INVALID_FILE_ATTRIBUTES &&
      GetFileAttributesW(new_update.c_str()) == INVALID_FILE_ATTRIBUTES) {
    CreateDirectoryW(root.c_str(), nullptr);
    CopyFileW(legacy_update.c_str(), new_update.c_str(), FALSE);
    DeleteFileW(legacy_update.c_str());
  }
  // 2) Legacy favicons: <APP>\favicons
  std::wstring legacy_fav = GetSelfDllDir() + L"\\favicons";
  std::wstring new_fav = root + L"\\favicons";
  if (GetFileAttributesW(legacy_fav.c_str()) != INVALID_FILE_ATTRIBUTES &&
      GetFileAttributesW(new_fav.c_str()) == INVALID_FILE_ATTRIBUTES) {
    CreateDirectoryW(root.c_str(), nullptr);
    CopyDirRecursive(legacy_fav, new_fav);
  }
  // 3) Legacy boss-key mute flag: <AppDir>\chrome_green_boss_muted
  // (so a stale mute from a pre-upgrade launch still heals on next start).
  std::wstring legacy_mute = GetAppDir() + L"\\chrome_green_boss_muted";
  std::wstring new_mute = root + L"\\chrome_green_boss_muted";
  if (GetFileAttributesW(legacy_mute.c_str()) != INVALID_FILE_ATTRIBUTES &&
      GetFileAttributesW(new_mute.c_str()) == INVALID_FILE_ATTRIBUTES) {
    CreateDirectoryW(root.c_str(), nullptr);
    CopyFileW(legacy_mute.c_str(), new_mute.c_str(), FALSE);
    DeleteFileW(legacy_mute.c_str());
  }
}

int Config::LoadHoverTabDelay() {
  constexpr int kDefaultDelayMs = 400;
  constexpr int kMaxDelayMs = 5000;
  const int delay = ::GetPrivateProfileIntW(
      L"tabs", L"hover_tab_delay", kDefaultDelayMs, GetIniPath().c_str());
  if (delay < 0 || delay > kMaxDelayMs) {
    return kDefaultDelayMs;
  }
  return delay;
}

int Config::LoadBookmarkBarAutoHideDelay() {
  constexpr int kDefaultDelayMs = 300;
  constexpr int kMaxDelayMs = 5000;
  const int delay = ::GetPrivateProfileIntW(
      L"tabs", L"bookmark_bar_auto_hide_delay", kDefaultDelayMs,
      GetIniPath().c_str());
  if (delay < 100 || delay > kMaxDelayMs) {
    return kDefaultDelayMs;
  }
  return delay;
}

int Config::LoadOpenUrlNewTabMode() {
  return ::GetPrivateProfileIntW(L"tabs", L"open_url_new_tab", 0,
                                 GetIniPath().c_str());
}

int Config::LoadBookmarkNewTabMode() {
  return ::GetPrivateProfileIntW(L"tabs", L"open_bookmark_new_tab", 0,
                                 GetIniPath().c_str());
}

const Config& config = Config::Instance();
