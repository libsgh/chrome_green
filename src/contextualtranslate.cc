#include "contextualtranslate.h"

#include <windows.h>
#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "config.h"
#include "httpserver.h"
#include "utils.h"

#pragma comment(lib, "winhttp.lib")

namespace {

// --- Minimal protobuf reader for ClientDiscourseContext -------------------
// message ClientDiscourseContext { repeated Display display = 4; }
// message Display { ... optional Selection selection = 13; }
// message Selection { optional string content = 1;
//                     optional int32 start = 2; optional int32 end = 3; }

bool ReadVarint(const char*& p, const char* end, uint64_t& value) {
  value = 0;
  int shift = 0;
  while (p < end && shift < 64) {
    const uint8_t b = static_cast<uint8_t>(*p++);
    value |= static_cast<uint64_t>(b & 0x7f) << shift;
    if ((b & 0x80) == 0) return true;
    shift += 7;
  }
  return false;
}

struct PbField {
  uint32_t number = 0;
  uint32_t wire = 0;
  uint64_t varint = 0;
  std::string_view bytes;
};

bool ReadField(const char*& p, const char* end, PbField& f) {
  uint64_t tag = 0;
  if (!ReadVarint(p, end, tag) || tag == 0) return false;
  f.number = static_cast<uint32_t>(tag >> 3);
  f.wire = static_cast<uint32_t>(tag & 7);
  if (f.wire == 0) return ReadVarint(p, end, f.varint);
  if (f.wire == 2) {
    uint64_t len = 0;
    if (!ReadVarint(p, end, len) ||
        len > static_cast<uint64_t>(end - p)) {
      return false;
    }
    f.bytes = std::string_view(p, static_cast<size_t>(len));
    p += len;
    return true;
  }
  if (f.wire == 1) {
    if (end - p < 8) return false;
    p += 8;
    return true;
  }
  if (f.wire == 5) {
    if (end - p < 4) return false;
    p += 4;
    return true;
  }
  return false;
}

int HexDigit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string Base64UrlDecode(const std::string& s) {
  static const char kAlpha[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  auto val = [](char c) -> int {
    if (!c) return -1;
    const char* p = std::strchr(kAlpha, c);
    return p ? static_cast<int>(p - kAlpha) : -1;
  };
  std::string out;
  out.reserve(s.size() * 3 / 4);
  uint32_t acc = 0;
  int bits = 0;
  for (char c : s) {
    if (c == '=') break;
    const int v = val(c);
    if (v < 0) return {};
    acc = (acc << 6) | static_cast<uint32_t>(v);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(static_cast<char>((acc >> bits) & 0xff));
    }
  }
  return out;
}

// --- Small JSON helpers ---------------------------------------------------

std::string JsonQuote(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out.push_back(static_cast<char>(c));
        }
    }
  }
  out.push_back('"');
  return out;
}

void AppendUtf8(std::string& out, uint32_t cp) {
  if (cp <= 0x7f) {
    out.push_back(static_cast<char>(cp));
  } else if (cp <= 0x7ff) {
    out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp <= 0xffff) {
    out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  } else if (cp <= 0x10ffff) {
    out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
  }
}

bool ParseJsonString(const std::string& json, size_t& pos, std::string& out) {
  if (pos >= json.size() || json[pos] != '"') return false;
  ++pos;
  out.clear();
  while (pos < json.size()) {
    const char c = json[pos++];
    if (c == '"') return true;
    if (c != '\\') {
      out.push_back(c);
      continue;
    }
    if (pos >= json.size()) return false;
    const char e = json[pos++];
    switch (e) {
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case '/': out.push_back('/'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u': {
        if (pos + 4 > json.size()) return false;
        uint32_t cp = 0;
        for (int i = 0; i < 4; ++i) {
          const int d = HexDigit(json[pos++]);
          if (d < 0) return false;
          cp = (cp << 4) | static_cast<uint32_t>(d);
        }
        if (cp >= 0xd800 && cp <= 0xdbff && pos + 6 <= json.size() &&
            json[pos] == '\\' && json[pos + 1] == 'u') {
          uint32_t low = 0;
          size_t p2 = pos + 2;
          for (int i = 0; i < 4; ++i) {
            const int d = HexDigit(json[p2++]);
            if (d < 0) return false;
            low = (low << 4) | static_cast<uint32_t>(d);
          }
          if (low >= 0xdc00 && low <= 0xdfff) {
            cp = 0x10000 + ((cp - 0xd800) << 10) + (low - 0xdc00);
            pos += 6;
          }
        }
        AppendUtf8(out, cp);
        break;
      }
      default: out.push_back(e); break;
    }
  }
  return false;
}

// Finds the string value of "key" at or after the given position.
bool FindJsonKeyString(const std::string& json, const std::string& key,
                       std::string& out, size_t start = 0) {
  const std::string needle = "\"" + key + "\"";
  size_t pos = json.find(needle, start);
  while (pos != std::string::npos) {
    size_t colon = json.find(':', pos + needle.size());
    if (colon == std::string::npos) return false;
    size_t v = colon + 1;
    while (v < json.size() && (json[v] == ' ' || json[v] == '\t' ||
                               json[v] == '\r' || json[v] == '\n')) {
      ++v;
    }
    if (v < json.size() && json[v] == '"') {
      return ParseJsonString(json, v, out);
    }
    pos = json.find(needle, pos + needle.size());
  }
  return false;
}

size_t SkipJsonWs(const std::string& json, size_t pos) {
  while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' ||
                               json[pos] == '\r' || json[pos] == '\n')) {
    ++pos;
  }
  return pos;
}

// Returns [start, end) of the JSON value beginning at pos.
bool ScanJsonValue(const std::string& json, size_t pos, size_t& end) {
  pos = SkipJsonWs(json, pos);
  if (pos >= json.size()) return false;
  const char c = json[pos];
  if (c == '"') {
    size_t p = pos + 1;
    while (p < json.size()) {
      if (json[p] == '\\') {
        p += 2;
        continue;
      }
      if (json[p] == '"') {
        end = p + 1;
        return true;
      }
      ++p;
    }
    return false;
  }
  if (c == '{' || c == '[') {
    const char close = c == '{' ? '}' : ']';
    int depth = 0;
    bool in_string = false;
    for (size_t p = pos; p < json.size(); ++p) {
      if (in_string) {
        if (json[p] == '\\') {
          ++p;
          continue;
        }
        if (json[p] == '"') in_string = false;
        continue;
      }
      if (json[p] == '"') {
        in_string = true;
      } else if (json[p] == c) {
        ++depth;
      } else if (json[p] == close && --depth == 0) {
        end = p + 1;
        return true;
      }
    }
    return false;
  }
  size_t p = pos;
  while (p < json.size() && json[p] != ',' && json[p] != '}' &&
         json[p] != ']' && json[p] != ' ' && json[p] != '\t' &&
         json[p] != '\r' && json[p] != '\n') {
    ++p;
  }
  end = p;
  return end > pos;
}

bool FindJsonObjectMember(const std::string& json, size_t object_pos,
                          const std::string& key, size_t& value_pos) {
  object_pos = SkipJsonWs(json, object_pos);
  if (object_pos >= json.size() || json[object_pos] != '{') return false;
  size_t p = SkipJsonWs(json, object_pos + 1);
  while (p < json.size() && json[p] != '}') {
    size_t key_end = 0;
    std::string member;
    if (json[p] == '"' && ScanJsonValue(json, p, key_end)) {
      size_t q = p;
      if (!ParseJsonString(json, q, member)) return false;
      p = SkipJsonWs(json, key_end);
      if (p >= json.size() || json[p] != ':') return false;
      p = SkipJsonWs(json, p + 1);
      if (member == key) {
        value_pos = p;
        return true;
      }
    }
    size_t value_end = 0;
    if (!ScanJsonValue(json, p, value_end)) return false;
    p = SkipJsonWs(json, value_end);
    if (p < json.size() && json[p] == ',') p = SkipJsonWs(json, p + 1);
  }
  return false;
}

bool FindJsonArrayItem(const std::string& json, size_t array_pos,
                       size_t index, size_t& value_pos) {
  array_pos = SkipJsonWs(json, array_pos);
  if (array_pos >= json.size() || json[array_pos] != '[') return false;
  size_t p = SkipJsonWs(json, array_pos + 1);
  for (size_t i = 0; p < json.size() && json[p] != ']'; ++i) {
    if (i == index) {
      value_pos = p;
      return true;
    }
    size_t value_end = 0;
    if (!ScanJsonValue(json, p, value_end)) return false;
    p = SkipJsonWs(json, value_end);
    if (p < json.size() && json[p] == ',') p = SkipJsonWs(json, p + 1);
  }
  return false;
}

// Resolves a dot-separated path through objects ("key") and arrays ("0").
bool FindJsonPathString(const std::string& json, const std::string& path,
                        std::string& out) {
  if (path.empty()) return false;
  size_t pos = SkipJsonWs(json, 0);
  size_t from = 0;
  while (from < path.size()) {
    const size_t dot = path.find('.', from);
    const std::string key = path.substr(
        from, dot == std::string::npos ? std::string::npos : dot - from);
    if (key.empty()) return false;
    const bool numeric = std::all_of(key.begin(), key.end(), [](unsigned char c) {
      return std::isdigit(c) != 0;
    });
    size_t next = 0;
    if (numeric) {
      if (key.size() > 9) return false;
      size_t index = 0;
      const auto res =
          std::from_chars(key.data(), key.data() + key.size(), index);
      if (res.ec != std::errc{} || res.ptr != key.data() + key.size()) {
        return false;
      }
      if (!FindJsonArrayItem(json, pos, index, next)) return false;
    } else {
      if (!FindJsonObjectMember(json, pos, key, next)) return false;
    }
    pos = next;
    if (dot == std::string::npos) {
      size_t value_end = 0;
      if (!ScanJsonValue(json, pos, value_end)) return false;
      if (json[pos] == '"') {
        size_t q = pos;
        return ParseJsonString(json, q, out);
      }
      out.assign(json, pos, value_end - pos);
      return true;
    }
    from = dot + 1;
  }
  return false;
}

// --- WinHTTP POST ---------------------------------------------------------

struct UrlParts {
  bool https = false;
  std::wstring host;
  INTERNET_PORT port = INTERNET_DEFAULT_HTTPS_PORT;
  std::wstring path;
};

bool ParseUrl(const std::string& url, UrlParts& out) {
  const std::wstring w = Utf8ToWstring(url);
  size_t pos = 0;
  if (w.rfind(L"https://", 0) == 0) {
    out.https = true;
    pos = 8;
  } else if (w.rfind(L"http://", 0) == 0) {
    out.https = false;
    pos = 7;
  } else {
    return false;
  }
  const size_t slash = w.find(L'/', pos);
  const std::wstring authority =
      slash == std::wstring::npos ? w.substr(pos) : w.substr(pos, slash - pos);
  out.path = slash == std::wstring::npos ? L"/" : w.substr(slash);
  const size_t colon = authority.rfind(L':');
  if (colon != std::wstring::npos) {
    out.host = authority.substr(0, colon);
    const long p = std::wcstol(authority.c_str() + colon + 1, nullptr, 10);
    if (p <= 0 || p > 65535) return false;
    out.port = static_cast<INTERNET_PORT>(p);
  } else {
    out.host = authority;
    out.port = out.https ? INTERNET_DEFAULT_HTTPS_PORT
                         : INTERNET_DEFAULT_HTTP_PORT;
  }
  return !out.host.empty();
}

bool WinHttpJsonRequest(
    const std::string& method, const std::string& url,
    const std::vector<std::pair<std::string, std::string>>& headers,
    const std::string& body, DWORD timeout_ms, std::string& out) {
  UrlParts u;
  if (!ParseUrl(url, u)) return false;

  HINTERNET session = ::WinHttpOpen(L"ChromeGreen Translate",
                                    WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
  if (!session) return false;
  ::WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms,
                       timeout_ms);

  HINTERNET connect = ::WinHttpConnect(session, u.host.c_str(), u.port, 0);
  if (!connect) {
    ::WinHttpCloseHandle(session);
    return false;
  }

  const std::wstring wmethod = Utf8ToWstring(method);
  HINTERNET request = ::WinHttpOpenRequest(
      connect, wmethod.c_str(), u.path.c_str(), nullptr, WINHTTP_NO_REFERER,
      WINHTTP_DEFAULT_ACCEPT_TYPES, u.https ? WINHTTP_FLAG_SECURE : 0);
  if (!request) {
    ::WinHttpCloseHandle(connect);
    ::WinHttpCloseHandle(session);
    return false;
  }

  for (const auto& kv : headers) {
    const std::wstring h = Utf8ToWstring(kv.first + ": " + kv.second);
    ::WinHttpAddRequestHeaders(request, h.c_str(), static_cast<ULONG>(-1),
                               WINHTTP_ADDREQ_FLAG_ADD |
                                   WINHTTP_ADDREQ_FLAG_REPLACE);
  }

  const bool is_get = method == "GET";
  const std::string payload = is_get ? std::string() : body;
  bool ok = ::WinHttpSendRequest(
      request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
      const_cast<char*>(payload.data()),
      static_cast<DWORD>(payload.size()),
      static_cast<DWORD>(payload.size()), 0);
  if (ok) ok = ::WinHttpReceiveResponse(request, nullptr);

  bool success = false;
  if (ok) {
    DWORD status = 0;
    DWORD len = sizeof(status);
    if (::WinHttpQueryHeaders(
            request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            nullptr, &status, &len, WINHTTP_NO_HEADER_INDEX) &&
        status >= 200 && status < 300) {
      out.clear();
      char buf[8192];
      for (;;) {
        DWORD read = 0;
        if (!::WinHttpReadData(request, buf, sizeof(buf), &read) || read == 0) {
          break;
        }
        out.append(buf, read);
        if (out.size() > 4 * 1024 * 1024) break;
      }
      success = !out.empty();
    }
  }

  ::WinHttpCloseHandle(request);
  ::WinHttpCloseHandle(connect);
  ::WinHttpCloseHandle(session);
  return success;
}

std::string NormalizeLang(const std::string& lang) {
  if (lang.empty()) return "";
  std::string s = lang;
  std::transform(s.begin(), s.end(), s.begin(), ::tolower);
  if (s == "zh-cn" || s == "zh" || s == "zh-hans") return "zh-Hans";
  if (s == "zh-tw" || s == "zh-hk" || s == "zh-mo") return "zh-Hant";
  if (s == "en-us" || s == "en-gb") return "en";
  if (s == "pt-br" || s == "pt-pt") return "pt";
  if (s == "nb-no" || s == "nn-no") return "nb";
  return lang;
}

}  // namespace

bool DecodeDiscourseSelection(const std::string& header_value,
                              std::string& selected_text) {
  selected_text.clear();
  const std::string raw = Base64UrlDecode(header_value);
  if (raw.empty()) return false;

  const char* p = raw.data();
  const char* end = p + raw.size();
  PbField f;
  while (ReadField(p, end, f)) {
    if (f.number != 4 || f.wire != 2) continue;  // Display display = 4
    const char* dp = f.bytes.data();
    const char* dend = dp + f.bytes.size();
    PbField df;
    while (ReadField(dp, dend, df)) {
      if (df.number != 13 || df.wire != 2) continue;  // Selection selection = 13
      const char* sp = df.bytes.data();
      const char* send = sp + df.bytes.size();
      PbField sf;
      std::string content;
      uint64_t start = 0;
      uint64_t stop = 0;
      bool have_content = false;
      bool have_start = false;
      bool have_end = false;
      while (ReadField(sp, send, sf)) {
        if (sf.number == 1 && sf.wire == 2) {
          content = std::string(sf.bytes);
          have_content = true;
        } else if (sf.number == 2 && sf.wire == 0) {
          start = sf.varint;
          have_start = true;
        } else if (sf.number == 3 && sf.wire == 0) {
          stop = sf.varint;
          have_end = true;
        }
      }
      if (!have_content) return false;
      if (!have_start) start = 0;
      if (!have_end) stop = content.size();
      if (start > content.size()) start = content.size();
      if (stop > content.size()) stop = content.size();
      if (stop < start) return false;
      selected_text = content.substr(static_cast<size_t>(start),
                                     static_cast<size_t>(stop - start));
      return !selected_text.empty();
    }
  }
  return false;
}

static std::string UrlEncode(const std::string& s) {
  std::string out;
  char buf[8];
  for (unsigned char c : s) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      std::snprintf(buf, sizeof(buf), "%%%02X", c);
      out += buf;
    }
  }
  return out;
}

static std::string ReplaceAll(std::string s, const std::string& from_s,
                       const std::string& to_s) {
  size_t p = 0;
  while ((p = s.find(from_s, p)) != std::string::npos) {
    s.replace(p, from_s.size(), to_s);
    p += to_s.size();
  }
  return s;
}

static std::string TrimWhitespace(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && (s[a] == ' ' || s[a] == '\n' || s[a] == '\r' ||
                          s[a] == '\t')) {
    ++a;
  }
  size_t b = s.size();
  while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\n' ||
                   s[b - 1] == '\r' || s[b - 1] == '\t')) {
    --b;
  }
  return s.substr(a, b - a);
}

static std::string LangDisplayName(const std::string& code) {
  const std::string c = NormalizeLang(code);
  if (c == "zh-Hans") return "Simplified Chinese (zh-CN)";
  if (c == "zh-Hant") return "Traditional Chinese (zh-TW)";
  if (c == "en") return "English";
  if (c == "ja") return "Japanese";
  if (c == "ko") return "Korean";
  if (c == "fr") return "French";
  if (c == "de") return "German";
  if (c == "es") return "Spanish";
  if (c == "ru") return "Russian";
  if (c == "pt") return "Portuguese";
  if (c == "it") return "Italian";
  if (c == "vi") return "Vietnamese";
  if (c == "th") return "Thai";
  if (c == "id") return "Indonesian";
  return code.empty() ? "Simplified Chinese (zh-CN)" : code;
}

static std::string MyMemoryLang(const std::string& code) {
  const std::string c = NormalizeLang(code);
  if (c == "zh-Hans") return "zh-CN";
  if (c == "zh-Hant") return "zh-TW";
  return c.empty() ? "zh-CN" : c;
}

// Calls one translation provider. Returns true only when a non-empty
// translation was parsed; error holds a redacted reason for the fallback log.
static bool CallTranslationProvider(const std::string& provider,
                             const Config::TranslateConfig& cfg,
                             const std::string& text, const std::string& src,
                             const std::string& dst, std::string& translated,
                             std::string& error) {
  translated.clear();
  const std::string api_key = WStringToUtf8(cfg.api_key);
  std::string method = "POST";
  std::string url;
  std::string body;
  std::string result_path;
  std::vector<std::pair<std::string, std::string>> headers = {
      {"Content-Type", "application/json"}};
  DWORD timeout_ms = 30000;

  if (provider == "custom") {
    const std::string tpl = WStringToUtf8(cfg.custom_body);
    const std::string headers_raw = WStringToUtf8(cfg.custom_headers);
    size_t pos = 0;
    while (pos < headers_raw.size()) {
      size_t eol = headers_raw.find('\n', pos);
      if (eol == std::string::npos) eol = headers_raw.size();
      std::string line = headers_raw.substr(pos, eol - pos);
      while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
        line.pop_back();
      }
      const size_t colon = line.find(':');
      if (colon != std::string::npos) {
        std::string name = line.substr(0, colon);
        std::string value = line.substr(colon + 1);
        while (!value.empty() && value.front() == ' ') value.erase(0, 1);
        headers.push_back({name, value});
      }
      pos = eol + 1;
    }
    url = ReplaceAll(
        ReplaceAll(ReplaceAll(WStringToUtf8(cfg.custom_url), "{text}",
                              UrlEncode(text)),
                   "{from}", UrlEncode(src)),
        "{to}", UrlEncode(dst));
    const std::string body_tpl = tpl.empty() ? "{\"text\":\"{text}\"}" : tpl;
    const std::string quoted = JsonQuote(text);
    body = ReplaceAll(
        ReplaceAll(ReplaceAll(body_tpl, "{text}",
                              quoted.substr(1, quoted.size() - 2)),
                   "{from}", src),
        "{to}", dst);
    result_path = WStringToUtf8(cfg.custom_result_path);
    const std::string custom_method = WStringToUtf8(cfg.custom_method);
    if (!custom_method.empty()) method = custom_method;
  } else if (provider == "ai") {
    url = WStringToUtf8(cfg.ai_url);
    if (url.empty()) url = "https://api.openai.com/v1/chat/completions";
    headers.push_back({"Authorization", "Bearer " + api_key});
    const std::string model = WStringToUtf8(cfg.ai_model);
    const std::string instruction =
        "Translate the following text into " + LangDisplayName(dst) +
        ". Output only the translated text.";
    body = "{\"model\":" + JsonQuote(model.empty() ? "gpt-4o-mini" : model) +
           ",\"messages\":[{\"role\":\"system\",\"content\":\"You are a "
           "translator. Preserve formatting. No explanations.\"},"
           "{\"role\":\"user\",\"content\":" +
           JsonQuote(instruction + "\n\n" + text) + "}]}";
    timeout_ms = 60000;
  } else if (provider == "bilibili") {
    url = "https://index-translate.bilibili.com/v1/responses";
    const std::string instruction =
        "Translate the following text into " + LangDisplayName(dst) +
        ". Output only the translated text. Preserve line breaks.";
    body = "{\"model\":\"Index-Translate-35B-A3B\",\"input\":["
           "{\"role\":\"system\",\"content\":" + JsonQuote(instruction) + "},"
           "{\"role\":\"user\",\"content\":" + JsonQuote(text) +
           "}],\"store\":false}";
  } else if (provider == "mymemory") {
    if (text.size() > 500) {
      error = "text_too_long";
      return false;
    }
    method = "GET";
    url = "https://api.mymemory.translated.net/get?q=" + UrlEncode(text) +
          "&langpair=autodetect%7C" + MyMemoryLang(dst);
  } else {
    url = "https://edge.microsoft.com/translate/translatetext?to=" + dst +
          "&isEnterpriseClient=false";
    if (!src.empty() && src != "auto") url += "&from=" + src;
    body = "[" + JsonQuote(text) + "]";
  }

  std::string response;
  if (!WinHttpJsonRequest(method, url, headers, body, timeout_ms, response)) {
    error = "request_failed";
    return false;
  }

  if (provider == "custom") {
    if (result_path.empty()) {
      translated = response;
    } else {
      FindJsonPathString(response, result_path, translated);
    }
  } else if (provider == "ai") {
    if (FindJsonKeyString(response, "content", translated)) {
      translated = TrimWhitespace(translated);
      if (translated.rfind("```", 0) == 0) {
        const size_t nl = translated.find('\n');
        if (nl != std::string::npos) {
          translated = translated.substr(nl + 1);
        }
        if (translated.size() >= 3 &&
            translated.compare(translated.size() - 3, 3, "```") == 0) {
          translated.resize(translated.size() - 3);
        }
        translated = TrimWhitespace(translated);
      }
    }
  } else if (provider == "bilibili") {
    std::string status;
    if (FindJsonKeyString(response, "status", status) &&
        status != "completed") {
      error = "incomplete_response";
      return false;
    }
    FindJsonPathString(response, "output.0.content.0.text", translated);
  } else if (provider == "mymemory") {
    std::string status;
    std::string quota;
    if (!FindJsonKeyString(response, "responseStatus", status) ||
        status != "200") {
      error = "api_status";
      return false;
    }
    if (FindJsonKeyString(response, "quotaFinished", quota) &&
        quota == "true") {
      error = "quota_finished";
      return false;
    }
    FindJsonPathString(response, "responseData.translatedText", translated);
    // MyMemory serves cached translation-memory matches verbatim, sometimes
    // returning the source text unchanged; let the chain try the next provider.
    if (translated == text) {
      translated.clear();
      error = "memory_miss";
      return false;
    }
  } else {
    const size_t pos = response.find("\"translations\"");
    FindJsonKeyString(response, "text", translated,
                      pos == std::string::npos ? 0 : pos);
  }

  if (translated.empty()) error = "empty_response";
  return !translated.empty();
}

std::string TranslateSelectionText(const std::string& text,
                                   const std::string& from,
                                   const std::string& to) {
  if (text.empty()) return "";
  const auto& cfg = config.GetTranslateConfig();
  if (!cfg.enabled) {
    static std::atomic<bool> warned{false};
    if (!warned.exchange(true)) {
      AppendTranslateLog(
          "contextualsearch: translation disabled; restart Chrome to restore "
          "native contextual search");
    }
    return text;
  }

  const std::string src = NormalizeLang(from);
  const std::string dst = NormalizeLang(to.empty() ? "zh-CN" : to);
  const std::string primary = WStringToUtf8(cfg.provider);

  std::vector<std::string> providers = {primary};
  if (cfg.fallback) {
    // Keyless fallback chain: try the other providers in order.
    for (const char* p : {"bilibili", "mymemory", "microsoft"}) {
      if (std::find(providers.begin(), providers.end(), p) ==
          providers.end()) {
        providers.push_back(p);
      }
    }
  }

  std::string translated;
  std::string used;
  std::string failures;
  for (const auto& provider : providers) {
    std::string error;
    std::string out;
    if (CallTranslationProvider(provider, cfg, text, src, dst, out, error) &&
        !out.empty()) {
      translated = out;
      used = provider;
      break;
    }
    if (!failures.empty()) failures += ", ";
    failures += provider + ":" + (error.empty() ? "empty" : error);
  }

  if (cfg.log_text) {
    AppendTranslateLog("contextualsearch: provider=" + used + " from=" + src +
                       " to=" + dst + " text=" + text.substr(0, 80) +
                       " -> " + translated.substr(0, 80) +
                       (failures.empty() ? "" : " tried=" + failures));
  } else {
    AppendTranslateLog(
        "contextualsearch: provider=" + used + " from=" + src + " to=" + dst +
        " text_bytes=" + std::to_string(text.size()) +
        " translated_bytes=" + std::to_string(translated.size()) +
        (failures.empty() ? "" : " tried=" + failures) +
        (translated.empty() ? " (fallback)" : ""));
  }
  return translated.empty() ? text : translated;
}
