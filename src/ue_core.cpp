#include "ue_core.h"
#include "hook.h"
#include "log.h"
#include <cstring>
#include <unordered_map>
#include <mutex>

namespace vs_ue {

static uint8_t* g_namePool = nullptr;
static FChunkedFixedUObjectArray* g_objArray = nullptr;
static FnProcessEvent g_origProcessEvent = nullptr;
static ProcessEventCallback g_peCallback = nullptr;
static bool g_initialized = false;

// Cache class lookups for speed (only used on GameThread)
static std::unordered_map<std::string, UClass*> g_classCache;
static std::unordered_map<std::string, UObject*> g_cdoCache;

// Cached GameplayStatics / KismetTextLibrary pointers
static UObject* g_gameplayStaticsCDO = nullptr;
static UFunction* g_fnSpawnObject = nullptr;
static UObject* g_kismetTextLibCDO = nullptr;
static UFunction* g_fnConvStringToText = nullptr;

static void __fastcall Hook_ProcessEvent(UObject* obj, UFunction* func, void* params) {
    if (g_peCallback && obj && func) {
        g_peCallback(obj, func, params, false);
    }
    g_origProcessEvent(obj, func, params);
    if (g_peCallback && obj && func) {
        g_peCallback(obj, func, params, true);
    }
}

bool Initialize(ProcessEventCallback callback) {
    if (g_initialized) return true;
    g_peCallback = callback;

    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return false;
    auto* base = reinterpret_cast<uint8_t*>(exe);

    // 1. Locate GNamePool
    uint8_t* nameHit = vs_hook::ScanModulePattern(exe,
        "74 09 4C 8D 05 ?? ?? ?? ?? EB 16 48 8D 0D ?? ?? ?? ?? E8");
    if (nameHit) {
        int32_t disp = 0;
        std::memcpy(&disp, nameHit + 5, sizeof(disp));
        g_namePool = nameHit + 9 + disp;
        VSLOG("Found GNamePool via pattern at RVA 0x%llX",
            static_cast<unsigned long long>(g_namePool - base));
    } else {
        g_namePool = base + 0x84F4C40;
        VSLOG("GNamePool pattern fallback to RVA 0x84F4C40");
    }

    // 2. Locate GUObjectArray.ObjObjects
    uint8_t* objHit = vs_hook::ScanModulePattern(exe,
        "48 8B 05 ?? ?? ?? ?? 48 8B 0C C8 48 8D 04 D1");
    if (objHit) {
        int32_t disp = 0;
        std::memcpy(&disp, objHit + 3, sizeof(disp));
        g_objArray = reinterpret_cast<FChunkedFixedUObjectArray*>(objHit + 7 + disp);
        VSLOG("Found GUObjectArray.ObjObjects via pattern at RVA 0x%llX",
            static_cast<unsigned long long>(reinterpret_cast<uint8_t*>(g_objArray) - base));
    } else {
        g_objArray = reinterpret_cast<FChunkedFixedUObjectArray*>(base + 0x85ABA30);
        VSLOG("GUObjectArray pattern fallback to RVA 0x85ABA30");
    }

    // 3. Locate & hook UObject::ProcessEvent
    uint8_t* peAddr = vs_hook::ScanModulePattern(exe,
        "40 55 56 57 41 54 41 55 41 56 41 57 48 81 EC 70 01 00 00 48 8D 6C 24 30 48 89 9D 98 01 00 00");
    if (!peAddr) {
        peAddr = base + 0x12F35B0;
        VSLOG("ProcessEvent pattern fallback to RVA 0x12F35B0");
    } else {
        VSLOG("Found UObject::ProcessEvent via pattern at RVA 0x%llX",
            static_cast<unsigned long long>(peAddr - base));
    }

    void* tramp = nullptr;
    if (!vs_hook::InstallInlineHook(peAddr, reinterpret_cast<void*>(&Hook_ProcessEvent), 19, &tramp)) {
        VSLOG("ERROR: Failed to hook UObject::ProcessEvent!");
        return false;
    }
    g_origProcessEvent = reinterpret_cast<FnProcessEvent>(tramp);
    g_initialized = true;
    VSLOG("UE 5.4 reflection core initialized & ProcessEvent hooked.");
    return true;
}

bool IsInitialized() {
    return g_initialized;
}

std::string GetNameString(FName name) {
    if (!g_namePool) return {};
    uint32_t idx = static_cast<uint32_t>(name.ComparisonIndex);
    uint32_t blockIdx = idx >> 16;
    uint32_t offset = (idx & 0xFFFFu) * 2u;
    if (blockIdx >= 8192) return {};

    auto** blocks = reinterpret_cast<uint8_t**>(g_namePool + 0x10);
    uint8_t* block = blocks[blockIdx];
    if (!block) return {};

    uint16_t header = *reinterpret_cast<const uint16_t*>(block + offset);
    bool isWide = (header & 1u) != 0;
    uint32_t len = header >> 6;
    if (len == 0 || len > 1024) return {};

    const uint8_t* strPtr = block + offset + 2;
    if (!isWide) {
        return std::string(reinterpret_cast<const char*>(strPtr), len);
    } else {
        std::string out;
        out.reserve(len);
        const auto* wptr = reinterpret_cast<const wchar_t*>(strPtr);
        for (uint32_t i = 0; i < len; ++i) {
            out.push_back(wptr[i] < 128 ? static_cast<char>(wptr[i]) : '?');
        }
        return out;
    }
}

std::string GetObjectName(const UObject* obj) {
    if (!obj) return {};
    return GetNameString(obj->NamePrivate);
}

std::string GetClassName(const UObject* obj) {
    if (!obj || !obj->ClassPrivate) return {};
    return GetNameString(obj->ClassPrivate->NamePrivate);
}

int32_t GetObjectCount() {
    if (!g_objArray || !g_objArray->Objects) return 0;
    return g_objArray->NumElements;
}

UObject* GetObjectByIndex(int32_t index) {
    if (!g_objArray || !g_objArray->Objects) return nullptr;
    if (index < 0 || index >= g_objArray->NumElements) return nullptr;
    int32_t chunkIdx = index / 65536;
    int32_t withinIdx = index % 65536;
    if (chunkIdx < 0 || chunkIdx >= g_objArray->NumChunks) return nullptr;
    FUObjectItem* chunk = g_objArray->Objects[chunkIdx];
    if (!chunk) return nullptr;
    return chunk[withinIdx].Object;
}

bool IsValidObject(const UObject* obj) {
    if (!obj || !g_objArray || !g_objArray->Objects) return false;
    int32_t idx = obj->InternalIndex;
    if (idx < 0 || idx >= g_objArray->NumElements) return false;
    int32_t chunkIdx = idx / 65536;
    int32_t withinIdx = idx % 65536;
    if (chunkIdx < 0 || chunkIdx >= g_objArray->NumChunks) return false;
    FUObjectItem* chunk = g_objArray->Objects[chunkIdx];
    if (!chunk) return false;
    const FUObjectItem& item = chunk[withinIdx];
    if (item.Object != obj) return false;
    // RF_BeginDestroyed (0x2000) | RF_FinishDestroyed (0x4000)
    if (obj->ObjectFlags & 0x6000) return false;
    // EInternalObjectFlags: Garbage (1<<21), Unreachable (1<<24), PendingKill (1<<29)
    if (item.Flags & ((1 << 21) | (1 << 24) | (1 << 29))) return false;
    return true;
}

bool IsA(const UObject* obj, const char* className) {
    if (!obj || !className) return false;
    for (UStruct* st = obj->ClassPrivate; st; st = st->SuperStruct) {
        if (GetNameString(st->NamePrivate) == className) return true;
    }
    return false;
}

UClass* FindClass(const char* className) {
    if (!className) return nullptr;
    auto it = g_classCache.find(className);
    if (it != g_classCache.end() && IsValidObject(it->second)) return it->second;

    int32_t count = GetObjectCount();
    for (int32_t i = 0; i < count; ++i) {
        UObject* obj = GetObjectByIndex(i);
        if (!obj) continue;
        std::string cn = GetClassName(obj);
        if (cn != "Class" && cn != "WidgetBlueprintGeneratedClass" && cn != "BlueprintGeneratedClass") continue;
        if (GetNameString(obj->NamePrivate) == className) {
            auto* cls = static_cast<UClass*>(obj);
            g_classCache[className] = cls;
            return cls;
        }
    }
    return nullptr;
}

UObject* FindDefaultObject(const char* className) {
    if (!className) return nullptr;
    auto it = g_cdoCache.find(className);
    if (it != g_cdoCache.end() && IsValidObject(it->second)) return it->second;

    std::string target = std::string("Default__") + className;
    int32_t count = GetObjectCount();
    for (int32_t i = 0; i < count; ++i) {
        UObject* obj = GetObjectByIndex(i);
        if (!obj) continue;
        if (GetNameString(obj->NamePrivate) == target) {
            g_cdoCache[className] = obj;
            return obj;
        }
    }
    return nullptr;
}

FProperty* FindProperty(UStruct* st, const char* propName) {
    if (!st || !propName) return nullptr;
    for (UStruct* cur = st; cur; cur = cur->SuperStruct) {
        for (FField* f = cur->ChildProperties; f; f = f->Next) {
            if (GetNameString(f->NamePrivate) == propName) {
                return static_cast<FProperty*>(f);
            }
        }
    }
    return nullptr;
}

UFunction* FindFunction(UStruct* st, const char* funcName) {
    if (!st || !funcName) return nullptr;
    for (UStruct* cur = st; cur; cur = cur->SuperStruct) {
        for (UField* f = cur->Children; f; f = f->Next) {
            if (GetNameString(f->NamePrivate) == funcName) {
                return static_cast<UFunction*>(f);
            }
        }
    }
    return nullptr;
}

void* GetPropertyPtr(UObject* obj, const char* propName, FProperty** outProp) {
    if (!obj || !obj->ClassPrivate || !propName) return nullptr;
    FProperty* prop = FindProperty(obj->ClassPrivate, propName);
    if (!prop) return nullptr;
    if (outProp) *outProp = prop;
    return reinterpret_cast<uint8_t*>(obj) + prop->Offset_Internal;
}

bool CopyProperty(UObject* dstObj, const char* dstPropName, UObject* srcObj, const char* srcPropName) {
    if (!dstObj || !srcObj) return false;
    FProperty* dstProp = nullptr;
    FProperty* srcProp = nullptr;
    void* dstPtr = GetPropertyPtr(dstObj, dstPropName, &dstProp);
    void* srcPtr = GetPropertyPtr(srcObj, srcPropName, &srcProp);
    if (!dstPtr || !srcPtr || !dstProp || !srcProp) return false;
    if (dstProp->ElementSize != srcProp->ElementSize || dstProp->ArrayDim != srcProp->ArrayDim) return false;

    // FProperty::CopyValuesInternal is at vtable offset +0xF0 (slot 30), verified in ProcessEvent!
    using FnCopyValuesInternal = void(__fastcall*)(const FProperty*, void*, const void*, int32_t);
    auto fn = reinterpret_cast<FnCopyValuesInternal>(dstProp->VTable[0xF0 / 8]);
    if (!fn) return false;
    fn(dstProp, dstPtr, srcPtr, dstProp->ArrayDim);
    return true;
}

bool CopyPropertySameName(UObject* dstObj, UObject* srcObj, const char* propName) {
    return CopyProperty(dstObj, propName, srcObj, propName);
}

void CallProcessEvent(UObject* obj, UFunction* func, void* params) {
    if (g_origProcessEvent && obj && func) {
        g_origProcessEvent(obj, func, params);
    }
}

// ============================================================================
// High-Level Dynamic-Reflection UFunction Wrappers
// ============================================================================
static constexpr uint64_t CPF_Parm       = 0x0000000000000080ULL;
static constexpr uint64_t CPF_ReturnParm = 0x0000000000000400ULL;

static FProperty* FindNthInputParam(UFunction* fn, int index) {
    if (!fn) return nullptr;
    int cur = 0;
    for (FField* f = fn->ChildProperties; f; f = f->Next) {
        auto* p = static_cast<FProperty*>(f);
        if ((p->PropertyFlags & CPF_Parm) && !(p->PropertyFlags & CPF_ReturnParm)) {
            if (cur == index) return p;
            ++cur;
        }
    }
    return nullptr;
}

static FProperty* FindReturnParam(UFunction* fn) {
    if (!fn) return nullptr;
    for (FField* f = fn->ChildProperties; f; f = f->Next) {
        auto* p = static_cast<FProperty*>(f);
        if (p->PropertyFlags & CPF_ReturnParm) return p;
    }
    return nullptr;
}

UObject* SpawnObject(UClass* objClass, UObject* outer) {
    if (!objClass || !outer) return nullptr;
    if (!g_gameplayStaticsCDO || !IsValidObject(g_gameplayStaticsCDO)) {
        g_gameplayStaticsCDO = FindDefaultObject("GameplayStatics");
        if (g_gameplayStaticsCDO) {
            g_fnSpawnObject = FindFunction(g_gameplayStaticsCDO->ClassPrivate, "SpawnObject");
        }
    }
    if (!g_gameplayStaticsCDO || !g_fnSpawnObject) return nullptr;

    std::vector<uint8_t> buf(g_fnSpawnObject->ParmsSize + 16, 0);
    FProperty* pCls = FindNthInputParam(g_fnSpawnObject, 0);
    FProperty* pOuter = FindNthInputParam(g_fnSpawnObject, 1);
    FProperty* pRet = FindReturnParam(g_fnSpawnObject);
    if (!pCls || !pOuter || !pRet) return nullptr;

    *reinterpret_cast<UClass**>(buf.data() + pCls->Offset_Internal) = objClass;
    *reinterpret_cast<UObject**>(buf.data() + pOuter->Offset_Internal) = outer;
    CallProcessEvent(g_gameplayStaticsCDO, g_fnSpawnObject, buf.data());
    return *reinterpret_cast<UObject**>(buf.data() + pRet->Offset_Internal);
}

UObject* PanelAddChild(UObject* panel, UObject* child) {
    if (!panel || !child) return nullptr;
    UFunction* fn = FindFunction(panel->ClassPrivate, "AddChild");
    if (!fn) return nullptr;

    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pContent = FindNthInputParam(fn, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pContent || !pRet) return nullptr;

    *reinterpret_cast<UObject**>(buf.data() + pContent->Offset_Internal) = child;
    CallProcessEvent(panel, fn, buf.data());
    return *reinterpret_cast<UObject**>(buf.data() + pRet->Offset_Internal);
}

UObject* WidgetGetParent(UObject* widget) {
    if (!widget) return nullptr;
    UFunction* fn = FindFunction(widget->ClassPrivate, "GetParent");
    if (!fn) return nullptr;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pRet) return nullptr;
    CallProcessEvent(widget, fn, buf.data());
    return *reinterpret_cast<UObject**>(buf.data() + pRet->Offset_Internal);
}

int32_t PanelGetChildrenCount(UObject* panel) {
    if (!panel) return 0;
    UFunction* fn = FindFunction(panel->ClassPrivate, "GetChildrenCount");
    if (!fn) return 0;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pRet) return 0;
    CallProcessEvent(panel, fn, buf.data());
    return *reinterpret_cast<int32_t*>(buf.data() + pRet->Offset_Internal);
}

UObject* PanelGetChildAt(UObject* panel, int32_t index) {
    if (!panel) return nullptr;
    UFunction* fn = FindFunction(panel->ClassPrivate, "GetChildAt");
    if (!fn) return nullptr;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pIdx = FindNthInputParam(fn, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pIdx || !pRet) return nullptr;
    *reinterpret_cast<int32_t*>(buf.data() + pIdx->Offset_Internal) = index;
    CallProcessEvent(panel, fn, buf.data());
    return *reinterpret_cast<UObject**>(buf.data() + pRet->Offset_Internal);
}

bool WidgetIsHovered(UObject* widget) {
    if (!widget) return false;
    UFunction* fn = FindFunction(widget->ClassPrivate, "IsHovered");
    if (!fn) return false;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pRet) return false;
    CallProcessEvent(widget, fn, buf.data());
    return (*reinterpret_cast<uint8_t*>(buf.data() + pRet->Offset_Internal)) != 0;
}

void WidgetSetVisibility(UObject* widget, uint8_t slateVisibility) {
    if (!widget) return;
    UFunction* fn = FindFunction(widget->ClassPrivate, "SetVisibility");
    if (!fn) return;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pVis = FindNthInputParam(fn, 0);
    if (!pVis) return;
    *reinterpret_cast<uint8_t*>(buf.data() + pVis->Offset_Internal) = slateVisibility;
    CallProcessEvent(widget, fn, buf.data());
}

void TextBlockSetText(UObject* textBlock, const std::wstring& str) {
    if (!textBlock) return;
    if (!g_kismetTextLibCDO || !IsValidObject(g_kismetTextLibCDO)) {
        g_kismetTextLibCDO = FindDefaultObject("KismetTextLibrary");
        if (g_kismetTextLibCDO) {
            g_fnConvStringToText = FindFunction(g_kismetTextLibCDO->ClassPrivate, "Conv_StringToText");
        }
    }
    UFunction* fnSetText = FindFunction(textBlock->ClassPrivate, "SetText");
    if (!g_kismetTextLibCDO || !g_fnConvStringToText || !fnSetText) return;

    // 1. Convert FString -> FText via UKismetTextLibrary::Conv_StringToText
    std::vector<uint8_t> convBuf(g_fnConvStringToText->ParmsSize + 16, 0);
    FProperty* pInStr = FindNthInputParam(g_fnConvStringToText, 0);
    FProperty* pRetText = FindReturnParam(g_fnConvStringToText);
    if (!pInStr || !pRetText) return;

    struct FStringView {
        const wchar_t* Data;
        int32_t Num;
        int32_t Max;
    };
    FStringView fs{ str.c_str(), static_cast<int32_t>(str.size() + 1), static_cast<int32_t>(str.size() + 1) };
    std::memcpy(convBuf.data() + pInStr->Offset_Internal, &fs, sizeof(fs));
    CallProcessEvent(g_kismetTextLibCDO, g_fnConvStringToText, convBuf.data());

    // 2. Pass resulting FText into UTextBlock::SetText
    std::vector<uint8_t> setBuf(fnSetText->ParmsSize + 16, 0);
    FProperty* pInText = FindNthInputParam(fnSetText, 0);
    if (!pInText || pInText->ElementSize != pRetText->ElementSize) return;

    std::memcpy(setBuf.data() + pInText->Offset_Internal,
                convBuf.data() + pRetText->Offset_Internal,
                pRetText->ElementSize);
    CallProcessEvent(textBlock, fnSetText, setBuf.data());
}

void CheckBoxSetIsChecked(UObject* checkBox, bool checked) {
    if (!checkBox) return;
    UFunction* fn = FindFunction(checkBox->ClassPrivate, "SetIsChecked");
    if (!fn) return;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pIn = FindNthInputParam(fn, 0);
    if (!pIn) return;
    *reinterpret_cast<uint8_t*>(buf.data() + pIn->Offset_Internal) = checked ? 1 : 0;
    CallProcessEvent(checkBox, fn, buf.data());
}

bool CheckBoxIsChecked(UObject* checkBox) {
    if (!checkBox) return false;
    UFunction* fn = FindFunction(checkBox->ClassPrivate, "IsChecked");
    if (!fn) return false;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pRet) return false;
    CallProcessEvent(checkBox, fn, buf.data());
    return (*reinterpret_cast<uint8_t*>(buf.data() + pRet->Offset_Internal)) != 0;
}

void SliderSetRange(UObject* slider, float minVal, float maxVal, float stepSize) {
    if (!slider) return;
    auto callFloatSetter = [&](const char* fnName, float v) {
        UFunction* fn = FindFunction(slider->ClassPrivate, fnName);
        if (!fn) return;
        std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
        FProperty* pArg = FindNthInputParam(fn, 0);
        if (!pArg) return;
        *reinterpret_cast<float*>(buf.data() + pArg->Offset_Internal) = v;
        CallProcessEvent(slider, fn, buf.data());
    };
    callFloatSetter("SetMinValue", minVal);
    callFloatSetter("SetMaxValue", maxVal);
    callFloatSetter("SetStepSize", stepSize);
}

void SliderSetValue(UObject* slider, float val) {
    if (!slider) return;
    UFunction* fn = FindFunction(slider->ClassPrivate, "SetValue");
    if (!fn) return;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pArg = FindNthInputParam(fn, 0);
    if (!pArg) return;
    *reinterpret_cast<float*>(buf.data() + pArg->Offset_Internal) = val;
    CallProcessEvent(slider, fn, buf.data());
}

float SliderGetValue(UObject* slider) {
    if (!slider) return 0.0f;
    UFunction* fn = FindFunction(slider->ClassPrivate, "GetValue");
    if (!fn) return 0.0f;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pRet) return 0.0f;
    CallProcessEvent(slider, fn, buf.data());
    return *reinterpret_cast<float*>(buf.data() + pRet->Offset_Internal);
}

bool ButtonIsPressed(UObject* button) {
    if (!button) return false;
    UFunction* fn = FindFunction(button->ClassPrivate, "IsPressed");
    if (!fn) return false;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pRet = FindReturnParam(fn);
    if (!pRet) return false;
    CallProcessEvent(button, fn, buf.data());
    return (*reinterpret_cast<uint8_t*>(buf.data() + pRet->Offset_Internal)) != 0;
}

void BorderSetBrushColor(UObject* border, float r, float g, float b, float a) {
    if (!border) return;
    UFunction* fn = FindFunction(border->ClassPrivate, "SetBrushColor");
    if (!fn) return;
    std::vector<uint8_t> buf(fn->ParmsSize + 16, 0);
    FProperty* pCol = FindNthInputParam(fn, 0);
    if (!pCol || pCol->ElementSize < 16) return;
    float rgba[4] = { r, g, b, a };
    std::memcpy(buf.data() + pCol->Offset_Internal, rgba, sizeof(rgba));
    CallProcessEvent(border, fn, buf.data());
}

} // namespace vs_ue
