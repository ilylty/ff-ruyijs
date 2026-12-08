#ifndef RUYIJS_MESSAGE_TRACE_H
#define RUYIJS_MESSAGE_TRACE_H
// Engine-level observability for MessagePort deliveries. Records the raw
// JS::Value passed to DeliverRemote before JS can consume it. No JS API, no
// property walking, no GC-allocating encode: strings are read through a no-GC
// linear view and reported as {len, head}.
#include "js/Value.h"
#include "js/String.h"
#include "vm/StringType.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace ruyijs {
namespace message_trace {

inline FILE* Handle() {
  static FILE* file = []() -> FILE* {
    const char* path = std::getenv("RUYIJS_MESSAGE_TRACE");
    return path && *path ? std::fopen(path, "ab") : nullptr;
  }();
  return file;
}

inline void Trace(JSContext* cx, const char* source, uint32_t id,
                  JS::HandleValue value) {
  FILE* file = Handle();
  if (!file) return;
  if (!value.isString()) return;
  JSString* text = value.toString();
  if (!text) return;
  const size_t len = text->length();
  if (len < 100) return;
  JSLinearString& linear = text->asLinear();
  char head[81];
  const size_t hn = len < 80 ? len : 80;
  JS::AutoCheckCannotGC nogc;
  if (linear.hasLatin1Chars()) {
    const JS::Latin1Char* chars = linear.latin1Chars(nogc);
    for (size_t k = 0; k < hn; ++k) {
      unsigned char ch = static_cast<unsigned char>(chars[k]);
      head[k] = (ch >= 0x20 && ch < 0x7f) ? char(ch) : '?';
    }
  } else {
    const char16_t* chars = linear.twoByteChars(nogc);
    for (size_t k = 0; k < hn; ++k) {
      char16_t ch = chars[k];
      head[k] = (ch >= 0x20 && ch < 0x7f) ? char(ch) : '?';
    }
  }
  head[hn] = '\0';
  (void)cx;
  std::fprintf(file, "{\"source\":\"%s\",\"port\":%u,\"len\":%zu,\"h\":\"",
               source ? source : "", id, len);
  for (const char* p = head; *p; ++p) {
    if (*p == '"' || *p == '\\') std::fputc('\\', file);
    std::fputc(*p, file);
  }
  std::fprintf(file, "\"}\n");
  std::fflush(file);

  // Full body for long messages, written to the same handle so it only needs
  // one env var. Keeps the raw S root available for offline alignment.
  if (len >= 1000) {
    std::fprintf(file, "{\"source\":\"%s\",\"port\":%u,\"len\":%zu,\"full\":\"",
                 source ? source : "", id, len);
    for (size_t k = 0; k < len; ++k) {
      char ch;
      if (linear.hasLatin1Chars()) {
        ch = char(static_cast<unsigned char>(linear.latin1Chars(nogc)[k]));
      } else {
        char16_t w = linear.twoByteChars(nogc)[k];
        ch = (w < 0x80) ? char(w) : '?';
      }
      if (ch == '"' || ch == '\\') std::fputc('\\', file);
      std::fputc(ch, file);
    }
    std::fprintf(file, "\"}\n");
    std::fflush(file);
  }
}

}  // namespace message_trace
}  // namespace ruyijs

#endif
