#include <iostream>

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr << "usage: plugin_host <module> <geometry>\n";
        return 1;
    }
    using Run = int (*)(const char *);
#ifdef _WIN32
    auto module = LoadLibraryA(argv[1]);
    if (!module) {
        std::cerr << "LoadLibrary failed: " << GetLastError() << '\n';
        return 1;
    }
    auto run = reinterpret_cast<Run>(GetProcAddress(module, "run"));
#else
    auto *module = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!module) {
        std::cerr << "dlopen failed: " << dlerror() << '\n';
        return 1;
    }
    auto run = reinterpret_cast<Run>(dlsym(module, "run"));
#endif
    if (!run) {
        std::cerr << "Missing plugin entry point\n";
        return 1;
    }
    const int result = run(argv[2]);
#ifdef _WIN32
    FreeLibrary(module);
#else
    dlclose(module);
#endif
    return result;
}
