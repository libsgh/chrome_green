#include "inputhook.h"

#include <windows.h>

#include <algorithm>
#include <vector>

#include "utils.h"

namespace {

template <typename Handler>
struct HandlerEntry {
  Handler handler;
  int priority;
};

std::vector<HandlerEntry<KeyboardHandler>> keyboard_handlers;
std::vector<HandlerEntry<MouseHandler>> mouse_handlers;

// Whether a press repeats the one before it because the key is held.
// `KF_REPEAT` can miss that: a mapping to the same key with other modifiers
// lets go of the key that the person still holds, and Windows now and then
// forgets a held key. Another window can get the person's release, so a press
// much later than a held key takes to repeat, even while Chrome is busy, is a
// new one.
bool IsRepeat(WPARAM vk, LPARAM lParam) {
  constexpr ULONGLONG kMaxRepeatDelayMs = 3000;
  static WPARAM last_vk = 0;
  static ULONGLONG last_down_ticks = 0;
  const WORD flags = HIWORD(lParam);
  // `SendKey` and `SendMappedKey` send keys without a scan code.
  if (LOBYTE(flags) == 0) {
    return flags & KF_REPEAT;
  }
  const ULONGLONG now = GetTickCount64();
  const bool held = vk == last_vk && now - last_down_ticks < kMaxRepeatDelayMs;
  if (!(flags & KF_UP)) {
    last_vk = vk;
    last_down_ticks = now;
  } else if (vk == last_vk) {
    last_vk = 0;
  }
  return held || (flags & KF_REPEAT);
}

HHOOK keyboard_hook = nullptr;
HHOOK mouse_hook = nullptr;

LRESULT CALLBACK KeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
  if (nCode == HC_ACTION) {
    const LPARAM key =
        IsRepeat(wParam, lParam) ? lParam | (KF_REPEAT << 16) : lParam;
    for (const auto& entry : keyboard_handlers) {
      if (entry.handler(wParam, key)) {
        return 1;
      }
    }
  }
  return CallNextHookEx(keyboard_hook, nCode, wParam, lParam);
}

LRESULT CALLBACK MouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
  if (nCode != HC_ACTION) {
    return CallNextHookEx(mouse_hook, nCode, wParam, lParam);
  }

  if (wParam == WM_NCMOUSEMOVE) {
    return CallNextHookEx(mouse_hook, nCode, wParam, lParam);
  }

  PMOUSEHOOKSTRUCT pmouse = reinterpret_cast<PMOUSEHOOKSTRUCT>(lParam);

  if (pmouse->dwExtraInfo == GetMagicCode()) {
    return CallNextHookEx(mouse_hook, nCode, wParam, lParam);
  }

  for (const auto& entry : mouse_handlers) {
    if (entry.handler(wParam, lParam)) {
      return 1;
    }
  }

  return CallNextHookEx(mouse_hook, nCode, wParam, lParam);
}

}  // namespace

void RegisterKeyboardHandler(KeyboardHandler handler,
                             HandlerPriority priority) {
  keyboard_handlers.emplace_back(std::move(handler), static_cast<int>(priority));
  std::ranges::sort(keyboard_handlers, [](const auto& a, const auto& b) {
    return a.priority < b.priority;
  });
}

void RegisterMouseHandler(MouseHandler handler, HandlerPriority priority) {
  mouse_handlers.emplace_back(std::move(handler), static_cast<int>(priority));
  std::ranges::sort(mouse_handlers, [](const auto& a, const auto& b) {
    return a.priority < b.priority;
  });
}

bool IsKeyPressed(int vk) {
  return vk && (::GetKeyState(vk) & 0x8000) != 0;
}

void InstallInputHooks() {
  // A thread hook in this process must not name a module: with version.dll,
  // Windows starts refusing the hooks with ERROR_MOD_NOT_FOUND after ~30 copies
  // of the DLL have run in one sign-in, killing all gestures and key mapping.
  // https://learn.microsoft.com/en-us/windows/win32/api/winuser/nf-winuser-setwindowshookexw
  keyboard_hook = SetWindowsHookEx(WH_KEYBOARD, KeyboardProc, nullptr,
                                   GetCurrentThreadId());
  mouse_hook =
      SetWindowsHookEx(WH_MOUSE, MouseProc, nullptr, GetCurrentThreadId());
}
