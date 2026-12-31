// sdk: 10.6
// framework: JavaScriptCore
// framework: CoreFoundation
#include <CoreFoundation/CoreFoundation.h>
#include <JavaScriptCore/JavaScriptCore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !__LP64__
bool JSValueIsArray(JSContextRef js, JSValueRef value), JSValueIsDate(JSContextRef js, JSValueRef value);
JSGlobalContextRef JSContextGetGlobalContext(JSContextRef js);
JSStringRef JSGlobalContextCopyName(JSGlobalContextRef js);
void JSGlobalContextSetName(JSGlobalContextRef js, JSStringRef name);
#endif

static JSGlobalContextRef js;
static int finalized;

static JSStringRef text(const char *s) { return JSStringCreateWithUTF8CString(s); }

static const char *utf8(JSStringRef s)
{
    static char buffers[4][300];
    static int next;
    char *b = buffers[next++ % 4];
    strcpy(b, "(none)");
    if (s) JSStringGetUTF8CString(s, b, sizeof(buffers[0]));
    return b;
}

static const char *show(JSValueRef v)
{
    if (!v) return "(null)";
    JSStringRef s = JSValueToStringCopy(js, v, NULL);
    const char *b = utf8(s);
    if (s) JSStringRelease(s);
    return b;
}

static JSValueRef run(const char *script)
{
    JSStringRef s = text(script);
    JSValueRef exception = NULL, v = JSEvaluateScript(js, s, NULL, NULL, 1, &exception);
    JSStringRelease(s);
    if (exception) printf("[%s] ", show(exception));
    return v;
}

static void set(JSObjectRef o, const char *name, JSValueRef v, JSPropertyAttributes attributes)
{
    JSStringRef s = text(name);
    JSObjectSetProperty(js, o, s, v, attributes, NULL);
    JSStringRelease(s);
}

static JSValueRef get(JSObjectRef o, const char *name)
{
    JSStringRef s = text(name);
    JSValueRef v = JSObjectGetProperty(js, o, s, NULL);
    JSStringRelease(s);
    return v;
}

static JSValueRef add(JSContextRef c, JSObjectRef f, JSObjectRef this, size_t n, const JSValueRef v[], JSValueRef *exception)
{
    double sum = 0;
    for (size_t k = 0; k < n; ++k) sum += JSValueToNumber(c, v[k], NULL);
    if (n == 0) {
        *exception = JSValueMakeString(c, text("nothing to add"));
        return NULL;
    }
    return JSValueMakeNumber(c, sum);
}

typedef struct {
    int width, height;
} box;

static void box_initialize(JSContextRef c, JSObjectRef o) { printf("initialize %d\n", JSObjectGetPrivate(o) != NULL); }

static void box_finalize(JSObjectRef o)
{
    free(JSObjectGetPrivate(o));
    ++finalized;
}

static JSValueRef box_width(JSContextRef c, JSObjectRef o, JSStringRef name, JSValueRef *exception)
{
    return JSValueMakeNumber(c, ((box *)JSObjectGetPrivate(o))->width);
}

static bool box_set_width(JSContextRef c, JSObjectRef o, JSStringRef name, JSValueRef v, JSValueRef *exception)
{
    ((box *)JSObjectGetPrivate(o))->width = (int)JSValueToNumber(c, v, exception);
    return true;
}

static JSValueRef box_area(JSContextRef c, JSObjectRef f, JSObjectRef this, size_t n, const JSValueRef v[], JSValueRef *exception)
{
    box *b = JSObjectGetPrivate(this);
    return JSValueMakeNumber(c, b ? b->width * b->height : -1);
}

static bool box_has(JSContextRef c, JSObjectRef o, JSStringRef name) { return JSStringIsEqualToUTF8CString(name, "magic"); }

static JSValueRef box_get(JSContextRef c, JSObjectRef o, JSStringRef name, JSValueRef *exception)
{
    if (JSStringIsEqualToUTF8CString(name, "magic")) return JSValueMakeString(c, name);
    if (JSStringIsEqualToUTF8CString(name, "broken")) *exception = JSValueMakeNumber(c, 13);
    return NULL;
}

static bool box_delete(JSContextRef c, JSObjectRef o, JSStringRef name, JSValueRef *exception)
{
    printf("delete %s\n", utf8(name));
    return JSStringIsEqualToUTF8CString(name, "magic");
}

static void box_names(JSContextRef c, JSObjectRef o, JSPropertyNameAccumulatorRef names)
{
    JSStringRef s = text("magic");
    JSPropertyNameAccumulatorAddName(names, s);
    JSStringRelease(s);
}

static JSValueRef box_convert(JSContextRef c, JSObjectRef o, JSType type, JSValueRef *exception)
{
    return type == kJSTypeNumber ? JSValueMakeNumber(c, 42) : JSValueMakeString(c, text("a box"));
}

static bool box_instance(JSContextRef c, JSObjectRef o, JSValueRef v, JSValueRef *exception) { return JSValueIsNumber(c, v); }

static JSClassRef box_class;

static JSObjectRef box_new(JSContextRef c, JSObjectRef constructor, size_t n, const JSValueRef v[], JSValueRef *exception)
{
    box *b = malloc(sizeof(*b));
    b->width = n > 0 ? (int)JSValueToNumber(c, v[0], NULL) : 1;
    b->height = n > 1 ? (int)JSValueToNumber(c, v[1], NULL) : 1;
    return JSObjectMake(c, box_class, b);
}

static JSValueRef box_call(JSContextRef c, JSObjectRef f, JSObjectRef this, size_t n, const JSValueRef v[], JSValueRef *exception)
{
    return JSValueMakeNumber(c, 1000 + n);
}

int main(void)
{
    JSContextGroupRef group = JSContextGroupCreate();
    js = JSGlobalContextCreateInGroup(group, NULL);
    printf("context %d group %d\n", js != NULL, JSContextGetGroup(js) == group);
    JSObjectRef global = JSContextGetGlobalObject(js);
    printf("global %d\n", global == JSContextGetGlobalObject(js));

    printf("values %s %s %s", show(run("1 + 2.5")), show(run("'a' + 'b'")), show(run("undefined")));
    printf(" %s %s %s\n", show(run("null")), show(run("[1, 2, 3]")), show(run("true")));
    const char *kinds[] = {"undefined", "null", "false", "7", "'x'", "({})"};
    for (int k = 0; k < 6; ++k) {
        char script[40];
        snprintf(script, sizeof(script), "%s", kinds[k]);
        JSValueRef v = run(script);
        printf("type %d: %d%d%d%d%d%d to %d %g\n", JSValueGetType(js, v), JSValueIsUndefined(js, v), JSValueIsNull(js, v), JSValueIsBoolean(js, v),
               JSValueIsNumber(js, v), JSValueIsString(js, v), JSValueIsObject(js, v), JSValueToBoolean(js, v), JSValueToNumber(js, v, NULL));
    }
    JSValueRef one = JSValueMakeNumber(js, 1), one_text = JSValueMakeString(js, text("1"));
    printf("equal %d strict %d %d\n", JSValueIsEqual(js, one, one_text, NULL), JSValueIsStrictEqual(js, one, one_text), JSValueIsStrictEqual(js, one, JSValueMakeNumber(js, 1)));
    printf("made %s %s %s %s\n", show(JSValueMakeUndefined(js)), show(JSValueMakeNull(js)), show(JSValueMakeBoolean(js, true)), show(JSValueMakeNumber(js, -0.125)));

    printf("array %d %d date %d %d\n", JSValueIsArray(js, run("[1]")), JSValueIsArray(js, run("({})")), JSValueIsDate(js, run("new Date(0)")), JSValueIsDate(js, one));
    printf("global context %d, no name %d", JSContextGetGlobalContext(js) == js, JSGlobalContextCopyName(js) == NULL);
    JSStringRef called = text("called this");
    JSGlobalContextSetName(js, called);
    JSStringRef back = JSGlobalContextCopyName(js);
    printf(", then %d\n", JSStringIsEqual(back, called));
    JSStringRelease(called);
    JSStringRelease(back);

    JSValueRef exception = NULL;
    JSStringRef bad = text("var = 5"), url = text("http://example.com/a.js"), good = text("this.name + 1"), name = text("add");
    printf("syntax %d", JSCheckScriptSyntax(js, bad, url, 3, &exception));
    printf(" %d line %s", exception != NULL, exception ? show(get((JSObjectRef)exception, "line")) : "");
    printf(" and %d\n", JSCheckScriptSyntax(js, good, NULL, 1, NULL));
    exception = NULL;
    JSValueRef thrown = JSEvaluateScript(js, bad, NULL, url, 3, &exception);
    printf("evaluate %d %d %s\n", thrown != NULL, exception != NULL && JSValueIsObject(js, exception), show(get((JSObjectRef)exception, "name")));
    run("throw 'thrown'");
    printf("\n");

    JSObjectRef object = JSObjectMake(js, NULL, NULL);
    set(object, "name", JSValueMakeNumber(js, 5), kJSPropertyAttributeNone);
    set(object, "fixed", JSValueMakeNumber(js, 6), kJSPropertyAttributeReadOnly | kJSPropertyAttributeDontDelete);
    set(object, "hidden", JSValueMakeNumber(js, 7), kJSPropertyAttributeDontEnum);
    printf("this %s\n", show(JSEvaluateScript(js, good, object, NULL, 1, NULL)));
    set(global, "object", object, kJSPropertyAttributeNone);
    printf("same object %d\n", (JSObjectRef)run("object.fixed = 9; object") == object);
    JSStringRef fixed = text("fixed"), nothing = text("nothing");
    printf("fixed %s has %d %d delete %d %d\n", show(get(object, "fixed")), JSObjectHasProperty(js, object, fixed), JSObjectHasProperty(js, object, nothing),
           JSObjectDeleteProperty(js, object, fixed, NULL), JSObjectDeleteProperty(js, object, nothing, NULL));
    JSPropertyNameArrayRef names = JSObjectCopyPropertyNames(js, object);
    JSPropertyNameArrayRetain(names);
    JSPropertyNameArrayRelease(names);
    printf("%d names", (int)JSPropertyNameArrayGetCount(names));
    for (size_t k = 0; k < JSPropertyNameArrayGetCount(names); ++k) printf(" %s", utf8(JSPropertyNameArrayGetNameAtIndex(names, k)));
    JSPropertyNameArrayRelease(names);
    printf("\nprivate %d %d\n", JSObjectSetPrivate(object, &js), JSObjectGetPrivate(object) != NULL);

    JSObjectRef function = JSObjectMakeFunctionWithCallback(js, name, add);
    set(global, "add", function, kJSPropertyAttributeNone);
    printf("function %d %d calls %s", JSObjectIsFunction(js, function), JSObjectIsFunction(js, object), show(run("add(1, 2, 3.5) + add(10)")));
    printf(" named %s\n", show(run("add.name")));
    printf("caught %s\n", show(run("var r; try { add() } catch (e) { r = 'caught ' + e } r")));
    JSValueRef arguments[] = {JSValueMakeNumber(js, 20), JSValueMakeNumber(js, 22)};
    printf("called %s", show(JSObjectCallAsFunction(js, function, NULL, 2, arguments, NULL)));
    exception = NULL;
    JSValueRef none = JSObjectCallAsFunction(js, function, NULL, 0, NULL, &exception);
    printf(" fails %d %s\n", none != NULL, show(exception));
    JSStringRef parameters[] = {text("a"), text("b")}, body = text("return a * b");
    JSObjectRef times = JSObjectMakeFunction(js, name, 2, parameters, body, NULL, 1, NULL);
    printf("times %s", show(JSObjectCallAsFunction(js, times, NULL, 2, arguments, NULL)));
    exception = NULL;
    printf(" broken %d", JSObjectMakeFunction(js, name, 0, NULL, bad, NULL, 1, &exception) != NULL);
    printf(" %d\n", exception != NULL);

    JSObjectRef array = JSObjectMakeArray(js, 2, arguments, NULL);
    JSObjectSetPropertyAtIndex(js, array, 3, one_text, NULL);
    printf("array %s %s\n", show(array), show(JSObjectGetPropertyAtIndex(js, array, 1, NULL)));
    JSValueRef when[] = {JSValueMakeNumber(js, 86400000)}, message[] = {JSValueMakeString(js, text("oops"))}, pattern[] = {JSValueMakeString(js, text("b+")), JSValueMakeString(js, text("i"))};
    printf("date %g error %s", JSValueToNumber(js, JSObjectMakeDate(js, 1, when, NULL), NULL), show(JSObjectMakeError(js, 1, message, NULL)));
    printf(" pattern %s\n", show(JSObjectMakeRegExp(js, 2, pattern, NULL)));
    JSObjectRef array_type = (JSObjectRef)get(global, "Array");
    printf("instance %d %d constructor %d %d", JSValueIsInstanceOfConstructor(js, array, array_type, NULL), JSValueIsInstanceOfConstructor(js, object, array_type, NULL),
           JSObjectIsConstructor(js, array_type), JSObjectIsConstructor(js, object));
    printf(" makes %s\n", show(JSObjectCallAsConstructor(js, array_type, 2, arguments, NULL)));
    printf("prototype %d", JSObjectGetPrototype(js, array) == get(array_type, "prototype"));
    JSObjectSetPrototype(js, object, array);
    printf(" %d %s\n", JSObjectGetPrototype(js, object) == array, show(get(object, "length")));

    JSClassDefinition d = kJSClassDefinitionEmpty;
    static const JSStaticValue fields[] = {{"width", box_width, box_set_width, kJSPropertyAttributeDontDelete}, {0, 0, 0, 0}};
    static const JSStaticFunction methods[] = {{"area", box_area, kJSPropertyAttributeReadOnly}, {0, 0, 0}};
    d.className = "Box";
    d.staticValues = fields;
    d.staticFunctions = methods;
    d.initialize = box_initialize;
    d.finalize = box_finalize;
    d.hasProperty = box_has;
    d.getProperty = box_get;
    d.deleteProperty = box_delete;
    d.getPropertyNames = box_names;
    d.convertToType = box_convert;
    d.hasInstance = box_instance;
    d.callAsFunction = box_call;
    box_class = JSClassCreate(&d);
    JSClassRelease(JSClassRetain(box_class));
    set(global, "Box", JSObjectMakeConstructor(js, box_class, box_new), kJSPropertyAttributeNone);
    printf("box %s\n", show(run("var b = new Box(3, 4); b.width + ' ' + b.area() + ' ' + (b.width = 5) + ' ' + b.area()")));
    printf("%s %s", show(run("b.magic")), show(run("'magic' in b")));
    printf(" %s", show(run("'nope' in b")));
    printf(" %s\n", show(run("try { b.broken } catch (e) { 'caught ' + e }")));
    printf("%s\n", show(run("delete b.magic")));
    printf("%s\n", show(run("var l = []; for (var k in b) l.push(k); l.sort().join()")));
    printf("%s %s", show(run("b + 1")), show(run("String(b)")));
    printf(" %s %s\n", show(run("5 instanceof b")), show(run("b(1, 2)")));
    JSObjectRef b = (JSObjectRef)run("b");
    printf("of class %d %d private %d\n", JSValueIsObjectOfClass(js, b, box_class), JSValueIsObjectOfClass(js, object, box_class), ((box *)JSObjectGetPrivate(b))->width);
    JSClassDefinition child = kJSClassDefinitionEmpty;
    child.className = "Child";
    child.parentClass = box_class;
    JSClassRef child_class = JSClassCreate(&child);
    box *inside = malloc(sizeof(*inside));
    inside->width = 6, inside->height = 7;
    set(global, "child", JSObjectMake(js, child_class, inside), kJSPropertyAttributeNone);
    printf("child %s\n", show(run("child.area()")));

    JSStringRef json = text("{\"a\": [1, 2], \"b\": \"c\"}"), wrong = text("{a");
    JSValueRef parsed = JSValueMakeFromJSONString(js, json);
    printf("json %s", parsed ? show(get((JSObjectRef)parsed, "a")) : "none");
    printf(" %d %s", JSValueMakeFromJSONString(js, wrong) != NULL, utf8(JSValueCreateJSONString(js, parsed, 0, NULL)));
    printf(" %s\n", utf8(JSValueCreateJSONString(js, get((JSObjectRef)parsed, "a"), 1, NULL)));

    static const JSChar wide[] = {'h', 0xe9, 0x20ac};
    JSStringRef w = JSStringCreateWithCharacters(wide, 3), same = JSStringCreateWithCFString(CFSTR("abc")), abc = text("abc");
    char small[4] = "zzz";
    printf("string %d %d %d %s", (int)JSStringGetLength(w), !memcmp(JSStringGetCharactersPtr(w), wide, 6), JSStringGetMaximumUTF8CStringSize(w) >= 7, utf8(w));
    printf(" cut %d", (int)JSStringGetUTF8CString(w, small, 4));
    printf(" [%s] equal %d %d\n", small, JSStringIsEqual(same, abc), JSStringIsEqual(same, w));
    CFStringRef cf = JSStringCopyCFString(NULL, w);
    printf("cf %d %x\n", (int)CFStringGetLength(cf), CFStringGetCharacterAtIndex(cf, 2));

    JSValueRef kept = run("({kept: 'yes'})");
    JSValueProtect(js, kept);
    JSObjectRef on_stack = (JSObjectRef)run("({kept: 'also'})");
    double total = 0;
    for (int k = 0; k < 20000; ++k) {
        total += JSValueToNumber(js, JSValueMakeNumber(js, k + 0.5), NULL);
        JSObjectMake(js, NULL, NULL);
        if (k % 5000 == 0) JSGarbageCollect(js);
    }
    printf("total %.0f %s %s\n", total, show(get((JSObjectRef)kept, "kept")), show(get(on_stack, "kept")));
    JSValueUnprotect(js, kept);
    printf("the object in the script %s\n", show(get(object, "name")));

    JSClassDefinition counted = kJSClassDefinitionEmpty;
    counted.finalize = box_finalize;
    JSClassRef counted_class = JSClassCreate(&counted);
    finalized = 0;
    for (int k = 0; k < 3000; ++k) JSObjectMake(js, counted_class, malloc(8));
    for (int k = 0; k < 3; ++k) JSGarbageCollect(js);
    printf("right after a collection %d\n", finalized > 1500);
    for (int k = 0; k < 200000; ++k) JSObjectMake(js, counted_class, malloc(8));
    printf("finalized as more are made %d\n", finalized > 10000);

    JSGlobalContextRef other = JSGlobalContextCreateInGroup(group, box_class);
    printf("another context %d\n", JSContextGetGroup(other) == group);
    JSGlobalContextRelease(other);
    JSGlobalContextRelease(JSGlobalContextRetain(js));
    JSGlobalContextRelease(js);
    JSContextGroupRelease(group);
    printf("done\n");
    return 0;
}
