#ifndef CONTEXTUALTRANSLATE_H_
#define CONTEXTUALTRANSLATE_H_

#include <string>

// Decodes Chrome's X-Additional-Discourse-Context header (base64url-encoded
// ClientDiscourseContext protobuf) and returns the selected text slice.
// Returns false when the header is malformed or carries no selection.
bool DecodeDiscourseSelection(const std::string& header_value,
                              std::string& selected_text);

// Translates a short selection using the configured [translate] provider.
// Returns the original text if translation is disabled or fails.
std::string TranslateSelectionText(const std::string& text,
                                   const std::string& from,
                                   const std::string& to);

#endif  // CONTEXTUALTRANSLATE_H_
