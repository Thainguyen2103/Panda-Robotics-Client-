#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace moonReply
{
struct Topic { const char *name, *expression; };
constexpr Topic topics[] = {
    {"music", "reply_music"}, {"info", "reply_info"},
    {"person", "reply_person"}, {"object", "reply_object"},
    {"science", "reply_science"}, {"art", "reply_art"},
    {"culture", "reply_culture"}, {"sport", "reply_sport"},
    {"name", "reply_name"},
#define MOON_ICON(name, ...) {#name, "reply_" #name},
#include "reply_topic_icons.inc"
#undef MOON_ICON
};

inline const char *expressionFor(const char *name)
{
  for (const auto &topic : topics)
    if (!strcmp(name, topic.name))
      return topic.expression;
  return nullptr;
}

inline char displayChar(uint32_t cp)
{
  if (cp >= 32 && cp <= 126) return char(cp);
  if (cp == 0xb0) return char(248); // CP437 degree symbol
  if (cp == 0xb1) return char(241); // ±
  if (cp == 0xb2) return char(253); // ²
  if (cp == 0xd7) return 'x';
  if (cp == 0xf7) return char(246); // ÷
  if (cp == 0x2212) return '-';
  if (cp >= 0x2080 && cp <= 0x2089) return char('0' + cp - 0x2080);
  if ((cp >= 0xc0 && cp <= 0xc3) || (cp >= 0xe0 && cp <= 0xe3) ||
      cp == 0x102 || cp == 0x103 || (cp >= 0x1ea0 && cp <= 0x1eb7)) return 'a';
  if ((cp >= 0xc8 && cp <= 0xca) || (cp >= 0xe8 && cp <= 0xea) ||
      (cp >= 0x1eb8 && cp <= 0x1ec7)) return 'e';
  if (cp == 0x110 || cp == 0x111) return 'd';
  if (cp == 0xcc || cp == 0xcd || cp == 0xec || cp == 0xed || cp == 0x128 || cp == 0x129 ||
      (cp >= 0x1ec8 && cp <= 0x1ecb)) return 'i';
  if ((cp >= 0xd2 && cp <= 0xd5) || (cp >= 0xf2 && cp <= 0xf5) ||
      cp == 0x1a0 || cp == 0x1a1 || (cp >= 0x1ecc && cp <= 0x1ee3)) return 'o';
  if (cp == 0xd9 || cp == 0xda || cp == 0xf9 || cp == 0xfa || cp == 0x168 || cp == 0x169 ||
      cp == 0x1af || cp == 0x1b0 || (cp >= 0x1ee4 && cp <= 0x1ef1)) return 'u';
  if (cp == 0xdd || cp == 0xfd || (cp >= 0x1ef2 && cp <= 0x1ef9)) return 'y';
  if (cp == 0x2013 || cp == 0x2014) return '-';
  if (cp == 0xb7) return '|';
  return ' ';
}

inline void caption(char (&output)[25], const char *utf8)
{
  const auto *cursor = reinterpret_cast<const uint8_t *>(utf8);
  bool space = true;
  size_t used = 0;
  while (*cursor && used < sizeof(output) - 1)
  {
    uint32_t cp = *cursor++;
    const int extra = (cp & 0xe0) == 0xc0 ? 1 : (cp & 0xf0) == 0xe0 ? 2 : (cp & 0xf8) == 0xf0 ? 3 : 0;
    if (extra)
    {
      cp &= (1u << (6 - extra)) - 1;
      for (int i = 0; i < extra && (*cursor & 0xc0) == 0x80; ++i)
        cp = (cp << 6) | (*cursor++ & 0x3f);
    }
    if (cp >= 0x300 && cp <= 0x36f)
      continue;
    const char c = displayChar(cp);
    if (c == ' ' && space)
      continue;
    output[used++] = c >= 'a' && c <= 'z' ? char(c - ('a' - 'A')) : c;
    space = c == ' ';
  }
  if (used && space)
    --used;
  output[used] = '\0';
}
}
