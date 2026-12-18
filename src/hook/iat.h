// IAT hooking helpers (own code, pattern from rainbow-six-vegas-2).
#pragma once
#include <windows.h>

// Patch the IAT slot of dll!func in mod. Returns false when the module does not import it.
// orig receives the previous slot value when it was not already our hook.
bool PatchIat(HMODULE mod, const char* dll, const char* func, void* hook, void** orig);
