#ifndef CHROME_GREEN_SRC_CONTEXTUALSEARCH_H_
#define CHROME_GREEN_SRC_CONTEXTUALSEARCH_H_

// Redirect Chrome's contextual-search (selection right-click translate) URL
// template to the local config server so selection translation can be served
// by the configured provider. Runs asynchronously once chrome.dll is loaded.
void PatchContextualSearchTemplate();

#endif  // CHROME_GREEN_SRC_CONTEXTUALSEARCH_H_
