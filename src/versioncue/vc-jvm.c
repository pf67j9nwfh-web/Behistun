/* vc-jvm.c - the JNI_CreateJavaVM Version Cue's PowerPC launcher loads: starts PowerPC Java 5's client VM from
   Behistun's root ($BEHISTUN_ROOT, else /Library/Behistun) with the ExplicitNullChecks agent added, so the
   server's Java code gets its NullPointerExceptions without relying on memory-fault delivery. */
#include <jni.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

/* Starts Java 5 with options of ours added: interpreter only, without windows, and with the agent that adds missing
   null checks. */
JNIEXPORT jint JNICALL JNI_CreateJavaVM(JavaVM **vm, void **env, void *raw) {
    const char *root = getenv("BEHISTUN_ROOT");
    if (!root) root = "/Library/Behistun";
    char library[2048], agent[2048];
    snprintf(library, sizeof library,
        "%s/System/Library/Frameworks/JavaVM.framework/Versions/1.5.0/Libraries/libclient.dylib", root);
    void *handle = dlopen(library, RTLD_NOW | RTLD_GLOBAL);
    if (!handle) {
        fprintf(stderr, "vc-jvm: %s\n", dlerror());
        return JNI_ERR;
    }
    jint (*create)(JavaVM **, void **, void *) = dlsym(handle, "JNI_CreateJavaVM");
    if (!create) create = dlsym(handle, "JNI_CreateJavaVM_Impl");
    if (!create) {
        fprintf(stderr, "vc-jvm: no JNI entry: %s\n", dlerror());
        return JNI_ERR;
    }
    JavaVMInitArgs args = *(JavaVMInitArgs *)raw;
    JavaVMOption *options = calloc(args.nOptions + 3, sizeof *options);
    if (!options) return JNI_ENOMEM;
    memcpy(options, args.options, args.nOptions * sizeof *options);
    options[args.nOptions++].optionString = "-Xint";
    snprintf(agent, sizeof agent, "-javaagent:%s",
        getenv("VC_NULLAGENT") ? getenv("VC_NULLAGENT") : "/Library/Behistun/versioncue/nullchecks.jar");
    options[args.nOptions++].optionString = agent;
    options[args.nOptions++].optionString = "-Djava.awt.headless=true";
    args.options = options;
    fprintf(stderr, "vc-jvm: starting exported PPC Java 5 in interpreter mode\n");
    jint result = create(vm, env, &args);
    free(options);
    return result;
}
