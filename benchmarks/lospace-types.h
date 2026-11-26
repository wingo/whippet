#ifndef LOSPACE_TYPES_H
#define LOSPACE_TYPES_H

#include <stddef.h>
#include <stdint.h>

#define FOR_EACH_HEAP_OBJECT_KIND(M) \
  M(box, Box, BOX) \
  M(vec, Vec, VEC) \
  M(bytes, Bytes, BYTES)

#include "heap-objects.h"
#include "simple-tagging-scheme.h"

struct Box {
  struct gc_header header;
  long value;
};

struct Vec {
  struct gc_header header;
  size_t length;
  Box *items[0];
};

struct Bytes {
  struct gc_header header;
  size_t length;
  uint8_t data[0];
};

#endif // LOSPACE_TYPES_H
