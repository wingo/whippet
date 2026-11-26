#ifndef LARGE_OBJECT_SPACE_H
#define LARGE_OBJECT_SPACE_H

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gc-align.h"
#include "gc-assert.h"
#include "gc-atomics.h"
#include "gc-ref.h"
#include "gc-conservative-ref.h"
#include "gc-platform.h"
#include "gc-trace.h"
#include "address-map.h"
#include "address-set.h"
#include "background-thread.h"
#include "freelist.h"

// A mark-sweep space with generational support.
//
// Each object is a run of pages.  On 64-bit systems, runs come from a
// reservation: from a free run if one is big enough, otherwise from the
// break, which then rises.  On 32-bit systems, runs come from separate
// mappings, though adjacent free runs may merge.  A page table holds a
// byte per page of an object, and zero for other pages:
//
//   START  the first page: trace kind and mark
//   SIZE   pages 1 to d: the object's page count, 6 bits per page, least
//          significant first; absent if the object has one page
//   CONT   later pages: k, where the first page is at least 2^k pages
//          back and less than 2^(k+1)

struct gc_heap;

enum large_object_state {
  LARGE_OBJECT_NURSERY = 0,
  LARGE_OBJECT_MARKED_BIT = 1,
  LARGE_OBJECT_MARK_TOGGLE_BIT = 2,
  LARGE_OBJECT_MARK_0 = LARGE_OBJECT_MARKED_BIT,
  LARGE_OBJECT_MARK_1 = LARGE_OBJECT_MARKED_BIT | LARGE_OBJECT_MARK_TOGGLE_BIT
};

#define LARGE_OBJECT_TAG_MASK 0xc0
#define LARGE_OBJECT_TAG_START 0x40
#define LARGE_OBJECT_TAG_SIZE 0x80
#define LARGE_OBJECT_TAG_CONT 0xc0
#define LARGE_OBJECT_PAYLOAD_MASK 0x3f
#define LARGE_OBJECT_PAYLOAD_BITS 6
#define LARGE_OBJECT_MARK_MASK 0x03
#define LARGE_OBJECT_TRACE_SHIFT 2
#define LARGE_OBJECT_TRACE_MASK 0x0c

#define LARGE_OBJECT_NO_PAGE ((size_t) -1)

// Reserve this much address space on 64-bit systems if we can.
#define LARGE_OBJECT_RESERVATION_SIZE (((uint64_t) 256) << 30)

struct large_object_hole {
  size_t page;
  size_t npages;
  uint8_t age;
  uint8_t released;
  struct large_object_hole **prev;
  struct large_object_hole *next;
};

// Size classes count pages, which are at least 4096 bytes.
DEFINE_FREELIST(large_object_freelist, sizeof(uintptr_t) * 8 - 12, 2,
                struct large_object_hole*);

struct large_object_vector {
  size_t *pages;
  size_t size;
  size_t capacity;
};

struct large_object_space {
  // Lock for the break, the holes, and the object lists.
  pthread_mutex_t lock;
  // Lock for remembered_edges; a leaf.
  pthread_mutex_t remembered_edges_lock;

  // The mark of a marked object; always nonzero, and alternating
  // between two values at every major GC.
  uint8_t marked;

  uintptr_t base;
  uint8_t *table;
  // Pages below the break are in the space; on 32-bit systems, that is
  // every page.  Only stops the world and the embedder's publication of
  // objects order the break and table writes with lookups.
  size_t brk;
  size_t limit;
  struct gc_reservation reservation;
  struct gc_reservation table_reservation;
  size_t table_committed;

  // Free runs, by first and last page, and by size: those still
  // committed in quarantine, and those whose memory has been discarded.
  // Collected objects spend a second or two in quarantine before their
  // memory is discarded, to avoid mucking about too much with the TLB
  // and so on.
  struct address_map holes;
  struct large_object_freelist quarantine;
  struct large_object_freelist released;

  // First pages of objects that survived a collection, and of objects
  // allocated since the last one.
  struct large_object_vector old_objects;
  struct large_object_vector nursery;

  // Set of edges from lospace that may reference young objects,
  // possibly in other spaces.
  struct address_set remembered_edges;

  size_t page_size;
  size_t page_size_log2;
  size_t object_pages;
  size_t live_pages_at_last_collection;
  int synchronous_release;
};

static inline int
large_object_space_is_contiguous(void) {
  return sizeof(uintptr_t) > 4;
}

static size_t
large_object_space_npages(struct large_object_space *space, size_t bytes) {
  return (bytes + space->page_size - 1) >> space->page_size_log2;
}

static size_t
large_object_space_size_at_last_collection(struct large_object_space *space) {
  return space->live_pages_at_last_collection << space->page_size_log2;
}

static inline size_t
large_object_space_page(struct large_object_space *space, uintptr_t addr) {
  return (addr - space->base) >> space->page_size_log2;
}

static inline uintptr_t
large_object_space_page_address(struct large_object_space *space,
                                size_t page) {
  return space->base + (page << space->page_size_log2);
}

static inline uint8_t
large_object_space_entry(struct large_object_space *space, size_t page) {
  return gc_atomic_load_relaxed(&space->table[page]);
}

static inline int
large_object_entry_has_tag(uint8_t entry, uint8_t tag) {
  return (entry & LARGE_OBJECT_TAG_MASK) == tag;
}

static inline size_t
large_object_log2(size_t n) {
  return sizeof(size_t) * 8 - 1 - (size_t)__builtin_clzl(n);
}

static inline int
large_object_space_has_page(struct large_object_space *space, size_t page) {
  return page < gc_atomic_load_relaxed(&space->brk);
}

static size_t
large_object_space_object_npages(struct large_object_space *space,
                                 size_t page) {
  size_t npages = 0;
  for (size_t digit = 0;
       large_object_space_has_page(space, page + 1 + digit);
       digit++) {
    uint8_t entry = large_object_space_entry(space, page + 1 + digit);
    if (!large_object_entry_has_tag(entry, LARGE_OBJECT_TAG_SIZE))
      break;
    npages |= (size_t)(entry & LARGE_OBJECT_PAYLOAD_MASK)
      << (digit * LARGE_OBJECT_PAYLOAD_BITS);
  }
  return npages ? npages : 1;
}

static void
large_object_space_write_object(struct large_object_space *space, size_t page,
                                size_t npages, uint8_t start) {
  uint8_t *entries = space->table + page;
  size_t offset = 1;
  if (npages > 1) {
    for (size_t n = npages; n; n >>= LARGE_OBJECT_PAYLOAD_BITS)
      entries[offset++] =
        (uint8_t)(LARGE_OBJECT_TAG_SIZE | (n & LARGE_OBJECT_PAYLOAD_MASK));
  }
  while (offset < npages) {
    size_t k = large_object_log2(offset);
    size_t end = (size_t)2 << k;
    if (end > npages)
      end = npages;
    memset(entries + offset, (int)(LARGE_OBJECT_TAG_CONT | k), end - offset);
    offset = end;
  }
  gc_atomic_store_relaxed(&entries[0], start);
}

static void
large_object_space_clear_object(struct large_object_space *space,
                                size_t page, size_t npages) {
  memset(space->table + page, 0, npages);
}

static inline int
large_object_space_contains(struct large_object_space *space,
                            struct gc_ref ref) {
  uintptr_t addr = gc_ref_value(ref);
  size_t page = large_object_space_page(space, addr);
  return large_object_space_has_page(space, page)
    && (addr & (space->page_size - 1)) == 0
    && large_object_entry_has_tag(large_object_space_entry(space, page),
                                  LARGE_OBJECT_TAG_START);
}

static inline int
large_object_space_contains_with_lock(struct large_object_space *space,
                                      struct gc_ref ref) {
  return large_object_space_contains(space, ref);
}

// The first page of the object containing ADDR, or LARGE_OBJECT_NO_PAGE.
static inline size_t
large_object_space_object_page(struct large_object_space *space,
                               uintptr_t addr) {
  size_t page = large_object_space_page(space, addr);
  if (!large_object_space_has_page(space, page))
    return LARGE_OBJECT_NO_PAGE;
  while (1) {
    uint8_t entry = large_object_space_entry(space, page);
    switch (entry & LARGE_OBJECT_TAG_MASK) {
    case LARGE_OBJECT_TAG_START:
      return page;
    case LARGE_OBJECT_TAG_SIZE:
      page--;
      break;
    case LARGE_OBJECT_TAG_CONT:
      page -= (size_t)1 << (entry & LARGE_OBJECT_PAYLOAD_MASK);
      break;
    default:
      return LARGE_OBJECT_NO_PAGE;
    }
  }
}

static inline struct gc_ref
large_object_space_object_containing_edge(struct large_object_space *space,
                                          struct gc_edge edge) {
  size_t page = large_object_space_object_page(space, gc_edge_address(edge));
  if (page == LARGE_OBJECT_NO_PAGE)
    return gc_ref_null();
  return gc_ref(large_object_space_page_address(space, page));
}

static void
large_object_space_start_gc(struct large_object_space *space, int is_minor_gc) {
  // Take the space lock to prevent
  // large_object_space_process_quarantine from concurrently mutating
  // the holes.
  pthread_mutex_lock(&space->lock);
  if (!is_minor_gc) {
    space->marked ^= LARGE_OBJECT_MARK_TOGGLE_BIT;
    space->live_pages_at_last_collection = 0;
  }
}

static inline struct gc_trace_plan
large_object_space_object_trace_plan(struct large_object_space *space,
                                     struct gc_ref ref) {
  GC_ASSERT(large_object_space_contains(space, ref));
  size_t page = large_object_space_page(space, gc_ref_value(ref));
  uint8_t entry = large_object_space_entry(space, page);
  switch ((entry & LARGE_OBJECT_TRACE_MASK) >> LARGE_OBJECT_TRACE_SHIFT) {
    case GC_TRACE_PRECISELY:
      return (struct gc_trace_plan){ GC_TRACE_PRECISELY, };
    case GC_TRACE_NONE:
      return (struct gc_trace_plan){ GC_TRACE_NONE, };
    case GC_TRACE_CONSERVATIVELY: {
      size_t npages = large_object_space_object_npages(space, page);
      return (struct gc_trace_plan){ GC_TRACE_CONSERVATIVELY,
                                     npages << space->page_size_log2 };
    }
    // No large ephemerons.
    default:
      GC_CRASH();
  }
}

static int
large_object_space_mark(struct large_object_space *space, struct gc_ref ref) {
  if (!large_object_space_contains(space, ref))
    return 0;

  size_t page = large_object_space_page(space, gc_ref_value(ref));
  uint8_t *loc = &space->table[page];
  uint8_t entry = gc_atomic_load_relaxed(loc);
  do {
    if ((entry & LARGE_OBJECT_MARK_MASK) == space->marked)
      return 0;
  } while (!gc_atomic_cmpxchg_weak(loc, &entry,
                                   (uint8_t)((entry & ~LARGE_OBJECT_MARK_MASK)
                                             | space->marked)));

  gc_atomic_fetch_add(&space->live_pages_at_last_collection,
                      large_object_space_object_npages(space, page));

  return 1;
}

static int
large_object_space_is_marked(struct large_object_space *space,
                             struct gc_ref ref) {
  if (!large_object_space_contains(space, ref))
    return 0;
  size_t page = large_object_space_page(space, gc_ref_value(ref));
  uint8_t entry = large_object_space_entry(space, page);
  return (entry & LARGE_OBJECT_MARK_MASK) == space->marked;
}

static int
large_object_space_is_survivor(struct large_object_space *space,
                               struct gc_ref ref) {
  GC_ASSERT(large_object_space_contains(space, ref));
  return large_object_space_is_marked(space, ref);
}

static int
large_object_space_remember_edge(struct large_object_space *space,
                                 struct gc_ref obj,
                                 struct gc_edge edge) {
  // OBJ is outside the space if the embedder allocated it statically.
  if (!large_object_space_is_marked(space, obj))
    return 0;

  uintptr_t edge_addr = gc_edge_address(edge);
  int remembered = 0;
  pthread_mutex_lock(&space->remembered_edges_lock);
  if (!address_set_contains(&space->remembered_edges, edge_addr)) {
    address_set_add(&space->remembered_edges, edge_addr);
    remembered = 1;
  }
  pthread_mutex_unlock(&space->remembered_edges_lock);
  return remembered;
}

static void
large_object_space_forget_edge(struct large_object_space *space,
                               struct gc_edge edge) {
  uintptr_t edge_addr = gc_edge_address(edge);
  pthread_mutex_lock(&space->remembered_edges_lock);
  GC_ASSERT(address_set_contains(&space->remembered_edges, edge_addr));
  address_set_remove(&space->remembered_edges, edge_addr);
  pthread_mutex_unlock(&space->remembered_edges_lock);
}

static void
large_object_space_clear_remembered_edges(struct large_object_space *space) {
  address_set_clear(&space->remembered_edges);
}

static void
large_object_vector_push(struct large_object_vector *v, size_t page) {
  if (v->size == v->capacity) {
    v->capacity = v->capacity ? v->capacity * 2 : 64;
    v->pages = realloc(v->pages, v->capacity * sizeof(*v->pages));
    if (!v->pages)
      GC_CRASH();
  }
  v->pages[v->size++] = page;
}

static uintptr_t
large_object_space_hole_key(struct large_object_space *space, size_t page) {
  return large_object_space_page_address(space, page);
}

static void
large_object_space_add_hole(struct large_object_space *space, size_t page,
                            size_t npages, int released, uint8_t age) {
  struct large_object_hole *hole = malloc(sizeof(*hole));
  if (!hole)
    GC_CRASH();
  hole->page = page;
  hole->npages = npages;
  hole->age = age;
  hole->released = (uint8_t)released;
  struct large_object_hole **bucket =
    large_object_freelist_bucket(released
                                 ? &space->released : &space->quarantine,
                                 npages);
  hole->next = *bucket;
  if (hole->next)
    hole->next->prev = &hole->next;
  hole->prev = bucket;
  *bucket = hole;
  address_map_add(&space->holes, large_object_space_hole_key(space, page),
                  (uintptr_t)hole);
  if (npages > 1)
    address_map_add(&space->holes,
                    large_object_space_hole_key(space, page + npages - 1),
                    (uintptr_t)hole);
}

static void
large_object_space_remove_hole(struct large_object_space *space,
                               struct large_object_hole *hole) {
  if (hole->next)
    hole->next->prev = hole->prev;
  *hole->prev = hole->next;
  address_map_remove(&space->holes,
                     large_object_space_hole_key(space, hole->page));
  if (hole->npages > 1)
    address_map_remove(&space->holes,
                       large_object_space_hole_key(space, hole->page
                                                   + hole->npages - 1));
  free(hole);
}

static struct large_object_hole*
large_object_space_hole_starting_at(struct large_object_space *space,
                                    size_t page) {
  struct large_object_hole *hole = (struct large_object_hole*)
    address_map_lookup(&space->holes, large_object_space_hole_key(space, page),
                       0);
  return hole && hole->page == page ? hole : NULL;
}

static struct large_object_hole*
large_object_space_hole_ending_at(struct large_object_space *space,
                                  size_t page) {
  struct large_object_hole *hole = (struct large_object_hole*)
    address_map_lookup(&space->holes, large_object_space_hole_key(space, page),
                       0);
  return hole && hole->page + hole->npages - 1 == page ? hole : NULL;
}

// Free a run of pages, merging it with free neighbors in the same state.
// A merged hole in quarantine keeps the age of its oldest part.
static void
large_object_space_free_run(struct large_object_space *space, size_t page,
                            size_t npages, int released, uint8_t age) {
  struct large_object_hole *next =
    large_object_space_hole_starting_at(space, page + npages);
  if (next && next->released == released) {
    npages += next->npages;
    if (next->age > age)
      age = next->age;
    large_object_space_remove_hole(space, next);
  }
  struct large_object_hole *prev =
    page ? large_object_space_hole_ending_at(space, page - 1) : NULL;
  if (prev && prev->released == released) {
    page = prev->page;
    npages += prev->npages;
    if (prev->age > age)
      age = prev->age;
    large_object_space_remove_hole(space, prev);
  }
  if (released && page + npages == space->brk &&
      gc_platform_decommit_memory
        ((void*)large_object_space_page_address(space, page),
         npages << space->page_size_log2)) {
    gc_atomic_store_relaxed(&space->brk, page);
    return;
  }
  large_object_space_add_hole(space, page, npages, released, age);
}

static void
large_object_space_sweep(struct large_object_space *space,
                         struct large_object_vector *objects,
                         struct large_object_vector *survivors) {
  size_t kept = 0;
  for (size_t i = 0; i < objects->size; i++) {
    size_t page = objects->pages[i];
    uint8_t entry = large_object_space_entry(space, page);
    if ((entry & LARGE_OBJECT_MARK_MASK) == space->marked) {
      if (survivors == objects)
        objects->pages[kept++] = page;
      else
        large_object_vector_push(survivors, page);
    } else {
      size_t npages = large_object_space_object_npages(space, page);
      large_object_space_clear_object(space, page, npages);
      gc_atomic_fetch_sub(&space->object_pages, npages);
      large_object_space_free_run(space, page, npages, 0, 0);
    }
  }
  objects->size = kept;
}

static void
large_object_space_release(struct large_object_space *space, size_t page,
                           size_t npages, uint8_t age) {
  void *addr = (void*)large_object_space_page_address(space, page);
  size_t size = npages << space->page_size_log2;
  if (!large_object_space_is_contiguous())
    gc_platform_release_memory(addr, size);
  else if (gc_platform_discard_memory(addr, size))
    large_object_space_free_run(space, page, npages, 1, 0);
  else
    large_object_space_add_hole(space, page, npages, 0, age);
}

static void
large_object_space_process_quarantine(void *data) {
  struct large_object_space *space = data;
  pthread_mutex_lock(&space->lock);
  for (size_t idx = 0; idx < large_object_freelist_num_size_classes(); idx++) {
    struct large_object_hole **link = &space->quarantine.buckets[idx];
    for (struct large_object_hole *hole = *link; hole; hole = *link) {
      if (++hole->age < 2) {
        link = &hole->next;
      } else {
        size_t page = hole->page, npages = hole->npages;
        uint8_t age = hole->age;
        large_object_space_remove_hole(space, hole);
        large_object_space_release(space, page, npages, age);
      }
    }
  }
  pthread_mutex_unlock(&space->lock);
}

static void
large_object_space_finish_gc(struct large_object_space *space,
                             int is_minor_gc) {
  if (!is_minor_gc)
    large_object_space_sweep(space, &space->old_objects, &space->old_objects);
  large_object_space_sweep(space, &space->nursery, &space->old_objects);
  pthread_mutex_unlock(&space->lock);
  if (space->synchronous_release)
    large_object_space_process_quarantine(space);
}

static void
large_object_space_add_to_allocation_counter(struct large_object_space *space,
                                             uint64_t *counter) {
  size_t pages = gc_atomic_load_relaxed(&space->object_pages)
    - space->live_pages_at_last_collection;
  *counter += pages << space->page_size_log2;
}

static inline uintptr_t
large_object_space_lookup_conservative_ref(struct large_object_space *space,
                                           struct gc_conservative_ref ref,
                                           int possibly_interior) {
  uintptr_t addr = gc_conservative_ref_value(ref);

  if (!possibly_interior) {
    // Addr not aligned on page boundary?  Not a large object.
    // Otherwise strip the displacement to obtain the true base address.
    uintptr_t displacement = addr & (space->page_size - 1);
    if (!gc_is_valid_conservative_ref_displacement(displacement))
      return 0;
    addr -= displacement;
    return large_object_space_contains(space, gc_ref(addr)) ? addr : 0;
  }

  size_t page = large_object_space_object_page(space, addr);
  if (page == LARGE_OBJECT_NO_PAGE)
    return 0;
  return large_object_space_page_address(space, page);
}

static inline struct gc_ref
large_object_space_resolve_conservative_ref(struct large_object_space *space,
                                            struct gc_conservative_ref ref,
                                            int possibly_interior) {
  uintptr_t addr =
    large_object_space_lookup_conservative_ref(space, ref, possibly_interior);
  return addr ? gc_ref(addr) : gc_ref_null();
}

static inline struct gc_ref
large_object_space_mark_conservative_ref(struct large_object_space *space,
                                         struct gc_conservative_ref ref,
                                         int possibly_interior) {
  uintptr_t addr =
    large_object_space_lookup_conservative_ref(space, ref, possibly_interior);
  if (addr && large_object_space_mark(space, gc_ref(addr)))
    return gc_ref(addr);
  return gc_ref_null();
}

static struct large_object_hole*
large_object_space_find_hole(struct large_object_freelist *holes,
                             size_t npages) {
  size_t idx = large_object_freelist_size_class(npages);
  for (struct large_object_hole *hole = holes->buckets[idx];
       hole;
       hole = hole->next)
    if (hole->npages >= npages)
      return hole;
  for (idx++; idx < large_object_freelist_num_size_classes(); idx++)
    if (holes->buckets[idx])
      return holes->buckets[idx];
  return NULL;
}

// Take NPAGES from the start of HOLE, and return the first page.
static size_t
large_object_space_take_from_hole(struct large_object_space *space,
                                  struct large_object_hole *hole,
                                  size_t npages) {
  size_t page = hole->page;
  size_t rest = hole->npages - npages;
  int released = hole->released;
  uint8_t age = hole->age;
  large_object_space_remove_hole(space, hole);
  if (rest)
    large_object_space_add_hole(space, page + npages, rest, released, age);
  return page;
}

static size_t
large_object_space_grow(struct large_object_space *space, size_t npages) {
  size_t page = space->brk;
  if (npages > space->limit - page)
    return LARGE_OBJECT_NO_PAGE;
  size_t table_needed = align_up(page + npages, space->page_size);
  if (table_needed > space->table_committed) {
    if (!gc_platform_acquire_memory_from_reservation(
            space->table_reservation, space->table_committed,
            table_needed - space->table_committed))
      return LARGE_OBJECT_NO_PAGE;
    space->table_committed = table_needed;
  }
  if (!gc_platform_acquire_memory_from_reservation(
          space->reservation, page << space->page_size_log2,
          npages << space->page_size_log2))
    return LARGE_OBJECT_NO_PAGE;
  return page;
}

static size_t
large_object_space_map(struct large_object_space *space, size_t npages) {
  void *mem = gc_platform_acquire_memory(npages << space->page_size_log2, 0);
  return mem
    ? large_object_space_page(space, (uintptr_t)mem)
    : LARGE_OBJECT_NO_PAGE;
}

static void*
large_object_space_alloc(struct large_object_space *space, size_t npages,
                         enum gc_trace_kind trace) {
  pthread_mutex_lock(&space->lock);

  int needs_zeroing = 0;
  size_t page = LARGE_OBJECT_NO_PAGE;
  struct large_object_hole *hole =
    large_object_space_find_hole(&space->quarantine, npages);
  if (hole) {
    page = large_object_space_take_from_hole(space, hole, npages);
    needs_zeroing = 1;
  } else if ((hole = large_object_space_find_hole(&space->released, npages))) {
    page = large_object_space_take_from_hole(space, hole, npages);
  } else if (large_object_space_is_contiguous()) {
    page = large_object_space_grow(space, npages);
  } else {
    page = large_object_space_map(space, npages);
  }

  if (page == LARGE_OBJECT_NO_PAGE) {
    pthread_mutex_unlock(&space->lock);
    return NULL;
  }

  large_object_space_write_object(space, page, npages,
                                  (uint8_t)(LARGE_OBJECT_TAG_START
                                            | (trace << LARGE_OBJECT_TRACE_SHIFT)
                                            | LARGE_OBJECT_NURSERY));
  if (large_object_space_is_contiguous() && page + npages > space->brk)
    gc_atomic_store_relaxed(&space->brk, page + npages);
  large_object_vector_push(&space->nursery, page);
  gc_atomic_fetch_add(&space->object_pages, npages);
  pthread_mutex_unlock(&space->lock);

  void *ret = (void*)large_object_space_page_address(space, page);
  if (needs_zeroing)
    memset(ret, 0, npages << space->page_size_log2);
  return ret;
}

// The heap size bounds the pages in use, but free runs can fragment the
// space, so reserve more than MINIMUM_SIZE if we can.
static int
large_object_space_reserve(struct large_object_space *space,
                           size_t minimum_size) {
  size_t minimum = align_up(minimum_size, space->page_size);
  if (!minimum)
    minimum = space->page_size;
  size_t size = LARGE_OBJECT_RESERVATION_SIZE;
  if (size < minimum)
    size = minimum;
  struct gc_reservation reservation;
  while (1) {
    reservation = gc_platform_reserve_memory(size, space->page_size);
    if (reservation.base)
      break;
    if (size == minimum)
      return 0;
    size = align_up(size / 2, space->page_size);
    if (size < minimum)
      size = minimum;
  }
  space->limit = size >> space->page_size_log2;
  space->table_reservation =
    gc_platform_reserve_memory(align_up(space->limit, space->page_size),
                               space->page_size);
  if (!space->table_reservation.base) {
    gc_platform_release_reservation(reservation);
    return 0;
  }
  space->reservation = reservation;
  space->base = reservation.base;
  space->table = (uint8_t*) space->table_reservation.base;
  return 1;
}

// On 32-bit systems, the table covers the address space.
static void
large_object_space_cover_address_space(struct large_object_space *space) {
  space->limit = (UINTPTR_MAX >> space->page_size_log2) + 1;
  space->table = gc_platform_acquire_memory(space->limit, 0);
  space->brk = space->limit;
}

// MINIMUM_SIZE is the most the heap may hold, or the initial heap size if
// it is unbounded.
static int
large_object_space_init(struct large_object_space *space,
                        struct gc_heap *heap, size_t minimum_size,
                        struct gc_background_thread *thread) {
  memset(space, 0, sizeof(*space));
  pthread_mutex_init(&space->lock, NULL);
  pthread_mutex_init(&space->remembered_edges_lock, NULL);

  space->page_size = getpagesize();
  space->page_size_log2 = __builtin_ctz(space->page_size);

  space->marked = LARGE_OBJECT_MARK_0;

  if (large_object_space_is_contiguous()) {
    if (!large_object_space_reserve(space, minimum_size))
      return 0;
  } else {
    large_object_space_cover_address_space(space);
  }

  address_map_init(&space->holes);
  large_object_freelist_init(&space->quarantine);
  large_object_freelist_init(&space->released);

  address_set_init(&space->remembered_edges);

  if (thread)
    gc_background_thread_add_task(thread, GC_BACKGROUND_TASK_START,
                                  large_object_space_process_quarantine,
                                  space);
  else
    space->synchronous_release = 1;

  return 1;
}

#endif // LARGE_OBJECT_SPACE_H
