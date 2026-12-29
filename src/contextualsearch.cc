#include "contextualsearch.h"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <string>
#include <thread>

#include "httpserver.h"
#include "utils.h"

namespace {

// Contextual-search URL template stored in chrome.dll's .rdata and referenced
// by Chrome's prepopulated TemplateURL table. Replacing it in place keeps all
// of Chrome's template expansion (version/context query params) and the
// X-Additional-Discourse-Context request header intact, while sending the
// request to our local HTTP server instead of www.google.com.
constexpr char kTemplate[] =
    "{google:baseURL}_/contextualsearch?{google:contextualSearchVersion}"
    "{google:contextualSearchContextData}";

void ApplyPatch() {
  HMODULE chrome = nullptr;
  for (int i = 0; i < 200; ++i) {
    chrome = ::GetModuleHandleW(L"chrome.dll");
    if (chrome) break;
    ::Sleep(50);
  }
  if (!chrome) {
    AppendTranslateLog("contextualsearch: chrome.dll not found");
    return;
  }

  const char* base = reinterpret_cast<const char*>(chrome);
  const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
    AppendTranslateLog("contextualsearch: invalid PE header");
    return;
  }
  const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
      base + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE) {
    AppendTranslateLog("contextualsearch: invalid NT header");
    return;
  }

  const size_t tpl_len = sizeof(kTemplate) - 1;
  const char* found = nullptr;
  const auto* sec = IMAGE_FIRST_SECTION(nt);
  for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
    if (::strncmp(reinterpret_cast<const char*>(sec->Name), ".rdata", 6) != 0) {
      continue;
    }
    const char* start = base + sec->VirtualAddress;
    const size_t len = sec->Misc.VirtualSize;
    size_t pos = 0;
    while (pos + tpl_len <= len) {
      const void* hit = ::memchr(start + pos, kTemplate[0],
                                 len - pos - tpl_len + 1);
      if (!hit) break;
      const char* p = static_cast<const char*>(hit);
      if (::memcmp(p, kTemplate, tpl_len) == 0) {
        found = p;
        break;
      }
      pos = static_cast<size_t>(p - start) + 1;
    }
    break;
  }
  if (!found) {
    AppendTranslateLog("contextualsearch: URL template not found");
    return;
  }

  const std::string replacement =
      "http://127.0.0.1:" + std::to_string(GetConfigServerPort()) +
      "/?{google:contextualSearchVersion}{google:contextualSearchContextData}";
  if (replacement.size() > tpl_len) {
    AppendTranslateLog("contextualsearch: replacement too long");
    return;
  }

  char* dst = const_cast<char*>(found);
  DWORD old_protect = 0;
  if (!::VirtualProtect(dst, tpl_len, PAGE_READWRITE, &old_protect)) {
    AppendTranslateLog("contextualsearch: VirtualProtect failed");
    return;
  }
  ::memcpy(dst, replacement.data(), replacement.size());
  ::memset(dst + replacement.size(), 0, tpl_len - replacement.size());
  DWORD dummy = 0;
  ::VirtualProtect(dst, tpl_len, old_protect, &dummy);

  AppendTranslateLog("contextualsearch: template patched -> " + replacement);
}

}  // namespace

void PatchContextualSearchTemplate() {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  std::thread(ApplyPatch).detach();
}
