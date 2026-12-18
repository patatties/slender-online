// IAT hooking helpers (own code, pattern from rainbow-six-vegas-2).
#include "iat.h"
#include "../common/log.h"
#include <cstring>

static ULONG_PTR* FindSlot(HMODULE mod, const char* dll, const char* func) {
    auto base = reinterpret_cast<BYTE*>(mod);
    if (!base) return nullptr;
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;
    HMODULE target = GetModuleHandleA(dll);
    void* real = target ? reinterpret_cast<void*>(GetProcAddress(target, func)) : nullptr;

    for (auto imp = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); imp->Name; ++imp) {
        if (_stricmp(reinterpret_cast<char*>(base + imp->Name), dll) != 0) continue;
        auto thunk = reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->FirstThunk);
        auto orig = imp->OriginalFirstThunk ? reinterpret_cast<IMAGE_THUNK_DATA*>(base + imp->OriginalFirstThunk) : nullptr;
        for (; thunk->u1.Function; ++thunk, orig = orig ? orig + 1 : nullptr) {
            bool match = false;
            if (orig && !(orig->u1.Ordinal & IMAGE_ORDINAL_FLAG)) {
                auto ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig->u1.AddressOfData);
                match = strcmp(reinterpret_cast<char*>(ibn->Name), func) == 0;
            } else if (real) {
                match = reinterpret_cast<void*>(thunk->u1.Function) == real;
            }
            if (match) return reinterpret_cast<ULONG_PTR*>(&thunk->u1.Function);
        }
    }
    return nullptr;
}

bool PatchIat(HMODULE mod, const char* dll, const char* func, void* hook, void** orig) {
    ULONG_PTR* slot = FindSlot(mod, dll, func);
    if (!slot) return false;
    void* prev = reinterpret_cast<void*>(*slot);
    if (prev == hook) { if (orig) *orig = prev; return true; }
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    *slot = reinterpret_cast<ULONG_PTR>(hook);
    VirtualProtect(slot, sizeof(void*), old, &old);
    if (orig) *orig = prev;
    return true;
}
