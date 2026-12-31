#include "load.h"

#include <stdlib.h>

#define WEAK __attribute__((weak))

WEAK int x64_objc_image(const void *header, intptr_t slide) { return 0; }
WEAK void x64_objc_load(const void *header) {}
WEAK const struct x64_replacement x64_objc_functions[] = {{NULL, NULL}};
WEAK const struct x64_replacement x64_bundle_functions[] = {{NULL, NULL}};
WEAK void x64_bundles_start(void) {}
WEAK void x64_bundle_of(const char *path) {}
WEAK uint64_t x64_swift_symbol(const char *path, const char *name) { return 0; }
WEAK void x64_swift_image(struct x64_image *image) {}
WEAK const struct x64_replacement x64_swift_functions[] = {{NULL, NULL}};
WEAK uint64_t x64_tagged_class(uint64_t object) { return 0; }
WEAK uint64_t x64_objc_symbol(const char *name) { return 0; }
WEAK uint64_t x64_objc_missing(const char *name) { return 0; }
WEAK int x64_takes_result(uint64_t return_address) { return 0; }
WEAK void x64_give_result(struct x64_cpu *c, uint64_t object) {}
WEAK void x64_block_out(uint64_t block, const struct x64_signature *how) {}
WEAK const struct x64_signature *x64_block_signature(struct x64_cpu *c, uint64_t function) { return NULL; }
WEAK int x64_runtime_function(uint64_t function) { return 0; }
WEAK void x64_caught(struct x64_cpu *c, void *exception) { abort(); }
WEAK int x64_guarded(struct x64_cpu *c, void (*call)(void *), void *context)
{
    call(context);
    return 0;
}
