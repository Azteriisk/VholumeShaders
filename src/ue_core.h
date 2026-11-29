#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace vs_ue {

// Minimal UE 5.4 Shipping reflection structures (verified directly against VHOLUME-Win64-Shipping.exe)
struct FName {
    int32_t ComparisonIndex = 0;
    int32_t Number = 0;
};

template <typename T>
struct TArray {
    T* Data = nullptr;
    int32_t Num = 0;
    int32_t Max = 0;
};

struct UClass;
struct UFunction;
struct FField;
struct FProperty;

struct UObject {
    void** VTable;             // +0x00
    int32_t ObjectFlags;       // +0x08
    int32_t InternalIndex;     // +0x0C
    UClass* ClassPrivate;      // +0x10
    FName NamePrivate;         // +0x18
    UObject* OuterPrivate;     // +0x20
};

struct UField : UObject {
    UField* Next;              // +0x28
};

struct UStruct : UField {
    uint8_t Pad30[0x10];       // +0x30 (FStructBaseChain)
    UStruct* SuperStruct;      // +0x40
    UField* Children;          // +0x48
    FField* ChildProperties;   // +0x50
    int32_t PropertiesSize;    // +0x58
    int32_t MinAlignment;      // +0x5C
    TArray<uint8_t> Script;    // +0x60
    uint8_t Pad70[0x40];       // +0x70..+0xB0
};

struct UClass : UStruct {
};

struct UFunction : UStruct {
    uint32_t FunctionFlags;    // +0xB0
    uint8_t NumParms;          // +0xB4
    uint8_t PadB5;
    uint16_t ParmsSize;        // +0xB6
    uint16_t ReturnValueOffset;// +0xB8
};

struct FField {
    void** VTable;             // +0x00
    void* ClassPrivate;        // +0x08
    void* Owner;               // +0x10 (compact 8-byte tagged FFieldVariant in UE 5.4 Shipping)
    FField* Next;              // +0x18
    FName NamePrivate;         // +0x20
    int32_t FlagsPrivate;      // +0x28
    int32_t Pad2C;             // +0x2C
};

struct FProperty : FField {
    int32_t ArrayDim;          // +0x30
    int32_t ElementSize;       // +0x34
    uint64_t PropertyFlags;    // +0x38
    uint16_t RepIndex;         // +0x40
    uint8_t Pad42[2];
    int32_t Offset_Internal;   // +0x44
};

struct FUObjectItem {
    UObject* Object;           // +0x00
    int32_t Flags;             // +0x08
    int32_t ClusterRootIndex;  // +0x0C
    int32_t SerialNumber;      // +0x10
    int32_t Pad14;             // +0x14
};
static_assert(sizeof(FUObjectItem) == 24, "FUObjectItem must be 24 bytes");

struct FChunkedFixedUObjectArray {
    FUObjectItem** Objects;         // +0x00
    FUObjectItem* PreAllocated;     // +0x08
    int32_t MaxElements;            // +0x10
    int32_t NumElements;            // +0x14
    int32_t MaxChunks;              // +0x18
    int32_t NumChunks;              // +0x1C
};

using FnProcessEvent = void(__fastcall*)(UObject* obj, UFunction* func, void* params);
using ProcessEventCallback = void(*)(UObject* obj, UFunction* func, void* params, bool postCall);

// Initialize GNamePool, GUObjectArray, and install ProcessEvent hook.
bool Initialize(ProcessEventCallback callback);
bool IsInitialized();

// Name & object helpers
std::string GetNameString(FName name);
std::string GetObjectName(const UObject* obj);
std::string GetClassName(const UObject* obj);
bool IsValidObject(const UObject* obj);
bool IsA(const UObject* obj, const char* className);

int32_t GetObjectCount();
UObject* GetObjectByIndex(int32_t index);
UClass* FindClass(const char* className);
UObject* FindDefaultObject(const char* className);

// Reflection helpers
FProperty* FindProperty(UStruct* st, const char* propName);
UFunction* FindFunction(UStruct* st, const char* funcName);
void* GetPropertyPtr(UObject* obj, const char* propName, FProperty** outProp = nullptr);

// Safe UE5 property value copy using FProperty::CopyValuesInternal (vtable +0xF0)
bool CopyProperty(UObject* dstObj, const char* dstPropName, UObject* srcObj, const char* srcPropName);
bool CopyPropertySameName(UObject* dstObj, UObject* srcObj, const char* propName);

// Call original ProcessEvent directly (bypasses our hook to avoid recursion)
void CallProcessEvent(UObject* obj, UFunction* func, void* params);

// High-level UObject/UMG helpers built on ProcessEvent + reflection
UObject* SpawnObject(UClass* objClass, UObject* outer);
UObject* PanelAddChild(UObject* panel, UObject* child);
UObject* WidgetGetParent(UObject* widget);
int32_t PanelGetChildrenCount(UObject* panel);
UObject* PanelGetChildAt(UObject* panel, int32_t index);
bool WidgetIsHovered(UObject* widget);
void WidgetSetVisibility(UObject* widget, uint8_t slateVisibility);

void TextBlockSetText(UObject* textBlock, const std::wstring& str);
void CheckBoxSetIsChecked(UObject* checkBox, bool checked);
bool CheckBoxIsChecked(UObject* checkBox);
void SliderSetRange(UObject* slider, float minVal, float maxVal, float stepSize);
void SliderSetValue(UObject* slider, float val);
float SliderGetValue(UObject* slider);
bool ButtonIsPressed(UObject* button);
void BorderSetBrushColor(UObject* border, float r, float g, float b, float a);

} // namespace vs_ue
