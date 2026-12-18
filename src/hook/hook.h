// Hook layer shared declarations (own code).
#pragma once
#include <windows.h>

extern wchar_t g_gameDir[MAX_PATH];   // folder with the game exe (no trailing slash)
extern wchar_t g_stateDir[MAX_PATH];  // Documents\My Games\Slender (or SLENDERMOD_STATE_DIR)
extern bool g_park;                   // --park: keep the game window off all monitors
extern bool g_mute;
extern bool g_test_mode;                   // --mute: silence audio APIs

void InstallStateHooks(HMODULE mainMod);

// d3d9.cpp
void D3dInit();
HMODULE D3dOnLoadLibrary(const char* name, HMODULE real);
void* D3dOnGetProcAddress(HMODULE mod, const char* name, void* real);
