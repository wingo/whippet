#ifndef MMC_ATTRS_H
#define MMC_ATTRS_H

#include "gc-config.h"
#include "gc-assert.h"
#include "gc-attrs.h"

static inline enum gc_inline_allocator_kind gc_inline_allocator_kind(enum gc_allocation_kind kind) {
  switch (kind) {
  case GC_ALLOCATION_UNTAGGED_CONSERVATIVE:
    if (!GC_CONSERVATIVE_TRACE)
      return GC_INLINE_ALLOCATOR_NONE;
    // Fall through.
  case GC_ALLOCATION_TAGGED:
  case GC_ALLOCATION_TAGGED_POINTERLESS:
  case GC_ALLOCATION_UNTAGGED_POINTERLESS:
    return GC_INLINE_ALLOCATOR_BUMP_POINTER;
  default:
    GC_CRASH();
  }
}
static inline size_t gc_allocator_small_granule_size(void) {
  return 16;
}
static inline size_t gc_allocator_large_threshold(void) {
  return 8192;
}

static inline size_t gc_allocator_allocation_pointer_offset(void) {
  return sizeof(uintptr_t) * 0;
}
static inline size_t gc_allocator_allocation_limit_offset(void) {
  return sizeof(uintptr_t) * 1;
}

static inline size_t gc_allocator_freelist_offset(size_t size,
                                                  enum gc_allocation_kind kind) {
  GC_CRASH();
}

static inline size_t gc_allocator_alloc_table_alignment(void) {
  return 4 * 1024 * 1024;
}
static inline uint8_t gc_allocator_alloc_table_begin_pattern(enum gc_allocation_kind kind) {
  uint8_t young = 1;
  uint8_t trace_precisely = 0;
  uint8_t trace_none = 8;
  uint8_t trace_conservatively = 16;
  uint8_t pinned = 16;
  switch (kind) {
  case GC_ALLOCATION_TAGGED:
    return young | trace_precisely;
  case GC_ALLOCATION_UNTAGGED_CONSERVATIVE:
    return young | trace_conservatively;
  case GC_ALLOCATION_TAGGED_POINTERLESS:
    return young | trace_none;
  case GC_ALLOCATION_UNTAGGED_POINTERLESS:
    return young | trace_none | pinned;
  default:
    GC_CRASH();
  }
}
static inline uint8_t gc_allocator_alloc_table_end_pattern(void) {
  return 32;
}

static inline int gc_contiguous_small_object_reservation(void) {
  return sizeof(void*) > 4;
}

static inline enum gc_old_generation_check_kind gc_old_generation_check_kind(size_t obj_size) {
  if (GC_GENERATIONAL) {
    if (obj_size <= gc_allocator_large_threshold())
      return GC_OLD_GENERATION_CHECK_SMALL_OBJECT_ALLOC_TABLE;
    return GC_OLD_GENERATION_CHECK_SLOW;
  }
  return GC_OLD_GENERATION_CHECK_NONE;
}
static inline uint8_t
gc_old_generation_check_small_object_alloc_table_tag_mask(void) {
  return 7;
}
static inline uint8_t
gc_old_generation_check_small_object_alloc_table_young_tag(void) {
  return 1;
}

static inline enum gc_write_barrier_kind gc_write_barrier_kind(size_t obj_size) {
  if (GC_GENERATIONAL) {
    if (obj_size <= gc_allocator_large_threshold())
      return GC_WRITE_BARRIER_FIELD;
    return GC_WRITE_BARRIER_SLOW;
  }
  return GC_WRITE_BARRIER_NONE;
}
static inline size_t gc_write_barrier_field_table_alignment(void) {
  GC_ASSERT(GC_GENERATIONAL);
  return gc_allocator_alloc_table_alignment();
}
static inline ptrdiff_t gc_write_barrier_field_table_offset(void) {
  GC_ASSERT(GC_GENERATIONAL);
  return 0;
}
static inline size_t gc_write_barrier_field_fields_per_byte(void) {
  GC_ASSERT(GC_GENERATIONAL);
  return 2;
}
static inline uint8_t gc_write_barrier_field_first_bit_pattern(void) {
  GC_ASSERT(GC_GENERATIONAL);
  return 64; // NOFL_METADATA_BYTE_LOGGED_0
}

static inline enum gc_safepoint_mechanism gc_safepoint_mechanism(void) {
  return GC_SAFEPOINT_MECHANISM_COOPERATIVE;
}

static inline enum gc_cooperative_safepoint_kind gc_cooperative_safepoint_kind(void) {
  return GC_COOPERATIVE_SAFEPOINT_HEAP_FLAG;
}

static inline int gc_can_pin_objects(void) {
  return 1;
}

static inline int gc_can_move_objects(void) {
  return GC_CONSERVATIVE_TRACE ? 0 : 1;
}

#endif // MMC_ATTRS_H
