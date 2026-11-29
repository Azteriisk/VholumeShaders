#include "hook.h"
#include "log.h"
#include <vector>
#include <cstring>
#include <cctype>

namespace vs_hook {

static bool ParsePattern(const char* pattern, std::vector<uint8_t>& bytes, std::vector<uint8_t>& mask) {
    bytes.clear();
    mask.clear();
    const char* p = pattern;
    while (*p) {
        while (*p && std::isspace(static_cast<unsigned char>(*p))) ++p;
        if (!*p) break;
        if (*p == '?') {
            bytes.push_back(0);
            mask.push_back(0);
            while (*p == '?') ++p;
        } else {
            char* end = nullptr;
            unsigned long v = std::strtoul(p, &end, 16);
            if (end == p) return false;
            bytes.push_back(static_cast<uint8_t>(v & 0xFF));
            mask.push_back(1);
            p = end;
        }
    }
    return !bytes.empty();
}

uint8_t* ScanModulePattern(HMODULE mod, const char* pattern) {
    if (!mod || !pattern) return nullptr;
    std::vector<uint8_t> pat, mask;
    if (!ParsePattern(pattern, pat, mask)) return nullptr;

    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    const size_t patLen = pat.size();
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        uint8_t* start = base + sec->VirtualAddress;
        size_t size = sec->Misc.VirtualSize;
        if (size < patLen) continue;
        size_t limit = size - patLen;
        uint8_t first = pat[0];
        uint8_t firstMask = mask[0];
        for (size_t pos = 0; pos <= limit; ++pos) {
            if (firstMask && start[pos] != first) continue;
            bool ok = true;
            for (size_t j = 1; j < patLen; ++j) {
                if (mask[j] && start[pos + j] != pat[j]) {
                    ok = false;
                    break;
                }
            }
            if (ok) return start + pos;
        }
    }
    return nullptr;
}

static void WriteAbsJump14(uint8_t* dst, void* target) {
    // FF 25 00 00 00 00 <8-byte absolute address>
    dst[0] = 0xFF;
    dst[1] = 0x25;
    dst[2] = 0x00;
    dst[3] = 0x00;
    dst[4] = 0x00;
    dst[5] = 0x00;
    uint64_t addr = reinterpret_cast<uint64_t>(target);
    std::memcpy(dst + 6, &addr, sizeof(addr));
}

bool InstallInlineHook(void* target, void* detour, size_t copyLen, void** outTrampoline) {
    if (!target || !detour || copyLen < 14 || !outTrampoline) return false;

    uint8_t* tramp = reinterpret_cast<uint8_t*>(
        VirtualAlloc(nullptr, copyLen + 14, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!tramp) return false;

    std::memcpy(tramp, target, copyLen);
    WriteAbsJump14(tramp + copyLen, reinterpret_cast<uint8_t*>(target) + copyLen);
    FlushInstructionCache(GetCurrentProcess(), tramp, copyLen + 14);

    DWORD oldProt = 0;
    if (!VirtualProtect(target, copyLen, PAGE_EXECUTE_READWRITE, &oldProt)) {
        VirtualFree(tramp, 0, MEM_RELEASE);
        return false;
    }

    WriteAbsJump14(reinterpret_cast<uint8_t*>(target), detour);
    for (size_t i = 14; i < copyLen; ++i) {
        reinterpret_cast<uint8_t*>(target)[i] = 0x90; // NOP pad
    }

    DWORD dummy = 0;
    VirtualProtect(target, copyLen, oldProt, &dummy);
    FlushInstructionCache(GetCurrentProcess(), target, copyLen);

    *outTrampoline = tramp;
    return true;
}

bool PatchIAT(HMODULE mod, const char* dllName, const char* funcName, void* hookFn, void** outOrig) {
    if (!mod || !dllName || !funcName || !hookFn) return false;

    auto* base = reinterpret_cast<uint8_t*>(mod);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* curDll = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(curDll, dllName) != 0) continue;

        auto* origThunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* iatThunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);

        for (; origThunk->u1.AddressOfData; ++origThunk, ++iatThunk) {
            if (IMAGE_SNAP_BY_ORDINAL64(origThunk->u1.Ordinal)) continue;
            auto* impByName = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + origThunk->u1.AddressOfData);
            if (std::strcmp(impByName->Name, funcName) == 0) {
                DWORD oldProt = 0;
                if (!VirtualProtect(&iatThunk->u1.Function, sizeof(void*), PAGE_READWRITE, &oldProt)) {
                    return false;
                }
                if (outOrig) *outOrig = reinterpret_cast<void*>(iatThunk->u1.Function);
                iatThunk->u1.Function = reinterpret_cast<ULONGLONG>(hookFn);
                DWORD dummy = 0;
                VirtualProtect(&iatThunk->u1.Function, sizeof(void*), oldProt, &dummy);
                return true;
            }
        }
    }
    return false;
}

bool PatchVTableSlot(void* objectInstance, size_t slotIndex, void* hookFn, void** outOrig) {
    if (!objectInstance || !hookFn) return false;
    void** vtable = *reinterpret_cast<void***>(objectInstance);
    if (!vtable) return false;

    if (vtable[slotIndex] == hookFn) return true; // already hooked

    DWORD oldProt = 0;
    if (!VirtualProtect(&vtable[slotIndex], sizeof(void*), PAGE_READWRITE, &oldProt)) {
        return false;
    }
    if (outOrig) *outOrig = vtable[slotIndex];
    vtable[slotIndex] = hookFn;
    DWORD dummy = 0;
    VirtualProtect(&vtable[slotIndex], sizeof(void*), oldProt, &dummy);
    return true;
}

} // namespace vs_hook
