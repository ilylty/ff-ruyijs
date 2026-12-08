#ifndef RUYIJS_STRING_DUMP_H
#define RUYIJS_STRING_DUMP_H
// Engine-level dump of large strings produced by native builtins.
// No JS API, no property walking: no-GC linear read only.
#include "js/Value.h"
#include "js/String.h"
#include "vm/StringType.h"
#include <cstdio>
#include <cstdlib>

namespace ruyijs {
namespace string_dump {

inline FILE* Handle() {
  static FILE* file = []() -> FILE* {
    const char* path = std::getenv("RUYIJS_STRING_DUMP");
    return path && *path ? std::fopen(path, "ab") : nullptr;
  }();
  return file;
}

inline void DumpString(const char* label, JSContext* cx, JSString* text) {
  FILE* file = Handle();
  if (!file || !text) return;
  const size_t len = text->length();
  if (len < 500) return;
  JSLinearString& linear = text->asLinear();
  JS::AutoCheckCannotGC nogc;
  std::fprintf(file, "{\"label\":\"%s\",\"len\":%zu,\"body\":\"",
               label ? label : "", len);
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
  (void)cx;
}

}  // namespace string_dump
}  // namespace ruyijs

#endif
