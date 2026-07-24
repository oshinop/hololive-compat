struct objc_object;
struct objc_selector;
struct objc_class;

typedef struct objc_object *id;
typedef struct objc_selector *SEL;
typedef struct objc_class *Class;
typedef void (*IMP)(void);

extern SEL sel_registerName(const char *name);
extern Class objc_getClass(const char *name);
extern signed char class_addMethod(Class classObject, SEL name,
                                   IMP implementation, const char *types);

static void HoloCompatNoOperation(id receiver, SEL selector) {
    (void)receiver;
    (void)selector;
}

static double HoloCompatStandardEDRHeadroom(id receiver, SEL selector) {
    (void)receiver;
    (void)selector;
    return 1.0;
}

static signed char HoloCompatFalse(id receiver, SEL selector) {
    (void)receiver;
    (void)selector;
    return 0;
}

static void HoloCompatIgnoreBoolean(id receiver, SEL selector,
                                    signed char value) {
    (void)receiver;
    (void)selector;
    (void)value;
}

static void HoloCompatAddMethod(const char *className, const char *selectorName,
                                IMP implementation, const char *types) {
    Class classObject = objc_getClass(className);
    if (classObject != (Class)0) {
        (void)class_addMethod(classObject, sel_registerName(selectorName),
                              implementation, types);
    }
}

static void HoloCompatInstallUIKitCompatibility(void) {
    HoloCompatAddMethod("UIViewController",
                        "setNeedsUpdateOfSupportedInterfaceOrientations",
                        (IMP)HoloCompatNoOperation, "v16@0:8");
    HoloCompatAddMethod("UIViewController", "updateSupportedOrientations",
                        (IMP)HoloCompatNoOperation, "v16@0:8");
    HoloCompatAddMethod("UIScreen", "currentEDRHeadroom",
                        (IMP)HoloCompatStandardEDRHeadroom, "d16@0:8");
    HoloCompatAddMethod("UIScreen", "potentialEDRHeadroom",
                        (IMP)HoloCompatStandardEDRHeadroom, "d16@0:8");
    HoloCompatAddMethod("CAMetalLayer", "wantsExtendedDynamicRangeContent",
                        (IMP)HoloCompatFalse, "B16@0:8");
    HoloCompatAddMethod("CAMetalLayer", "setWantsExtendedDynamicRangeContent:",
                        (IMP)HoloCompatIgnoreBoolean, "v20@0:8B16");
}


__attribute__((constructor))
static void HoloCompatInstallRuntimeCompatibility(void) {
    HoloCompatInstallUIKitCompatibility();
}
