// SPDX-License-Identifier: MIT
// The ICD loader and Mesa own the GL dispatch table and all context state.
#define _WIN32_WINNT 0x0a00
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef ULONG DHGLRC;
typedef struct _GLCLTPROCTABLE *PGLCLTPROCTABLE;
typedef VOID (APIENTRY *PFN_SETPROCTABLE)(PGLCLTPROCTABLE);
typedef struct _PRESENTBUFFERS *LPPRESENTBUFFERS;

#if defined(__x86_64__) || defined(_M_AMD64) || defined(_M_ARM64EC)
#define SUFFIX L"_x64.dll"
#elif defined(_WIN64)
#define SUFFIX L".dll"
#else
#define SUFFIX L"_x86.dll"
#endif
#define SETTINGS L"Software\\WinSheng\\OpenGL"
#define PATH_CAP 32768

enum engine { AUTO, ZINK, FREEDRENO };
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
extern IMAGE_DOS_HEADER __ImageBase;

// Mesa gldrv.h. Use the same signatures for both sides of every call.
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
#define INDEX(type, name, params, args) INDEX_##name,
   ICD(INDEX, INDEX)
#undef INDEX
   ENTRY_COUNT
};
static FARPROC api[ENTRY_COUNT];

static enum engine parse(LPCWSTR value)
{
   if (!lstrcmpiW(value, L"freedreno") || !lstrcmpiW(value, L"native"))
      return FREEDRENO;
   return !lstrcmpiW(value, L"zink") ? ZINK : AUTO;
}

static enum engine setting(LPCWSTR key, LPCWSTR name)
{
   const HKEY roots[] = { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE };
   for (unsigned i = 0; i < 2; ++i) {
      WCHAR value[32];
      DWORD size = sizeof(value);
      if (RegGetValueW(roots[i], key, name, RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY,
                       NULL, value, &size) == ERROR_SUCCESS) {
         enum engine choice = parse(value);
         if (choice)
            return choice;
      }
   }
   return AUTO;
}

static DWORD basename_offset(LPCWSTR path, DWORD length)
{
   while (length && path[length - 1] != L'\\' && path[length - 1] != L'/')
      --length;
   return length;
}

static enum engine select_engine(WCHAR *path)
{
   WCHAR value[32];
   DWORD n = GetEnvironmentVariableW(L"DBY_OGL_ENGINE", value, 32);
   enum engine choice = n && n < 32 ? parse(value) : AUTO;
   if (!choice) {
      n = GetEnvironmentVariableW(L"A740_OGL_ENGINE", value, 32);
      choice = n && n < 32 ? parse(value) : AUTO;
   }
   if (!choice && path) {
      n = GetModuleFileNameW(NULL, path, PATH_CAP);
      if (n && n < PATH_CAP) {
         WCHAR *app = path + basename_offset(path, n);
         // Registry value names are case insensitive, including non-ASCII.
         for (WCHAR *p = app; *p; ++p)
            if (*p >= L'A' && *p <= L'Z')
               *p += L'a' - L'A';
         choice = setting(SETTINGS L"\\Apps", app);
      }
   }
   return choice ? choice : setting(SETTINGS, L"Engine");
}

static BOOL load_backend(WCHAR *path, DWORD dir, BOOL native)
{
   LPCWSTR file = native ? L"dby_ogl_freedreno" SUFFIX : L"dby_ogl_zink" SUFFIX;
   DWORD flags = LOAD_LIBRARY_SEARCH_SYSTEM32;
   if (dir && dir <= PATH_CAP - ARRAYSIZE(L"dby_ogl_freedreno" SUFFIX)) {
      for (DWORD i = 0; ; ++i) {
         path[dir + i] = file[i];
         if (!file[i])
            break;
      }
      file = path;
      flags |= LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR;
   }
   HMODULE module = LoadLibraryExW(file, NULL, flags);
   if (!module)
      return FALSE;
   static const char *const names[] = {
#define NAME(type, name, params, args) #name,
      ICD(NAME, NAME)
#undef NAME
   };
   for (unsigned i = 0; i < ENTRY_COUNT; ++i) {
      api[i] = GetProcAddress(module, names[i]);
      if (!api[i]) {
         while (i)
            api[--i] = NULL;
         FreeLibrary(module);
         return FALSE;
      }
   }
   // Retain the loader reference for the lifetime of the tables.
   return TRUE;
}

static BOOL CALLBACK initialize(PINIT_ONCE init, PVOID param, PVOID *context)
{
   (void)init; (void)param; (void)context;
   HANDLE heap = GetProcessHeap();
   WCHAR *path = HeapAlloc(heap, 0, PATH_CAP * sizeof(WCHAR));
   BOOL native = select_engine(path) == FREEDRENO;
   DWORD n = path ? GetModuleFileNameW((HMODULE)&__ImageBase, path, PATH_CAP) : 0;
   DWORD dir = n && n < PATH_CAP ? basename_offset(path, n) : 0;
   if (!load_backend(path, dir, native))
      load_backend(path, dir, !native);
   if (path)
      HeapFree(heap, 0, path);
   return TRUE;
}

static __declspec(noinline) FARPROC lookup(unsigned index)
{
   InitOnceExecuteOnce(&once, initialize, NULL, NULL);
   return api[index];
}

#define FORWARD(type, name, params, args) \
   type APIENTRY name params { \
      FARPROC fn = lookup(INDEX_##name); \
      if (!fn) return (type)0; \
      return ((type (APIENTRY *) params)fn) args; \
   }
#define FORWARD_VOID(type, name, params, args) \
   type APIENTRY name params { \
      FARPROC fn = lookup(INDEX_##name); \
      if (fn) ((type (APIENTRY *) params)fn) args; \
   }
ICD(FORWARD, FORWARD_VOID)

// No CRT startup or loader-lock work.
BOOL WINAPI DispatchEntry(HINSTANCE h, DWORD reason, LPVOID reserved)
{
   (void)h; (void)reason; (void)reserved;
   return TRUE;
}
