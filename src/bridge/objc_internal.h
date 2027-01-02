#ifndef S32_OBJC_INTERNAL_H
#define S32_OBJC_INTERNAL_H

#include "bridge.h"
#include "format.h"
#include "handles.h"
#include "objc.h"
#include "rlock.h"
#include "../loader/loader.h"

#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdint.h>

struct umap {
    uint64_t *keys;
    uint64_t *values;
    uint32_t capacity;
    uint32_t count;
};

int umap_get(const struct umap *m, uint64_t key, uint64_t *value);
void umap_put(struct umap *m, uint64_t key, uint64_t value);
void umap_del(struct umap *m, uint64_t key);

struct smap_entry {
    char *key;
    void *value;
    struct smap_entry *next;
};

struct smap {
    struct smap_entry **buckets;
    uint32_t capacity;
    uint32_t count;
};

void *smap_get(const struct smap *m, const char *key);
void smap_put(struct smap *m, const char *key, void *value);

enum {
    GC_ISA = 0,
    GC_SUPER = 4,
    GC_NAME = 8,
    GC_VERSION = 12,
    GC_INFO = 16,
    GC_SIZE = 20,
    GC_IVARS = 24,
    GC_METHODS = 28,
    GC_CACHE = 32,
    GC_PROTOCOLS = 36,
    GC_STRUCT = 48,
    GC_KNOWN = GC_STRUCT, /* after the class of a host class: how much memory its objects have */
};

enum {
    GCLS_CLASS = 0x1,
    GCLS_META = 0x2,
    GCLS_INITIALIZED = 0x4,
    GCLS_HAS_CXX_STRUCTORS = 0x2000,
};

struct gmethod {
    uint32_t sel;
    uint32_t types;
    uint32_t imp;
    uint32_t entry;
    char *host_types;
    void *plan;
    struct gclass *owner;
    int replaces; /* the system's class answered the message already */
};

struct gprops {
    uint32_t list;
    struct gprops *next;
};

struct gclass {
    uint32_t addr;
    const char *name;
    int meta;
    struct gclass *peer;
    struct gclass *super;
    Class native;
    Class shadow;
    uint32_t instance_size;
    uint32_t ivars;
    uint32_t protocols;
    struct umap methods;
    struct gimage *image;
    const char *super_name;
    int resolved;
    int init_state;
    pthread_t init_thread;
    int loaded;
    int host_category;
    int forgotten;
    struct gprops *properties;
    struct variable_list *variables;
    struct gclass *next;
};

extern struct s32_rlock objc_lock;

void objc_runtime_register(void);
void objc_msg_register(void);
void objc_foundation_register(void);
#ifdef __OBJC__
@class NSString;
NSString *objc_shown_path(NSString *path);
#endif

struct gclass *gclass_at(uint32_t address);
const char *objc_missing_superclass(uint32_t address, const char **name);
struct gclass *gclass_named(const char *name);
struct gclass *gclass_for_host_class(Class cls);
struct gmethod *gclass_find(struct gclass *cls, uint32_t gsel);
struct gmethod *gclass_find_own(struct gclass *cls, uint32_t gsel);
void gclass_ensure_initialized(struct gclass *cls);
void gclass_flush_cache(void);
uint32_t gclass_find_ivar(struct gclass *cls, const char *name, uint32_t *type);
void gclass_construct(struct gclass *cls, uint32_t object);
void gclass_destruct(struct gclass *cls, uint32_t object);

uint32_t sel_guest_name(const char *name);
uint32_t sel_guest(SEL sel);
SEL sel_host(uint32_t gsel);
uint32_t sel_canonical(uint32_t gsel);
uint32_t sel_canonical_stable(uint32_t gsel, int *stable);
extern uint32_t objc_cache_generation;

uint32_t objc_mirror(Class cls);
Class objc_class_host(uint32_t guest);
Protocol *objc_protocol_host(uint32_t protocol);
Class objc_host_class_named(const char *name);
uint32_t objc_guest_class_named(const char *name);
uint32_t objc_original_class_named(const char *name);
extern uint32_t objc_class_handler;
void objc_set_posed(uint32_t original, uint32_t imposter);
uint32_t objc_class_guest(Class cls);

uint32_t twin_guest(id object);
id twin_host(uint32_t guest);
uint32_t twin_detach(id object);
void twin_free(uint32_t block);
void twin_refresh(uint32_t block);
int objc_has_variables(Class cls);
void objc_fill_variables(id object, uint32_t block, struct gclass *g, SEL called);
void objc_take_variables(uint32_t block);
void objc_fill_plain(id object, uint32_t handle);
void objc_forget_variables(struct gclass *g, uint32_t block);
uint32_t objc_isa_and_size(const void *host, uint32_t *size);
void objc_dispose(id object);
uint32_t objc_leaving_block(id object);
int twin_is_block(uint32_t guest);
int objc_guest_owns(uint32_t value);

uint32_t objc_to_guest(id object);
int objc_is_object(uintptr_t value);
int on_this_stack(uintptr_t address);
id objc_from_guest(uint32_t value);
id objc_const_string(uint32_t value);
uint32_t objc_guest_cstring(const char *text);
uint32_t objc_guest_bytes(const void *bytes, size_t length);
void objc_note_web_address(id address);
id objc_web_action(id action);
uint32_t objc_guest_mutable_bytes(void *bytes, size_t length, id owner);
void objc_register_shadow(struct gclass *cls, Class shadow);
Method objc_find_method_quietly(Class cls, SEL sel);
struct gclass *objc_receiver_class(uint32_t self);

void objc_shadow_install(struct gclass *cls);
uint32_t objc_forwarder(int stret);
uint32_t objc_original_imp(Class cls, Method method);
int objc_is_forwarder(uint32_t imp);
void objc_implementation_changed(struct gmethod *m, uint32_t old);
void objc_register_protocol(uint32_t protocol);
uint32_t objc_lookup_imp(uint32_t self, uint32_t gsel, int stret);
struct gmethod *objc_host_category_find(id object, uint32_t gsel, int class_method);
struct gmethod *objc_host_method(Class cls, uint32_t gsel);
struct gclass *objc_host_category_record(Class cls, int create);
void objc_install_method(Class target, struct gmethod *method, Class parent, int replace);
void objc_throw_to_guest(struct gcall *c, id exception);
int objc_host_categories_exist(void);

uint32_t objc_protocol_named(const char *name);
uint32_t objc_protocol_extension(uint32_t protocol);
int objc_protocol_is_mirror(uint32_t protocol);
void objc_each_protocol(void (^use)(uint32_t protocol));
void objc_each_class(void (^use)(struct gclass *cls));
void objc_adopt_protocol_list(struct gclass *cls, uint32_t list);
void objc_adopt_on_host(Class cls, uint32_t list);
uint32_t objc_method_entry(uint32_t cls, uint32_t gsel);
int objc_add_method(uint32_t cls, uint32_t gsel, uint32_t imp, uint32_t types, int replace, uint32_t *old);
void objc_class_begin(uint32_t cls, uint32_t super);
void objc_class_finish(struct gclass *cls);
void objc_class_forget(struct gclass *cls);
uint32_t objc_twin_with_extra(id object, uint32_t extra);
void objc_copy_fields(id object, id copy);
void objc_set_mutation_handler(uint32_t handler);
void objc_runtime_more_register(void);
void objc_sync_app(void);
void s32_before_app(void);
void objc_note_exception(id exception);
int objc_full_screen_state(id view);
void (*objc_defaults_for(Class cls, const char *selector))(id);
void objc_defaults_install(void);
id (*objc_memory_for(Class cls, const char *selector))(id);
uint32_t objc_bitmap_planes(id rep);
uint32_t objc_new_planes(size_t length, id *holder);
void objc_keep_planes(id rep, id holder);
void objc_memory_install(void);
void objc_bundles_install(void);
id objc_old_exception(id exception);
id objc_full_screen_content_view(id window);
id objc_lost_content_view(id window);

id objc_host_block(uint32_t value);
uint32_t objc_block_to_guest(id object);

int otype_pair_differs(const char *htype, const char *gtype);
const char *otype_skip_qualifiers(const char *type);
const char *otype_next(const char *type);
uint32_t otype_size(const char *type, int guest, uint32_t *align);
int otype_is_struct(const char *type);
int otype_structs_match(const char *host, const char *guest);
int otype_integer_class(const char *type);
int otype_float_class(const char *type);
int otype_method_args(const char *types, const char **out, int max);
size_t otype_copy(const char *type, char *out, size_t size);
enum { OTYPE_EXACT = 2 };
void otype_synthesize_guest(const char *host, int wide64, int real_double, char *out, size_t size);
void otype_host_from_guest(const char *guest, char *out, size_t size);
void otype_h2g(const char *htype, const void *host, const char *gtype, void *guest);
int otype_single_leaf(const char *type, int guest, char *code, uint32_t *size);
void otype_leaf_h2g(char hc, const void *host, char gc, void *guest, uint32_t gsize);
void otype_leaf_g2h(char gc, const void *guest, char hc, void *host, uint32_t hsize);
void otype_g2h(const char *gtype, const void *guest, const char *htype, void *host);

char *objc_guest_method_types(Class cls, SEL sel);
int types_compatible(const char *host, const char *guest);
char *objc_method_types_for_signature(id self, Class cls, SEL sel);
char *objc_callable_types(const char *types);
IMP objc_native_imp(id self, SEL sel);
int s32_outlet_setter(id target, Class cls, SEL sel);
void objc_code_values(id coder, uint32_t args, int decode);
void objc_layouts_register(void);
void cocoa_functions_register(void);
void otype_old_struct_names(const char *from, char *out, size_t size);

void carbon_cocoa_event(id event, void (^send)(void));
void carbon_post_quietly(id event, int at_start);

#endif
