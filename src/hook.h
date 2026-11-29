#pragma once
#include <windows.h>
#include <cstdint>
#include <cstddef>

namespace vs_hook {

// AoB pattern scan over executable sections of a module. Pattern format: "48 8B 05 ?? ?? ?? ??"
uint8_t* ScanModulePattern(HMODULE mod, const char* pattern);

// Simple 14-byte x64 absolute-jump trampoline hook.
// copyLen MUST be >= 14 and end cleanly on an instruction boundary with no RIP-relative instructions inside [0..copyLen).
bool InstallInlineHook(void* target, void* detour, size_t copyLen, void** outTrampoline);

// Patch an imported function in a module's IAT.
bool PatchIAT(HMODULE mod, const char* dllName, const char* funcName, void* hookFn, void** outOrig);

// Patch a COM / C++ vtable slot on an object instance's vtable.
bool PatchVTableSlot(void* objectInstance, size_t slotIndex, void* hookFn, void** outOrig);

} // namespace vs_hook
