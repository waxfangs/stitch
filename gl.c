/* STITCH - finds the OpenGL ES functions at start-up */
#include <dlfcn.h>
#include "glmini.h"

#define GL_DEF(ret, name, args) PFN_##name p_##name;
GL_FUNCS(GL_DEF)
#undef GL_DEF

const char *gl_load(void *(*getproc)(const char *))
{
    static const char *libs[] = { "libGLESv2.so.2", "libGLESv2.so", NULL };
    void *lib = NULL;
    for (int i = 0; libs[i] && !lib; i++) lib = dlopen(libs[i], RTLD_NOW | RTLD_GLOBAL);
#define GL_GET(ret, name, args) \
    p_##name = (PFN_##name)(lib ? dlsym(lib, #name) : NULL); \
    if (!p_##name && getproc) p_##name = (PFN_##name)getproc(#name); \
    if (!p_##name) return #name;
    GL_FUNCS(GL_GET)
#undef GL_GET
    return NULL;
}
