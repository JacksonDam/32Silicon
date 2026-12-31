#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

typedef struct objc_object *id;
typedef struct objc_selector *SEL;
typedef struct objc_class *Class;
typedef struct objc_property *objc_property_t;
typedef struct objc_ivar *Ivar;
typedef signed char BOOL;
typedef struct {
    const char *name;
    const char *value;
} attribute;

extern id objc_msgSend(id self, SEL op, ...);
extern SEL sel_registerName(const char *name);
extern Class objc_getClass(const char *name);
extern int objc_getClassList(Class *buffer, int count);
extern Class object_getClass(id object);
extern BOOL class_isMetaClass(Class cls);
extern Ivar class_getInstanceVariable(Class cls, const char *name);
extern ptrdiff_t ivar_getOffset(Ivar variable);
extern const char *property_getAttributes(objc_property_t property);
extern void objc_setProperty(id self, SEL _cmd, ptrdiff_t offset, id value, BOOL atomic, BOOL copy);
extern id objc_loadWeakRetained(id *location);
extern void *_Block_copy(const void *block);
extern void _Block_release(const void *block);

#define SEND(object, name, ...)                                \
    __extension__({                                            \
        static SEL cached;                                     \
        if (!cached) cached = sel_registerName(name);          \
        objc_msgSend((id)(object), cached, ##__VA_ARGS__);     \
    })

id objc_retain(id object) { return SEND(object, "retain"); }
void objc_release(id object) { SEND(object, "release"); }
id objc_autorelease(id object) { return SEND(object, "autorelease"); }
id objc_retainAutorelease(id object) { return objc_autorelease(objc_retain(object)); }
id objc_autoreleaseReturnValue(id object) { return objc_autorelease(object); }
id objc_retainAutoreleaseReturnValue(id object) { return objc_retainAutorelease(object); }
id objc_retainAutoreleasedReturnValue(id object) { return objc_retain(object); }
id objc_claimAutoreleasedReturnValue(id object) { return objc_retain(object); }
id objc_unsafeClaimAutoreleasedReturnValue(id object) { return object; }
id objc_retainBlock(id block) { return _Block_copy(block); }

void *objc_autoreleasePoolPush(void) { return SEND(SEND(objc_getClass("NSAutoreleasePool"), "alloc"), "init"); }
void objc_autoreleasePoolPop(void *pool) { SEND(pool, "drain"); }

void objc_storeStrong(id *location, id object)
{
    id old = *location;
    if (object == old) return;
    objc_retain(object);
    *location = object;
    objc_release(old);
}

void object_setIvarWithStrongDefault(id object, Ivar variable, id value)
{
    if (object && variable) objc_storeStrong((id *)((char *)object + ivar_getOffset(variable)), value);
}

Ivar object_setInstanceVariableWithStrongDefault(id object, const char *name, id value)
{
    Ivar variable = object && name ? class_getInstanceVariable(object_getClass(object), name) : NULL;
    object_setIvarWithStrongDefault(object, variable, value);
    return variable;
}

id objc_loadWeak(id *location) { return objc_autorelease(objc_loadWeakRetained(location)); }

void objc_setProperty_atomic(id self, SEL _cmd, id value, ptrdiff_t offset) { objc_setProperty(self, _cmd, offset, value, 1, 0); }
void objc_setProperty_nonatomic(id self, SEL _cmd, id value, ptrdiff_t offset) { objc_setProperty(self, _cmd, offset, value, 0, 0); }
void objc_setProperty_atomic_copy(id self, SEL _cmd, id value, ptrdiff_t offset) { objc_setProperty(self, _cmd, offset, value, 1, 1); }
void objc_setProperty_nonatomic_copy(id self, SEL _cmd, id value, ptrdiff_t offset) { objc_setProperty(self, _cmd, offset, value, 0, 1); }

static pthread_mutex_t copy_lock = PTHREAD_MUTEX_INITIALIZER;

void objc_copyCppObjectAtomic(void *to, const void *from, void (*copy)(void *, const void *))
{
    pthread_mutex_lock(&copy_lock);
    copy(to, from);
    pthread_mutex_unlock(&copy_lock);
}

id objc_alloc(Class cls) { return SEND(cls, "alloc"); }
id objc_allocWithZone(Class cls) { return SEND(cls, "allocWithZone:", (void *)0); }
id objc_alloc_init(Class cls) { return SEND(objc_alloc(cls), "init"); }
id objc_opt_new(Class cls) { return SEND(cls, "new"); }
id objc_opt_self(id object) { return SEND(object, "self"); }
Class objc_opt_class(id object) { return (Class)SEND(object, "class"); }
BOOL objc_opt_isKindOfClass(id object, Class cls) { return (BOOL)(long)SEND(object, "isKindOfClass:", cls); }
BOOL objc_opt_respondsToSelector(id object, SEL sel) { return (BOOL)(long)SEND(object, "respondsToSelector:", sel); }

id objc_retainedObject(const void *pointer) { return (id)pointer; }
id objc_unretainedObject(const void *pointer) { return (id)pointer; }
const void *objc_unretainedPointer(id object) { return object; }

BOOL object_isClass(id object) { return object && class_isMetaClass(object_getClass(object)); }

Class *objc_copyClassList(unsigned *out)
{
    int room = objc_getClassList(NULL, 0) + 64;
    Class *list = malloc(((size_t)room + 1) * sizeof(Class));
    int count = list ? objc_getClassList(list, room) : 0;
    if (count > room) count = room;
    if (count) list[count] = NULL;
    else {
        free(list);
        list = NULL;
    }
    if (out) *out = (unsigned)count;
    return list;
}

/* "T@\"NSString\",&,N,V_name" is T = @"NSString", & = "", N = "", V = _name; a quoted name runs to its closing quote */
static const char *next_attribute(const char *text, const char **name, size_t *name_length, const char **value, size_t *length)
{
    if (!text || !*text) return NULL;
    if (*text == '"') {
        *name = ++text;
        while (*text && *text != '"') ++text;
        *name_length = (size_t)(text - *name);
        if (*text) ++text;
    } else {
        *name = text++;
        *name_length = 1;
    }
    *value = text;
    int quoted = 0;
    for (; *text && (quoted || *text != ','); ++text)
        if (*text == '"') quoted = !quoted;
    *length = (size_t)(text - *value);
    return *text ? text + 1 : text;
}

char *property_copyAttributeValue(objc_property_t property, const char *wanted)
{
    const char *text = property ? property_getAttributes(property) : NULL, *name, *value;
    size_t name_length, length;
    if (!wanted || !*wanted) return NULL;
    while ((text = next_attribute(text, &name, &name_length, &value, &length)))
        if (strlen(wanted) == name_length && !strncmp(name, wanted, name_length)) return strndup(value, length);
    return NULL;
}

attribute *property_copyAttributeList(objc_property_t property, unsigned *out)
{
    const char *all = property ? property_getAttributes(property) : NULL, *text = all, *name, *value;
    size_t name_length, length, count = 0, bytes = 0;
    while ((text = next_attribute(text, &name, &name_length, &value, &length))) ++count, bytes += name_length + length + 2;
    if (out) *out = (unsigned)count;
    if (!count) return NULL;
    attribute *list = calloc(1, (count + 1) * sizeof(*list) + bytes);
    char *rest = (char *)(list + count + 1);
    size_t k = 0;
    for (text = all; list && (text = next_attribute(text, &name, &name_length, &value, &length)); ++k) {
        list[k].name = memcpy(rest, name, name_length);
        rest += name_length + 1;
        list[k].value = memcpy(rest, value, length);
        rest += length + 1;
    }
    return list;
}

enum { USES_STRET = 1 << 29, SLOT = 32, PAGE = 4096 };

struct block {
    void *isa;
    int flags;
    int reserved;
    void *invoke;
};

static unsigned char *free_slots;

/* the method's (self, _cmd, ...) becomes the block's (block, self, ...) in place, so its other arguments stay put */
void *imp_implementationWithBlock(id object)
{
    struct block *block = _Block_copy(object);
    if (!block) return NULL;
    pthread_mutex_lock(&copy_lock);
    if (!free_slots) {
        unsigned char *page = mmap(NULL, PAGE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANON | MAP_PRIVATE, -1, 0);
        for (int k = 0; page != MAP_FAILED && k < PAGE / SLOT; ++k) {
            *(unsigned char **)(page + k * SLOT) = free_slots;
            free_slots = page + k * SLOT;
        }
    }
    unsigned char *slot = free_slots, *p = slot;
    if (slot) free_slots = *(unsigned char **)slot;
    pthread_mutex_unlock(&copy_lock);
    if (!slot) {
        _Block_release(block);
        return NULL;
    }
    unsigned char at = block->flags & USES_STRET ? 8 : 4;
    const unsigned char code[] = {0x8b, 0x44, 0x24, at, 0x89, 0x44, 0x24, (unsigned char)(at + 4), 0xb8};
    memcpy(p, code, sizeof(code));
    memcpy(p += sizeof(code), &block, 4);
    const unsigned char leave[] = {0x89, 0x44, 0x24, at, 0xff, 0x60, offsetof(struct block, invoke)};
    memcpy(p + 4, leave, sizeof(leave));
    return slot;
}

static int is_block_method(const unsigned char *code)
{
    return code && code[0] == 0x8b && code[1] == 0x44 && code[2] == 0x24 && code[4] == 0x89 && code[8] == 0xb8 &&
           code[13] == 0x89 && code[17] == 0xff && code[18] == 0x60;
}

id imp_getBlock(void *method)
{
    return is_block_method(method) ? *(id *)((char *)method + 9) : NULL;
}

BOOL imp_removeBlock(void *method)
{
    id block = imp_getBlock(method);
    if (!block) return 0;
    pthread_mutex_lock(&copy_lock);
    memset(method, 0, SLOT);
    *(unsigned char **)method = free_slots;
    free_slots = method;
    pthread_mutex_unlock(&copy_lock);
    _Block_release(block);
    return 1;
}
