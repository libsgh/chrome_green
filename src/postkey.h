#ifndef CHROME_GREEN_SRC_POSTKEY_H_
#define CHROME_GREEN_SRC_POSTKEY_H_

#include <windows.h>

// Delivers a key to Chrome's focused window from a hook, after the hook chain
// has finished with the current input. `modifiers` uses MOD_* flags.
void PostKey(UINT vk, UINT modifiers);

#endif  // CHROME_GREEN_SRC_POSTKEY_H_
