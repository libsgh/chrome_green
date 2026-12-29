#ifndef CHROME_GREEN_SRC_ABOUTPAGE_H_
#define CHROME_GREEN_SRC_ABOUTPAGE_H_

// Adds ChromeGreen's version line to chrome://settings/about and hides the
// native update status (Google Update doesn't manage a portable Chrome, so the
// check always fails with 0x80004005). Call it in the browser process before
// Chrome loads its locale pak.
void PatchAboutPage();

#endif  // CHROME_GREEN_SRC_ABOUTPAGE_H_
