#define _WIN32_WINNT 0x0a00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef ULONG DHGLRC;
typedef struct _GLCLTPROCTABLE *PGLCLTPROCTABLE;
typedef VOID (APIENTRY *PFN_SETPROCTABLE)(PGLCLTPROCTABLE);
typedef struct _PRESENTBUFFERS *LPPRESENTBUFFERS;

#if defined(_M_ARM64EC) || defined(__arm64ec__) || defined(_M_AMD64) || defined(__x86_64__)
#define TARGET_DLL L"dby_ogl_x64.dll"
#else
#define TARGET_DLL L"dby_ogl_arm64.dll"
#endif

static INIT_ONCE g_once = INIT_ONCE_STATIC_INIT;

#define ICD(X, V) \
   X(BOOL, DrvCopyContext, (DHGLRC a, DHGLRC b, UINT mask), (a, b, mask)) \
   X(DHGLRC, DrvCreateContext, (HDC dc), (dc)) \
   X(DHGLRC, DrvCreateLayerContext, (HDC dc, INT layer), (dc, layer)) \
   X(BOOL, DrvDeleteContext, (DHGLRC rc), (rc)) \
   X(BOOL, DrvDescribeLayerPlane, (HDC dc, INT pf, INT layer, UINT size, LPLAYERPLANEDESCRIPTOR p), (dc, pf, layer, size, p)) \
   X(LONG, DrvDescribePixelFormat, (HDC dc, INT pf, ULONG size, PIXELFORMATDESCRIPTOR *p), (dc, pf, size, p)) \
   X(INT, DrvGetLayerPaletteEntries, (HDC dc, INT layer, INT start, INT n, COLORREF *p), (dc, layer, start, n, p)) \
   X(PROC, DrvGetProcAddress, (LPCSTR name), (name)) \
   X(BOOL, DrvPresentBuffers, (HDC dc, LPPRESENTBUFFERS p), (dc, p)) \
   X(BOOL, DrvRealizeLayerPalette, (HDC dc, INT layer, BOOL enable), (dc, layer, enable)) \
   X(BOOL, DrvReleaseContext, (DHGLRC rc), (rc)) \
   V(VOID, DrvSetCallbackProcs, (INT n, PROC *p), (n, p)) \
   X(PGLCLTPROCTABLE, DrvSetContext, (HDC dc, DHGLRC rc, PFN_SETPROCTABLE set), (dc, rc, set)) \
   X(INT, DrvSetLayerPaletteEntries, (HDC dc, INT layer, INT start, INT n, const COLORREF *p), (dc, layer, start, n, p)) \
   X(BOOL, DrvSetPixelFormat, (HDC dc, LONG pf), (dc, pf)) \
   X(BOOL, DrvShareLists, (DHGLRC a, DHGLRC b), (a, b)) \
   X(BOOL, DrvSwapBuffers, (HDC dc), (dc)) \
   X(BOOL, DrvSwapLayerBuffers, (HDC dc, UINT planes), (dc, planes)) \
   X(BOOL, DrvValidateVersion, (ULONG version), (version))

enum {
#define IDX(t, n, p, a) IDX_##n,
   ICD(IDX, IDX)
#undef IDX
   IDX_COUNT
};
static FARPROC g_api[IDX_COUNT];

static BOOL CALLBACK init_dispatch(PINIT_ONCE o, PVOID param, PVOID *ctx) {
   (void)o; (void)param; (void)ctx;
   HMODULE h = LoadLibraryW(TARGET_DLL);
   if (!h) return TRUE;
#define LOAD(t, n, p, a) g_api[IDX_##n] = GetProcAddress(h, #n);
   ICD(LOAD, LOAD)
#undef LOAD
   return TRUE;
}

static inline void ensure_init(void) {
   InitOnceExecuteOnce(&g_once, init_dispatch, NULL, NULL);
}

#define FWD_RET(t, n, p, a) \
   t APIENTRY n p { ensure_init(); return g_api[IDX_##n] ? ((t (APIENTRY *) p)g_api[IDX_##n]) a : (t)0; }
#define FWD_VOID(t, n, p, a) \
   t APIENTRY n p { ensure_init(); if (g_api[IDX_##n]) ((t (APIENTRY *) p)g_api[IDX_##n]) a; }

ICD(FWD_RET, FWD_VOID)
