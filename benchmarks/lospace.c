// Churn large objects of varied sizes, with pointers from old large
// objects to young small ones, and check that nothing is lost.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "assert.h"
#include "gc-api.h"
#include "gc-barrier.h"
#include "gc-basic-stats.h"
#include "lospace-types.h"
#include "simple-roots-api.h"
#include "simple-allocator.h"

#define NSLOTS 64
#define STRIDE 4096

typedef HANDLE_TO(Vec) VecHandle;
typedef HANDLE_TO(Bytes) BytesHandle;
typedef HANDLE_TO(Box) BoxHandle;

struct thread {
  struct gc_mutator *mut;
  struct gc_mutator_roots roots;
};

static uint64_t rng = 0x1234567;
static uint64_t next_random(void) {
  rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
  return rng;
}

// Mostly smallish large objects, sometimes very large ones.
static size_t random_size(size_t min, size_t max) {
  size_t size = min;
  while (size < max && (next_random() & 3) != 0)
    size *= 2;
  size += next_random() % size;
  return size < max ? size : max;
}

static long expected(size_t slot, long generation, size_t i) {
  return (long)(slot * 1000003 + i) ^ (generation << 20);
}

static Box* make_box(struct thread *t, long value) {
  Box *box = gc_allocate_pointerless_with_kind(t->mut, ALLOC_KIND_BOX,
                                               sizeof(Box));
  box->value = value;
  return box;
}

static void set_item(struct thread *t, Vec *vec, size_t i, Box *box) {
  gc_write_barrier(t->mut, gc_ref_from_heap_object(vec),
                   sizeof(Vec) + vec->length * sizeof(Box*),
                   gc_edge(&vec->items[i]), gc_ref_from_heap_object(box));
  vec->items[i] = box;
}

static void fill_vec(struct thread *t, VecHandle *vec, size_t slot,
                     long generation) {
  for (size_t i = 0; i < HANDLE_REF(*vec)->length; i += STRIDE) {
    Box *box = make_box(t, expected(slot, generation, i));
    set_item(t, HANDLE_REF(*vec), i, box);
  }
}

static void check_vec(Vec *vec, size_t slot, long generation) {
  for (size_t i = 0; i < vec->length; i++) {
    Box *box = vec->items[i];
    if (i % STRIDE) {
      if (box) { fprintf(stderr, "slot %zu: item %zu not null\n", slot, i); abort(); }
    } else if (!box || box->value != expected(slot, generation, i)) {
      fprintf(stderr, "slot %zu: bad item %zu\n", slot, i);
      abort();
    }
  }
}

static uint8_t byte_at(size_t slot, long generation, size_t i) {
  return (uint8_t)(slot * 31 + generation * 7 + i / 4096);
}

static void fill_bytes(Bytes *bytes, size_t slot, long generation) {
  for (size_t i = 0; i < bytes->length; i += 1024)
    bytes->data[i] = byte_at(slot, generation, i);
  bytes->data[bytes->length - 1] = byte_at(slot, generation, bytes->length - 1);
}

static void check_bytes(Bytes *bytes, size_t slot, long generation) {
  for (size_t i = 0; i < bytes->length; i++) {
    uint8_t want = (i % 1024 == 0 || i == bytes->length - 1)
      ? byte_at(slot, generation, i) : 0;
    if (bytes->data[i] != want) {
      fprintf(stderr, "slot %zu: bad byte %zu\n", slot, i);
      abort();
    }
  }
}

int main(int argc, char *argv[]) {
  if (argc < 3 || 4 < argc) {
    fprintf(stderr, "usage: %s ITERATIONS HEAP-MB [GC-OPTIONS]\n", argv[0]);
    return 1;
  }
  long iterations = atol(argv[1]);
  size_t heap_size = (size_t)atol(argv[2]) << 20;

  struct gc_options *options = gc_allocate_options();
  gc_options_set_int(options, GC_OPTION_HEAP_SIZE_POLICY, GC_HEAP_SIZE_FIXED);
  gc_options_set_size(options, GC_OPTION_HEAP_SIZE, heap_size);
  if (argc == 4 && !gc_options_parse_and_set_many(options, argv[3])) {
    fprintf(stderr, "Failed to set GC options: '%s'\n", argv[3]);
    return 1;
  }

  struct gc_heap *heap;
  struct gc_mutator *mut;
  struct gc_basic_stats stats;
  if (!gc_init(options, gc_empty_stack_addr(), &heap, &mut,
               GC_BASIC_STATS, &stats)) {
    fprintf(stderr, "Failed to initialize GC\n");
    return 1;
  }
  struct thread t = { mut, };
  gc_mutator_set_roots(mut, &t.roots);

  VecHandle vecs[NSLOTS];
  BytesHandle bytes[NSLOTS];
  long vec_generation[NSLOTS], bytes_generation[NSLOTS];
  for (size_t i = 0; i < NSLOTS; i++) {
    HANDLE_SET(vecs[i], NULL);
    HANDLE_SET(bytes[i], NULL);
    PUSH_HANDLE(&t, vecs[i]);
    PUSH_HANDLE(&t, bytes[i]);
  }

  for (long iter = 1; iter <= iterations; iter++) {
    size_t slot = next_random() % NSLOTS;
    switch (next_random() % 3) {
    case 0: {
      size_t length = random_size(1024, 1 << 19);
      Vec *vec = gc_allocate_with_kind(t.mut, ALLOC_KIND_VEC,
                                       sizeof(Vec) + length * sizeof(Box*));
      vec->length = length;
      HANDLE_SET(vecs[slot], vec);
      vec_generation[slot] = iter;
      fill_vec(&t, &vecs[slot], slot, iter);
      break;
    }
    case 1: {
      size_t length = random_size(8192, 1 << 23);
      Bytes *b = gc_allocate_pointerless_with_kind(t.mut, ALLOC_KIND_BYTES,
                                                   sizeof(Bytes) + length);
      b->length = length;
      HANDLE_SET(bytes[slot], b);
      bytes_generation[slot] = iter;
      fill_bytes(b, slot, iter);
      break;
    }
    case 2:
      // Store young boxes into a vector that may well be old.
      if (HANDLE_REF(vecs[slot])) {
        vec_generation[slot] = iter;
        fill_vec(&t, &vecs[slot], slot, iter);
      }
      break;
    }
    if (iter % 64 == 0) {
      for (size_t i = 0; i < NSLOTS; i++) {
        if (HANDLE_REF(vecs[i]))
          check_vec(HANDLE_REF(vecs[i]), i, vec_generation[i]);
        if (HANDLE_REF(bytes[i]))
          check_bytes(HANDLE_REF(bytes[i]), i, bytes_generation[i]);
      }
    }
  }

  gc_basic_stats_finish(&stats);
  gc_basic_stats_print(&stats, stdout);
  for (size_t i = 0; i < 2 * NSLOTS; i++)
    POP_HANDLE(&t);
  return 0;
}
