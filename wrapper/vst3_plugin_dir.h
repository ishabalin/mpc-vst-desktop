/* Where is this plugin binary? vst3_plugin_dir() fills buf with the directory of the module that holds this code, no
 * trailing slash, and returns 1 (0 and "" if it can't tell). vst3_wrap.c uses it for MODULE_SUBDIR, vst3_editor.c for
 * ../Resources/skin.
 *
 * macOS: dladdr() on this function's address; dli_fname is <name>.vst3/Contents/MacOS/<name>. mpc-vst-plugins'
 * plugin_dir.h reads /proc/self/maps, which macOS lacks (it avoids dladdr only for glibc < 2.34 on MPC OS, which
 * doesn't apply here). Elsewhere (Linux, Windows): mpc_plugin_dir() from plugin_dir.h. Header-only, static inline. */
#ifndef VST3_PLUGIN_DIR_H
#define VST3_PLUGIN_DIR_H

#include "plugin_dir.h"   /* mpc_dirname_of(); defines _GNU_SOURCE if nothing did */

#ifdef __APPLE__
#include <dlfcn.h>

static inline int vst3_plugin_dir(char *buf, size_t n) {
    if (n) buf[0] = 0;
    if (!n) return 0;
    Dl_info info;
    if (!dladdr((const void *)&vst3_plugin_dir, &info) || !info.dli_fname) return 0;
    return mpc_dirname_of(info.dli_fname, buf, n);
}
#else
static inline int vst3_plugin_dir(char *buf, size_t n) { return mpc_plugin_dir(buf, n); }
#endif

#endif
