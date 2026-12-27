/* AAPlugin_stage0.cpp — Stage-0 loader-validation plugin for BMW NBT EVO (HmiMain3D).
 *
 * Follows nbt-evo-toolkit/capabilities/plugins/docs/08-building-and-deploying.md §6:
 * Always prove discovery + dlopen() + 24-byte pluginAppInfo acceptance with ZERO UI
 * or child-process logic before deploying the full Android Auto plugin.
 *
 * Verify over SSH after restarting HmiMain3D:
 *   ls -l /tmp/aaplugin_loaded   # rung 1: .so discovered & dlopen'd
 *   ls -l /tmp/aaplugin_created  # rung 2: pluginAppInfo accepted & create() called
 *   sloginfo | grep -i aap       # rung 3: framework integration messages
 */
#include "nbtevo_sdk.h"
#include <cstdio>
#include <ctime>
#include <unistd.h>

static void write_marker(const char* path, const char* what) {
    FILE* f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s pid=%d time=%ld\n", what, (int)getpid(), (long)time(0));
        fclose(f);
    }
}

__attribute__((constructor))
static void aa_stage0_on_load(void) {
    write_marker("/tmp/aaplugin_loaded", "libAAPlugin.so stage0 dlopened");
}

static bmw::PluginApp* aa_stage0_create(bmw::IDispatcher& disp, const char* name,
                                        const bmw::Bundle& cfg, const bmw::Bundle& res) {
    write_marker("/tmp/aaplugin_created", "AAPlugin stage0 create() called");
    bmw::RHMIInterfaceVersion rhmi;
    rhmi.value = 1u;
    return new bmw::PluginApp(disp, bmw::BasicString<char>(name), 1u, 0u, rhmi, cfg, res);
}

static void aa_stage0_destroy(bmw::PluginApp* app) {
    write_marker("/tmp/aaplugin_destroyed", "AAPlugin stage0 destroy() called");
    delete app;
}

extern "C" {
PluginAppInfo pluginAppInfo = {
    1u,
    "AAPlugin",
    "nbtevo-aa",
    1u,
    aa_stage0_create,
    aa_stage0_destroy
};
}
