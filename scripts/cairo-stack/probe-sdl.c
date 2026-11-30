/* probe-sdl.c: SDL2 or SDL3 of a cairo stack, for scripts/cairo-stack/check.sh
 * (docs/CairoStack.md).  It loads the library by its absolute path and links
 * nothing (the few declarations below are those of SDL 2.32's and SDL 3.4's
 * headers).
 *
 *   probe-sdl 2|3 <libSDL2 or libSDL3>
 *       sdl<n> <version> offscreen ok drivers <driver>,<driver>,...
 *   or  sdl<n> <version> FAIL <what>: <SDL_GetError()> drivers ...
 *
 * With the offscreen video driver (SDL_VIDEODRIVER / SDL_VIDEO_DRIVER, set here
 * unless the environment sets them), it creates a 64x32 window and a software
 * renderer, fills it red and reads the pixels back.  The drivers are those
 * SDL_GetNumVideoDrivers lists: the backends compiled in, which need no
 * display.  Linux and macOS (Windows takes SDL from MSYS2's packages).
 * Exit status: 0 ok, 1 a failure, 2 a usage or loading error.  C99, POSIX
 * dlopen. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>

static void *lib;
static void *need(const char *name)
{
    void *p = dlsym(lib, name);
    if (!p) { printf("missing %s\n", name); exit(2); }
    return p;
}
#define NEED(var, name) (*(void **)&(var) = need(name))

typedef void SDL_Window;
typedef void SDL_Renderer;
typedef void SDL_Surface;
typedef struct { uint8_t major, minor, patch; } SDL2_version;

static const char *(*get_error)(void);
static int (*num_drivers)(void);
static const char *(*driver)(int);

static void drivers(char *out, size_t n)
{
    int i, count = num_drivers();
    out[0] = 0;
    for (i = 0; i < count; i++) {
        const char *d = driver(i);
        if (strlen(out) + strlen(d ? d : "?") + 2 >= n) break;
        if (i) strcat(out, ",");
        strcat(out, d ? d : "?");
    }
}

static int sdl2(void)
{
    void (*get_version)(SDL2_version *);
    int (*init)(uint32_t);
    void (*quit)(void);
    SDL_Window *(*create_window)(const char *, int, int, int, int, uint32_t);
    void (*destroy_window)(SDL_Window *);
    SDL_Renderer *(*create_renderer)(SDL_Window *, int, uint32_t);
    void (*destroy_renderer)(SDL_Renderer *);
    int (*set_color)(SDL_Renderer *, uint8_t, uint8_t, uint8_t, uint8_t);
    int (*clear)(SDL_Renderer *);
    int (*read_pixels)(SDL_Renderer *, const void *, uint32_t, void *, int);
    SDL2_version v;
    SDL_Window *w;
    SDL_Renderer *r;
    static uint32_t px[64 * 32];
    char list[512];
    const char *fail = NULL;

    NEED(get_version, "SDL_GetVersion");
    NEED(init, "SDL_Init");
    NEED(quit, "SDL_Quit");
    NEED(create_window, "SDL_CreateWindow");
    NEED(destroy_window, "SDL_DestroyWindow");
    NEED(create_renderer, "SDL_CreateRenderer");
    NEED(destroy_renderer, "SDL_DestroyRenderer");
    NEED(set_color, "SDL_SetRenderDrawColor");
    NEED(clear, "SDL_RenderClear");
    NEED(read_pixels, "SDL_RenderReadPixels");
    get_version(&v);
    drivers(list, sizeof list);
    if (init(0x00000020u) != 0) fail = "SDL_Init(SDL_INIT_VIDEO)";              /* SDL_INIT_VIDEO */
    else if (!(w = create_window("check.sh", 0, 0, 64, 32, 0x00000008u)))   /* SDL_WINDOW_HIDDEN */
        fail = "SDL_CreateWindow";
    else if (!(r = create_renderer(w, -1, 0x00000001u)))                    /* SDL_RENDERER_SOFTWARE */
        fail = "SDL_CreateRenderer (software)";
    else {
        memset(px, 0, sizeof px);
        if (set_color(r, 255, 0, 0, 255) != 0 || clear(r) != 0) fail = "SDL_RenderClear";
        else if (read_pixels(r, NULL, 0x16362004u, px, 64 * 4) != 0)         /* SDL_PIXELFORMAT_ARGB8888 */
            fail = "SDL_RenderReadPixels";
        else if (px[0] != 0xFFFF0000u || px[64 * 32 - 1] != 0xFFFF0000u) {
            static char b[96];
            snprintf(b, sizeof b, "pixels 0x%08x 0x%08x, not red", (unsigned)px[0], (unsigned)px[64 * 32 - 1]);
            fail = b;
        }
        destroy_renderer(r);
        destroy_window(w);
    }
    if (fail) printf("sdl2 %d.%d.%d FAIL %s: %s drivers %s\n", v.major, v.minor, v.patch, fail, get_error(), list);
    else printf("sdl2 %d.%d.%d offscreen ok drivers %s\n", v.major, v.minor, v.patch, list);
    quit();
    return fail ? 1 : 0;
}

static int sdl3(void)
{
    int (*get_version)(void);
    int (*init)(uint32_t);           /* bool */
    void (*quit)(void);
    SDL_Window *(*create_window)(const char *, int, int, uint64_t);
    void (*destroy_window)(SDL_Window *);
    SDL_Renderer *(*create_renderer)(SDL_Window *, const char *);
    void (*destroy_renderer)(SDL_Renderer *);
    int (*set_color)(SDL_Renderer *, uint8_t, uint8_t, uint8_t, uint8_t);
    int (*clear)(SDL_Renderer *);
    SDL_Surface *(*read_pixels)(SDL_Renderer *, const void *);
    int (*read_pixel)(SDL_Surface *, int, int, uint8_t *, uint8_t *, uint8_t *, uint8_t *);
    void (*destroy_surface)(SDL_Surface *);
    SDL_Window *w;
    SDL_Renderer *r;
    SDL_Surface *s;
    char list[512];
    const char *fail = NULL;
    int v;

    NEED(get_version, "SDL_GetVersion");
    NEED(init, "SDL_Init");
    NEED(quit, "SDL_Quit");
    NEED(create_window, "SDL_CreateWindow");
    NEED(destroy_window, "SDL_DestroyWindow");
    NEED(create_renderer, "SDL_CreateRenderer");
    NEED(destroy_renderer, "SDL_DestroyRenderer");
    NEED(set_color, "SDL_SetRenderDrawColor");
    NEED(clear, "SDL_RenderClear");
    NEED(read_pixels, "SDL_RenderReadPixels");
    NEED(read_pixel, "SDL_ReadSurfacePixel");
    NEED(destroy_surface, "SDL_DestroySurface");
    v = get_version();
    drivers(list, sizeof list);
    /* the functions answer a C bool: only its low byte is defined */
    if (!(init(0x00000020u) & 0xff)) fail = "SDL_Init(SDL_INIT_VIDEO)";
    else if (!(w = create_window("check.sh", 64, 32, 0x0000000000000008ull)))   /* SDL_WINDOW_HIDDEN */
        fail = "SDL_CreateWindow";
    else if (!(r = create_renderer(w, "software")))
        fail = "SDL_CreateRenderer (software)";
    else {
        if (!(set_color(r, 255, 0, 0, 255) & 0xff) || !(clear(r) & 0xff)) fail = "SDL_RenderClear";
        else if (!(s = read_pixels(r, NULL))) fail = "SDL_RenderReadPixels";
        else {
            uint8_t cr = 0, cg = 0, cb = 0, ca = 0, dr = 0, dg = 0, db = 0, da = 0;
            if (!(read_pixel(s, 0, 0, &cr, &cg, &cb, &ca) & 0xff) || !(read_pixel(s, 63, 31, &dr, &dg, &db, &da) & 0xff))
                fail = "SDL_ReadSurfacePixel";
            else if (cr != 255 || cg != 0 || cb != 0 || dr != 255 || dg != 0 || db != 0) {
                static char b[96];
                snprintf(b, sizeof b, "pixels %d,%d,%d %d,%d,%d, not red", cr, cg, cb, dr, dg, db);
                fail = b;
            }
            destroy_surface(s);
        }
        destroy_renderer(r);
        destroy_window(w);
    }
    if (fail) printf("sdl3 %d.%d.%d FAIL %s: %s drivers %s\n", v / 1000000, v / 1000 % 1000, v % 1000, fail, get_error(), list);
    else printf("sdl3 %d.%d.%d offscreen ok drivers %s\n", v / 1000000, v / 1000 % 1000, v % 1000, list);
    quit();
    return fail ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc != 3 || (strcmp(argv[1], "2") && strcmp(argv[1], "3"))) {
        fprintf(stderr, "usage: probe-sdl 2|3 <library>\n");
        return 2;
    }
    if (!getenv("SDL_VIDEODRIVER")) setenv("SDL_VIDEODRIVER", "offscreen", 1);
    if (!getenv("SDL_VIDEO_DRIVER")) setenv("SDL_VIDEO_DRIVER", "offscreen", 1);
    lib = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { printf("load %s: %s\n", argv[2], dlerror()); return 2; }
    NEED(get_error, "SDL_GetError");
    NEED(num_drivers, "SDL_GetNumVideoDrivers");
    NEED(driver, "SDL_GetVideoDriver");
    return argv[1][0] == '2' ? sdl2() : sdl3();
}
