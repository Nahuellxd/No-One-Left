// Verify the packaged DLL in a standalone process. Never start the game worker.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    HMODULE module = LoadLibraryA(argv[1]);
    if (!module) {
        std::fprintf(stderr, "LoadLibrary failed (%lu)\n", GetLastError());
        return 1;
    }
    const bool exports = GetProcAddress(module, "CoopStart") && GetProcAddress(module, "CoopStop");
    if (!exports) std::fprintf(stderr, "Missing CoopStart or CoopStop\n");
    return FreeLibrary(module) && exports ? 0 : 1;
}
