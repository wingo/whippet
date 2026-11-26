#ifndef LOSPACE_EMBEDDER_H
#define LOSPACE_EMBEDDER_H

#include "gc-config.h"
#include "lospace-types.h"

struct gc_heap;

#define DEFINE_METHODS(name, Name, NAME) \
  static inline size_t name##_size(Name *obj) GC_ALWAYS_INLINE; \
  static inline void visit_##name##_fields(Name *obj,\
                                           void (*visit)(struct gc_edge edge, \
                                                         struct gc_heap *heap, \
                                                         void *visit_data), \
                                           struct gc_heap *heap,        \
                                           void *visit_data) GC_ALWAYS_INLINE;
FOR_EACH_HEAP_OBJECT_KIND(DEFINE_METHODS)
#undef DEFINE_METHODS

static inline size_t box_size(Box *obj) { return sizeof(Box); }
static inline size_t vec_size(Vec *vec) {
  return sizeof(*vec) + vec->length * sizeof(Box*);
}
static inline size_t bytes_size(Bytes *bytes) {
  return sizeof(*bytes) + bytes->length;
}
static inline void
visit_box_fields(Box *box,
                 void (*visit)(struct gc_edge edge, struct gc_heap *heap,
                               void *visit_data),
                 struct gc_heap *heap, void *visit_data) {
}
static inline void
visit_vec_fields(Vec *vec,
                 void (*visit)(struct gc_edge edge, struct gc_heap *heap,
                               void *visit_data),
                 struct gc_heap *heap, void *visit_data) {
  for (size_t i = 0; i < vec->length; i++)
    visit(gc_edge(&vec->items[i]), heap, visit_data);
}
static inline void
visit_bytes_fields(Bytes *bytes,
                   void (*visit)(struct gc_edge edge, struct gc_heap *heap,
                                 void *visit_data),
                   struct gc_heap *heap, void *visit_data) {
}

#include "simple-gc-embedder.h"

#endif // LOSPACE_EMBEDDER_H
