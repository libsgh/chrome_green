#include "aboutpage.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "detours.h"

#include "httpserver.h"
#include "localepak.h"
#include "update.h"
#include "utils.h"
#include "version.h"

namespace {
auto RawCreateFileMappingW = CreateFileMappingW;
auto RawGetFileSizeEx = GetFileSizeEx;

#if defined(_M_ARM64)
#define BUILD_ARCH " (ARM64)"
#elif defined(_M_X64)
#define BUILD_ARCH " (64-bit)"
#else
#define BUILD_ARCH " (32-bit)"
#endif

// Inlined (CSP forbids img-src / data:), at its native 32x32 favicon.svg size.
constexpr const char* kLogoSvg =
    R"(<svg class="cg-logo" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 32 32" width="32" height="32" aria-hidden="true">)"
    R"(<rect width="32" height="32" rx="6" fill="#2563eb"/>)"
    R"(<circle cx="16" cy="16" r="10" fill="none" stroke="white" stroke-width="3"/>)"
    R"(<circle cx="16" cy="16" r="5" fill="none" stroke="white" stroke-width="2.5"/>)"
    R"(<circle cx="16" cy="16" r="2" fill="white"/>)"
    R"(</svg>)";

constexpr const char* kExternalLinkSvg =
    R"(<svg class="cg-ext" xmlns="http://www.w3.org/2000/svg" viewBox="0 0 24 24" width="18" height="18" aria-hidden="true">)"
    R"(<path fill="currentColor" d="M19 19H5V5h7V3H5a2 2 0 0 0-2 2v14a2 2 0 0 0 2 2h14a2 2 0 0 0 2-2v-7h-2v7zM14 3v2h3.59l-9.83 9.83 1.41 1.41L19 6.41V10h2V3h-7z"/>)"
    R"(</svg>)";

std::string EscapeHtml(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    switch (c) {
      case '&': out += "&amp;"; break;
      case '<': out += "&lt;"; break;
      case '>': out += "&gt;"; break;
      case '"': out += "&quot;"; break;
      default: out.push_back(c); break;
    }
  }
  return out;
}

// Chrome injects the license text from its locale pak into the about page as
// raw HTML (`$i18nRaw{aboutProductLicense}`), so a <style> there reaches the
// whole `<settings-about-page>` shadow tree without touching resources.pak.
//
// Physical limit of this injection point: the HTML is parsed as a Lit
// `unsafeHTML` fragment inside the license `.secondary`, so it cannot become a
// sibling `<settings-section>`; extra closing tags are dropped. To still get
// an independent card, `.cg-about-card` is absolutely positioned with the
// copyright `<settings-section>` as its containing block. Per CSS overflow
// rules, an ancestor's `overflow:hidden` (here settings-section's `#card`)
// does not clip an abspos descendant whose containing block lies outside it,
// so the card escapes the copyright card and the license text keeps its exact
// native layout (the <style> and the abspos card take no space in the flow).
//
// The section's `margin-top` reserves the gap that the floating card occupies.
// A `.cg-slot` absolutely positioned over that whole gap (from the native
// version card's bottom back down to the copyright card's top) then centers
// `.cg-about-card` with flex `align-items:center`, so the top and bottom gaps
// stay equal even if the card's height changes. That matters because an
// abspos card anchored by `bottom` keeps its bottom edge fixed and grows
// upward, which is exactly what made the top gap smaller than the bottom one.
// `top` is the negative of `margin-top` (the containing block's top sits one
// margin below the previous card), and the slot height is that margin plus the
// ~45px offset from the copyright host to its visible #card. These are the only
// version-sensitive numbers, calibrated against the 162 settings-refresh-2026
// about page.
std::string BuildAboutPageHtml() {
  const std::string config_url =
      "http://127.0.0.1:" + std::to_string(GetConfigServerPort());
  auto state = GetUpdateStateSnapshot();
  // A compact "NEW" tag replaces the verbose update-status text, so the
  // version row stays identical in shape to Chrome's own. Only the states that
  // actually mean "a newer Chrome is available" show it; checking / error do
  // not. kIdle falls back to a semver comparison to avoid stale cached
  // versions being reported as updates.
  const bool has_update =
      state.state == UpdateState::kAvailable ||
      state.state == UpdateState::kDownloading ||
      state.state == UpdateState::kReady ||
      state.state == UpdateState::kApplying ||
      state.state == UpdateState::kPendingApply ||
      (state.state == UpdateState::kIdle &&
       !state.latest_version.empty() &&
       CompareSemver(state.latest_version, state.current_version) > 0);
  const std::string new_tag =
      has_update ? "<span class=\"cg-new\">NEW</span>" : "";

  std::string html;
  html += "<style>";
  html += "#updateStatusMessage,.icon-container{display:none!important}";
  html += ".cr-row:has(>.icon-container){min-height:var(--cr-section-min-height)}";
  html += "settings-section:has(.cg-about-card){position:relative!important;"
          "margin-top:123px!important}";
  html += ".cg-slot{position:absolute;top:-123px;left:0;right:0;height:168px;"
          "display:flex!important;align-items:center;pointer-events:none}";
  html += ".cg-about-card{width:100%!important;pointer-events:auto;"
          "box-sizing:border-box;overflow:hidden;"
          "background-color:var(--cr-card-background-color);"
          "border-radius:var(--cr-card-border-radius,8px);"
          "box-shadow:var(--cr-card-shadow,none)}";
  html += ".cg-about-card .cg-logo{flex:none;height:32px;width:32px;"
          "margin-inline-end:24px}";
  html += ".cg-about-card .cg-row-link{text-decoration:none;"
          "color:var(--cr-primary-text-color)}";
  html += ".cg-about-card .cg-version{flex:1}";
  html += ".cg-about-card .cg-new{display:inline-flex;align-items:center;"
          "height:18px;padding:0 7px;margin-inline-start:10px;"
          "border-radius:9px;background-color:#2563eb;color:#fff;"
          "font-size:11px;font-weight:600;letter-spacing:.5px;"
          "vertical-align:middle}";
  html += ".cg-about-card .cg-ext{flex:none;width:18px;height:18px;"
          "color:var(--cr-secondary-text-color);margin-inline-start:16px}";
  html += "</style>";

  // Two native `.cr-row` items, mirroring Chrome's own version section.
  // `.cg-slot` owns the absolute positioning; the card is a normal flex item
  // centered in it so its top/bottom gaps are always equal.
  html += "<div class=\"cg-slot\"><div class=\"cg-about-card\">";
  html += "<div class=\"cr-row two-line first\">";
  html += kLogoSvg;
  html += "<div class=\"product-title\">ChromeGreen" + new_tag + "</div></div>";
  html +=
      "<a class=\"cr-row two-line cg-row-link\" target=\"_blank\" href=\"" +
      config_url + "\" aria-label=\"Open ChromeGreen Config\">";
  html += "<span class=\"cg-version secondary settings-supporting-text\">";
  html += EscapeHtml(std::string("Version " RELEASE_VER_STR BUILD_ARCH));
  html += "</span>";
  html += kExternalLinkSvg;
  html += "</a></div></div>";
  return html;
}

// The browser process reads the license text from its locale pak and puts it in
// the page's template as raw HTML, so a style there reaches the whole page. The
// rest of the page comes from resources.pak, which the page's own process reads:
// changing that takes this DLL in every renderer.
struct PendingPak {
  uint8_t* view = nullptr;
  int64_t original_size = 0;
  std::vector<uint8_t> patched;
};
PendingPak pending_pak;
// Set last, since any thread can ask for a file's size.
std::atomic<HANDLE> pending_file = nullptr;
std::atomic<bool> is_done = false;

bool IsLocalePak(HANDLE file) {
  if (!file || file == INVALID_HANDLE_VALUE) {
    return false;
  }
  alignas(FILE_NAME_INFO)
      BYTE buffer[sizeof(FILE_NAME_INFO) + MAX_PATH * 2 * sizeof(wchar_t)];
  auto* info = reinterpret_cast<FILE_NAME_INFO*>(buffer);
  if (!GetFileInformationByHandleEx(file, FileNameInfo, info, sizeof(buffer))) {
    return false;
  }
  const std::wstring_view name(info->FileName,
                               info->FileNameLength / sizeof(wchar_t));
  return name.contains(L"\\Locales\\") && name.ends_with(L".pak");
}

// Returns the mapping Chrome gets for the locale pak in `original`, or nothing
// when that stays as it is.
HANDLE MapWithRoom(HANDLE file, HANDLE original) {
  LARGE_INTEGER size{};
  if (!RawGetFileSizeEx(file, &size)) {
    return nullptr;
  }
  const void* pak = MapViewOfFile(original, FILE_MAP_READ, 0, 0, 0);
  if (!pak) {
    return nullptr;
  }
  const std::span<const uint8_t> bytes(static_cast<const uint8_t*>(pak),
                                       static_cast<size_t>(size.QuadPart));
  std::vector<uint8_t> patched = AddToLicenseText(bytes, BuildAboutPageHtml());
  HANDLE mapping = nullptr;
  uint8_t* view = nullptr;
  if (!patched.empty()) {
    mapping =
        RawCreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                              static_cast<DWORD>(patched.size()), nullptr);
  }
  if (mapping) {
    view =
        static_cast<uint8_t*>(MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, 0));
  }
  if (view) {
    std::memcpy(view, bytes.data(), bytes.size());
  } else if (mapping) {
    CloseHandle(mapping);
    mapping = nullptr;
  }
  UnmapViewOfFile(pak);
  if (mapping) {
    pending_pak = {view, size.QuadPart, std::move(patched)};
    pending_file = file;
  }
  return mapping;
}

HANDLE WINAPI MyCreateFileMappingW(HANDLE file,
                                   LPSECURITY_ATTRIBUTES attributes,
                                   DWORD protect,
                                   DWORD size_high,
                                   DWORD size_low,
                                   LPCWSTR name) {
  const HANDLE original = RawCreateFileMappingW(file, attributes, protect,
                                                size_high, size_low, name);
  if (is_done || !original || !IsLocalePak(file)) {
    return original;
  }
  const HANDLE mapping = MapWithRoom(file, original);
  if (!mapping) {
    // Also an empty pak: a language with grammatical genders has three.
    DebugLog(L"About page: no license text in this locale pak");
    return original;
  }
  is_done = true;
  CloseHandle(original);
  return mapping;
}

BOOL WINAPI MyGetFileSizeEx(HANDLE file, PLARGE_INTEGER size) {
  if (!RawGetFileSizeEx(file, size)) {
    return FALSE;
  }
  if (file && file == pending_file &&
      size->QuadPart == pending_pak.original_size) {
    pending_file = nullptr;
    const PendingPak pak = std::exchange(pending_pak, {});
    std::memcpy(pak.view, pak.patched.data(), pak.patched.size());
    UnmapViewOfFile(pak.view);
    size->QuadPart = static_cast<LONGLONG>(pak.patched.size());
    DebugLog(L"About page: injected style block into the license text");
  }
  return TRUE;
}

}  // namespace

void PatchAboutPage() {
  DetourTransactionBegin();
  DetourUpdateThread(GetCurrentThread());
  DetourAttach(reinterpret_cast<LPVOID*>(&RawCreateFileMappingW),
               reinterpret_cast<void*>(MyCreateFileMappingW));
  DetourAttach(reinterpret_cast<LPVOID*>(&RawGetFileSizeEx),
               reinterpret_cast<void*>(MyGetFileSizeEx));
  auto status = DetourTransactionCommit();
  if (status != NO_ERROR) {
    DebugLog(L"PatchAboutPage hook failed: {}", status);
  }
}
