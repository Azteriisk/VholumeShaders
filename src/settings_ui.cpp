#include "settings_ui.h"
#include "ue_core.h"
#include "shader_registry.h"
#include "log.h"

#include <windows.h>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace vs_ui {

using namespace vs_ue;

struct InjectedParamWidgets {
    size_t shaderIndex = 0;
    size_t paramIndex = 0;
    UObject* rowWidget = nullptr;
    UObject* slider = nullptr;
    UObject* valueText = nullptr;
    UObject* resetButton = nullptr;
    float lastAppliedValue = 0.0f;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    float stepSize = 1.0f;
    float defaultVal = 0.0f;
    std::string unitSuffix;
    int decimals = 0;
    bool prevResetPressed = false;
    bool prevHovered = false;
};

struct InjectedShaderWidgets {
    size_t shaderIndex = 0;
    UObject* rowWidget = nullptr;
    UObject* checkBox = nullptr;
    bool lastChecked = false;
    bool prevHovered = false;
    std::vector<InjectedParamWidgets> params;
};

struct ActiveSettingsInjection {
    UObject* settingsWidget = nullptr;
    std::vector<InjectedShaderWidgets> shaders;
};

static UClass* g_settingsClass = nullptr;
static UFunction* g_fnConstruct = nullptr;
static UFunction* g_fnResetSettings = nullptr;
static DWORD g_gameThreadId = 0;
static ULONGLONG g_lastPollMs = 0;
static ULONGLONG g_lastClassScanMs = 0;
static bool g_inInjection = false;
static ActiveSettingsInjection g_active;

static std::wstring ToWide(const std::string& s) {
    return std::wstring(s.begin(), s.end());
}

static std::wstring FormatParamValue(float val, int decimals, const std::string& suffix) {
    wchar_t buf[64] = {};
    if (decimals <= 0) {
        swprintf_s(buf, L"%.0f", val);
    } else if (decimals == 1) {
        swprintf_s(buf, L"%.1f", val);
    } else {
        swprintf_s(buf, L"%.2f", val);
    }
    std::wstring out(buf);
    out += ToWide(suffix);
    return out;
}

static UObject* GetObjProp(UObject* obj, const char* propName) {
    void* ptr = GetPropertyPtr(obj, propName);
    if (!ptr) return nullptr;
    UObject* val = *reinterpret_cast<UObject**>(ptr);
    return IsValidObject(val) ? val : nullptr;
}

static UObject* FindFirstChildOfClassRecursive(UObject* root, const char* className) {
    if (!IsValidObject(root)) return nullptr;
    if (IsA(root, className)) return root;
    if (IsA(root, "PanelWidget")) {
        int32_t cnt = PanelGetChildrenCount(root);
        for (int32_t i = 0; i < cnt; ++i) {
            UObject* ch = PanelGetChildAt(root, i);
            UObject* found = FindFirstChildOfClassRecursive(ch, className);
            if (found) return found;
        }
    }
    return nullptr;
}

static void CopySlotProperties(UObject* dstSlot, UObject* srcSlot) {
    if (!IsValidObject(dstSlot) || !IsValidObject(srcSlot)) return;
    CopyPropertySameName(dstSlot, srcSlot, "Padding");
    CopyPropertySameName(dstSlot, srcSlot, "Size");
    CopyPropertySameName(dstSlot, srcSlot, "HorizontalAlignment");
    CopyPropertySameName(dstSlot, srcSlot, "VerticalAlignment");
}

static void CopyCommonWidgetProps(UObject* dst, UObject* src) {
    if (!IsValidObject(dst) || !IsValidObject(src)) return;
    CopyPropertySameName(dst, src, "RenderTransform");
    CopyPropertySameName(dst, src, "RenderTransformPivot");
    CopyPropertySameName(dst, src, "RenderOpacity");
    CopyPropertySameName(dst, src, "bIsEnabled");
}

static void CopyTextBlockProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "Font");
    CopyPropertySameName(dst, src, "ColorAndOpacity");
    CopyPropertySameName(dst, src, "ShadowOffset");
    CopyPropertySameName(dst, src, "ShadowColorAndOpacity");
    CopyPropertySameName(dst, src, "Justification");
    CopyPropertySameName(dst, src, "AutoWrapText");
    CopyPropertySameName(dst, src, "MinDesiredWidth");
    CopyPropertySameName(dst, src, "Margin");
    CopyPropertySameName(dst, src, "LineHeightPercentage");
    CopyPropertySameName(dst, src, "TextTransformPolicy");
}

static void CopyBorderProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "HorizontalAlignment");
    CopyPropertySameName(dst, src, "VerticalAlignment");
    CopyPropertySameName(dst, src, "ContentColorAndOpacity");
    CopyPropertySameName(dst, src, "Padding");
    CopyPropertySameName(dst, src, "Background");
    CopyPropertySameName(dst, src, "BrushColor");
    CopyPropertySameName(dst, src, "DesiredSizeScale");
}

static void CopySpacerProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "Size");
}

static void CopyImageProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "Brush");
    CopyPropertySameName(dst, src, "ColorAndOpacity");
}

static void CopyCheckBoxProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "WidgetStyle");
    CopyPropertySameName(dst, src, "HorizontalAlignment");
    CopyPropertySameName(dst, src, "ClickMethod");
    CopyPropertySameName(dst, src, "TouchMethod");
    CopyPropertySameName(dst, src, "PressMethod");
    CopyPropertySameName(dst, src, "IsFocusable");
}

static void CopySliderProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "WidgetStyle");
    CopyPropertySameName(dst, src, "Orientation");
    CopyPropertySameName(dst, src, "SliderBarColor");
    CopyPropertySameName(dst, src, "SliderHandleColor");
    CopyPropertySameName(dst, src, "IndentHandle");
    CopyPropertySameName(dst, src, "MouseUsesStep");
    CopyPropertySameName(dst, src, "RequiresControllerLock");
    CopyPropertySameName(dst, src, "IsFocusable");
}

static void CopyButtonProps(UObject* dst, UObject* src) {
    CopyCommonWidgetProps(dst, src);
    CopyPropertySameName(dst, src, "WidgetStyle");
    CopyPropertySameName(dst, src, "ColorAndOpacity");
    CopyPropertySameName(dst, src, "BackgroundColor");
    CopyPropertySameName(dst, src, "ClickMethod");
    CopyPropertySameName(dst, src, "TouchMethod");
    CopyPropertySameName(dst, src, "PressMethod");
    CopyPropertySameName(dst, src, "IsFocusable");
}

// Recursively clones a simple UMG visual widget (used for Button's inner label/icon)
static UObject* CloneSimpleVisualWidget(UObject* src, UObject* outer) {
    if (!IsValidObject(src) || !outer) return nullptr;
    UObject* dst = SpawnObject(src->ClassPrivate, outer);
    if (!dst) return nullptr;

    if (IsA(src, "TextBlock")) {
        CopyTextBlockProps(dst, src);
        CopyPropertySameName(dst, src, "Text");
    } else if (IsA(src, "Image")) {
        CopyImageProps(dst, src);
    } else if (IsA(src, "Spacer")) {
        CopySpacerProps(dst, src);
    } else if (IsA(src, "Border")) {
        CopyBorderProps(dst, src);
    } else if (IsA(src, "PanelWidget")) {
        CopyCommonWidgetProps(dst, src);
    }

    if (IsA(src, "PanelWidget")) {
        int32_t cnt = PanelGetChildrenCount(src);
        for (int32_t i = 0; i < cnt; ++i) {
            UObject* srcChild = PanelGetChildAt(src, i);
            UObject* dstChild = CloneSimpleVisualWidget(srcChild, outer);
            if (dstChild) {
                UObject* dstSlot = PanelAddChild(dst, dstChild);
                UObject* srcSlot = GetObjProp(srcChild, "Slot");
                CopySlotProperties(dstSlot, srcSlot);
            }
        }
    }
    return dst;
}

// Build a native-styled Toggle Row by cloning the visual structure of VHOLUME's Widget_PaniniFovToggle (or Widget_VSyncToggle)
static bool BuildToggleRow(
    UObject* widgetTree,
    UObject* targetPanel,
    UObject* templateToggleWidget,
    UObject* templateSlotSrc,
    const std::string& label,
    bool initialChecked,
    UObject*& outRowRoot,
    UObject*& outCheckBox)
{
    UObject* tmplTree = GetObjProp(templateToggleWidget, "WidgetTree");
    UObject* tmplRoot = tmplTree ? GetObjProp(tmplTree, "RootWidget") : nullptr;
    UObject* tmplBorder = FindFirstChildOfClassRecursive(tmplRoot, "Border");
    UObject* tmplHBox = FindFirstChildOfClassRecursive(tmplBorder ? tmplBorder : tmplRoot, "HorizontalBox");
    if (!tmplHBox) {
        VSLOG("BuildToggleRow: Could not locate template HorizontalBox.");
        return false;
    }

    UClass* clsBorder = FindClass("Border");
    UClass* clsHBox = FindClass("HorizontalBox");
    UClass* clsText = FindClass("TextBlock");
    UClass* clsCheck = FindClass("CheckBox");
    UClass* clsSpacer = FindClass("Spacer");
    if (!clsHBox || !clsText || !clsCheck) return false;

    UObject* newHBox = SpawnObject(clsHBox, widgetTree);
    if (!newHBox) return false;
    CopyCommonWidgetProps(newHBox, tmplHBox);

    UObject* titleText = nullptr;
    UObject* checkBox = nullptr;

    int32_t cnt = PanelGetChildrenCount(tmplHBox);
    for (int32_t i = 0; i < cnt; ++i) {
        UObject* srcChild = PanelGetChildAt(tmplHBox, i);
        if (!IsValidObject(srcChild)) continue;
        UObject* srcSlot = GetObjProp(srcChild, "Slot");
        UObject* dstChild = nullptr;

        if (IsA(srcChild, "TextBlock") && !titleText) {
            dstChild = SpawnObject(clsText, widgetTree);
            if (dstChild) {
                CopyTextBlockProps(dstChild, srcChild);
                titleText = dstChild;
            }
        } else if (IsA(srcChild, "CheckBox") && !checkBox) {
            dstChild = SpawnObject(clsCheck, widgetTree);
            if (dstChild) {
                CopyCheckBoxProps(dstChild, srcChild);
                checkBox = dstChild;
            }
        } else if (IsA(srcChild, "Spacer") && clsSpacer) {
            dstChild = SpawnObject(clsSpacer, widgetTree);
            if (dstChild) CopySpacerProps(dstChild, srcChild);
        }

        if (dstChild) {
            UObject* dstSlot = PanelAddChild(newHBox, dstChild);
            CopySlotProperties(dstSlot, srcSlot);
        }
    }

    if (!checkBox) {
        VSLOG("BuildToggleRow: Template had no CheckBox.");
        return false;
    }

    UObject* rowRoot = newHBox;
    if (tmplBorder && clsBorder) {
        UObject* newBorder = SpawnObject(clsBorder, widgetTree);
        if (newBorder) {
            CopyBorderProps(newBorder, tmplBorder);
            UObject* bSlot = PanelAddChild(newBorder, newHBox);
            UObject* srcHBoxSlot = GetObjProp(tmplHBox, "Slot");
            CopySlotProperties(bSlot, srcHBoxSlot);
            rowRoot = newBorder;
        }
    }

    // Set initial values before attaching so RebuildWidget builds with our exact text & state
    if (titleText) TextBlockSetText(titleText, ToWide(label));
    CheckBoxSetIsChecked(checkBox, initialChecked);

    UObject* panelSlot = PanelAddChild(targetPanel, rowRoot);
    if (templateSlotSrc) {
        CopySlotProperties(panelSlot, GetObjProp(templateSlotSrc, "Slot"));
    }

    // Re-sync live Slate widget text, check state, and transparent idle border after TakeWidget/AddChild
    if (titleText) TextBlockSetText(titleText, ToWide(label));
    CheckBoxSetIsChecked(checkBox, initialChecked);
    if (IsA(rowRoot, "Border")) BorderSetBrushColor(rowRoot, 0.0f, 0.0f, 0.0f, 0.0f);

    outRowRoot = rowRoot;
    outCheckBox = checkBox;
    return true;
}

// Build a native-styled Slider Row by cloning VHOLUME's Widget_MotionBlurSlider / Widget_ScreenPercentage
static bool BuildSliderRow(
    UObject* widgetTree,
    UObject* targetPanel,
    UObject* templateSliderWidget,
    UObject* templateSlotSrc,
    const vs_shaders::ShaderFloatParam& param,
    InjectedParamWidgets& outWidgets)
{
    UObject* tmplTree = GetObjProp(templateSliderWidget, "WidgetTree");
    UObject* tmplRoot = tmplTree ? GetObjProp(tmplTree, "RootWidget") : nullptr;
    UObject* tmplBorder = FindFirstChildOfClassRecursive(tmplRoot, "Border");
    UObject* tmplHBox = FindFirstChildOfClassRecursive(tmplBorder ? tmplBorder : tmplRoot, "HorizontalBox");
    if (!tmplHBox) {
        VSLOG("BuildSliderRow: Could not locate template HorizontalBox.");
        return false;
    }

    UClass* clsBorder = FindClass("Border");
    UClass* clsHBox = FindClass("HorizontalBox");
    UClass* clsText = FindClass("TextBlock");
    UClass* clsSlider = FindClass("Slider");
    UClass* clsSpacer = FindClass("Spacer");
    UClass* clsButton = FindClass("Button");
    if (!clsHBox || !clsText || !clsSlider) return false;

    UObject* newHBox = SpawnObject(clsHBox, widgetTree);
    if (!newHBox) return false;
    CopyCommonWidgetProps(newHBox, tmplHBox);

    UObject* titleText = nullptr;
    UObject* valueText = nullptr;
    UObject* slider = nullptr;
    UObject* resetBtn = nullptr;
    std::vector<UObject*> extraTexts;

    int32_t cnt = PanelGetChildrenCount(tmplHBox);
    for (int32_t i = 0; i < cnt; ++i) {
        UObject* srcChild = PanelGetChildAt(tmplHBox, i);
        if (!IsValidObject(srcChild)) continue;
        UObject* srcSlot = GetObjProp(srcChild, "Slot");
        std::string childName = GetObjectName(srcChild);
        UObject* dstChild = nullptr;

        if (IsA(srcChild, "TextBlock")) {
            dstChild = SpawnObject(clsText, widgetTree);
            if (dstChild) {
                CopyTextBlockProps(dstChild, srcChild);
                if (!titleText && (childName == "Title" || i == 0)) {
                    titleText = dstChild;
                } else if (!valueText && (childName.find("Value") != std::string::npos || childName.find("Scale") != std::string::npos)) {
                    valueText = dstChild;
                } else {
                    // Extra decorative text like "%" suffix -> hide so our unitSuffix formats cleanly
                    extraTexts.push_back(dstChild);
                }
            }
        } else if (IsA(srcChild, "Slider") && !slider) {
            dstChild = SpawnObject(clsSlider, widgetTree);
            if (dstChild) {
                CopySliderProps(dstChild, srcChild);
                slider = dstChild;
            }
        } else if (IsA(srcChild, "Spacer") && clsSpacer) {
            dstChild = SpawnObject(clsSpacer, widgetTree);
            if (dstChild) CopySpacerProps(dstChild, srcChild);
        } else if (IsA(srcChild, "Button") && clsButton && !resetBtn) {
            dstChild = SpawnObject(clsButton, widgetTree);
            if (dstChild) {
                CopyButtonProps(dstChild, srcChild);
                // Clone the button's inner child (icon/text)
                int32_t bcnt = PanelGetChildrenCount(srcChild);
                for (int32_t bi = 0; bi < bcnt; ++bi) {
                    UObject* bSrcChild = PanelGetChildAt(srcChild, bi);
                    UObject* bDstChild = CloneSimpleVisualWidget(bSrcChild, widgetTree);
                    if (bDstChild) {
                        UObject* bDstSlot = PanelAddChild(dstChild, bDstChild);
                        CopySlotProperties(bDstSlot, GetObjProp(bSrcChild, "Slot"));
                    }
                }
                resetBtn = dstChild;
            }
        }

        if (dstChild) {
            UObject* dstSlot = PanelAddChild(newHBox, dstChild);
            CopySlotProperties(dstSlot, srcSlot);
        }
    }

    if (!slider) {
        VSLOG("BuildSliderRow: Template had no Slider.");
        return false;
    }

    // Fallback: if valueText wasn't matched by name, grab first extraText
    if (!valueText && !extraTexts.empty()) {
        valueText = extraTexts.front();
        extraTexts.erase(extraTexts.begin());
    }

    UObject* rowRoot = newHBox;
    if (tmplBorder && clsBorder) {
        UObject* newBorder = SpawnObject(clsBorder, widgetTree);
        if (newBorder) {
            CopyBorderProps(newBorder, tmplBorder);
            UObject* bSlot = PanelAddChild(newBorder, newHBox);
            CopySlotProperties(bSlot, GetObjProp(tmplHBox, "Slot"));
            rowRoot = newBorder;
        }
    }

    // Configure initial state
    SliderSetRange(slider, param.minValue, param.maxValue, param.stepSize);
    SliderSetValue(slider, param.value);
    if (titleText) TextBlockSetText(titleText, ToWide(param.label));
    if (valueText) TextBlockSetText(valueText, FormatParamValue(param.value, param.decimals, param.unitSuffix));
    for (UObject* extra : extraTexts) {
        TextBlockSetText(extra, L"");
        WidgetSetVisibility(extra, 1); // ESlateVisibility::Collapsed
    }

    UObject* panelSlot = PanelAddChild(targetPanel, rowRoot);
    if (templateSlotSrc) {
        CopySlotProperties(panelSlot, GetObjProp(templateSlotSrc, "Slot"));
    }

    // Re-sync live Slate widgets after AddChild
    SliderSetRange(slider, param.minValue, param.maxValue, param.stepSize);
    SliderSetValue(slider, param.value);
    if (titleText) TextBlockSetText(titleText, ToWide(param.label));
    if (valueText) TextBlockSetText(valueText, FormatParamValue(param.value, param.decimals, param.unitSuffix));
    if (IsA(rowRoot, "Border")) BorderSetBrushColor(rowRoot, 0.0f, 0.0f, 0.0f, 0.0f);
    for (UObject* extra : extraTexts) {
        TextBlockSetText(extra, L"");
        WidgetSetVisibility(extra, 1); // Collapsed
    }
    if (resetBtn) {
        bool atDefault = std::fabs(param.value - param.defaultValue) < 1e-3f;
        WidgetSetVisibility(resetBtn, atDefault ? 2 : 0); // 2=Hidden, 0=Visible
    }

    outWidgets.rowWidget = rowRoot;
    outWidgets.slider = slider;
    outWidgets.valueText = valueText;
    outWidgets.resetButton = resetBtn;
    outWidgets.lastAppliedValue = param.value;
    outWidgets.minVal = param.minValue;
    outWidgets.maxVal = param.maxValue;
    outWidgets.stepSize = param.stepSize;
    outWidgets.defaultVal = param.defaultValue;
    outWidgets.unitSuffix = param.unitSuffix;
    outWidgets.decimals = param.decimals;
    outWidgets.prevResetPressed = false;
    return true;
}

static void InjectIntoSettingsWidget(UObject* settingsWidget) {
    if (!IsValidObject(settingsWidget)) return;
    if (g_active.settingsWidget == settingsWidget && !g_active.shaders.empty()) return;

    g_inInjection = true;
    g_active = {};

    UObject* widgetTree = GetObjProp(settingsWidget, "WidgetTree");
    if (!widgetTree) {
        VSLOG("InjectIntoSettingsWidget: WidgetTree not found!");
        g_inInjection = false;
        return;
    }

    // Grab live sibling widgets from Widget_Settings to locate the exact target panel & clone exact VHOLUME styles!
    UObject* screenPctWidget = GetObjProp(settingsWidget, "Widget_ScreenPercentage");
    UObject* paniniWidget = GetObjProp(settingsWidget, "Widget_PaniniFovToggle");
    UObject* vsyncWidget = GetObjProp(settingsWidget, "Widget_VSyncToggle");
    UObject* motionBlurWidget = GetObjProp(settingsWidget, "Widget_MotionBlurSlider");

    UObject* toggleTemplate = paniniWidget ? paniniWidget : vsyncWidget;
    UObject* sliderTemplate = motionBlurWidget ? motionBlurWidget : screenPctWidget;
    UObject* anchorWidget = screenPctWidget ? screenPctWidget : (motionBlurWidget ? motionBlurWidget : toggleTemplate);

    if (!anchorWidget || !toggleTemplate || !sliderTemplate) {
        VSLOG("InjectIntoSettingsWidget: Missing template widgets (screenPct=%p panini=%p vsync=%p blur=%p)",
            screenPctWidget, paniniWidget, vsyncWidget, motionBlurWidget);
        g_inInjection = false;
        return;
    }

    UObject* targetPanel = WidgetGetParent(anchorWidget);
    if (!IsValidObject(targetPanel)) {
        VSLOG("InjectIntoSettingsWidget: Could not find parent panel of anchor widget.");
        g_inInjection = false;
        return;
    }

    VSLOG("Injecting SHADERS section into %s (%s), existing children=%d",
        GetObjectName(targetPanel).c_str(), GetClassName(targetPanel).c_str(),
        PanelGetChildrenCount(targetPanel));

    // Find a section header TextBlock & Spacer inside targetPanel so our "SHADERS" header matches VHOLUME 100%!
    UObject* headerTemplate = nullptr;
    UObject* spacerTemplate = nullptr;
    int32_t existingCount = PanelGetChildrenCount(targetPanel);
    for (int32_t i = 0; i < existingCount; ++i) {
        UObject* ch = PanelGetChildAt(targetPanel, i);
        if (!IsValidObject(ch)) continue;
        VSLOG("  targetPanel[%d] = %s (%s)", i, GetObjectName(ch).c_str(), GetClassName(ch).c_str());
        if (!headerTemplate && IsA(ch, "TextBlock")) {
            headerTemplate = ch;
        }
        if (!spacerTemplate && IsA(ch, "Spacer")) {
            spacerTemplate = ch;
        }
    }

    // 1. Add a section spacer before our SHADERS header
    UClass* clsSpacer = FindClass("Spacer");
    if (clsSpacer && spacerTemplate) {
        UObject* newSpacer = SpawnObject(clsSpacer, widgetTree);
        if (newSpacer) {
            CopySpacerProps(newSpacer, spacerTemplate);
            UObject* spSlot = PanelAddChild(targetPanel, newSpacer);
            CopySlotProperties(spSlot, GetObjProp(spacerTemplate, "Slot"));
        }
    }

    // 2. Add native-styled "SHADERS" section header TextBlock
    UClass* clsText = FindClass("TextBlock");
    if (clsText && headerTemplate) {
        UObject* headerText = SpawnObject(clsText, widgetTree);
        if (headerText) {
            CopyTextBlockProps(headerText, headerTemplate);
            TextBlockSetText(headerText, L"SHADERS");
            UObject* hSlot = PanelAddChild(targetPanel, headerText);
            CopySlotProperties(hSlot, GetObjProp(headerTemplate, "Slot"));
            TextBlockSetText(headerText, L"SHADERS");
        }
    }

    // 3. Dynamically inject toggle + sliders for EVERY shader registered in ShaderRegistry!
    auto effects = vs_shaders::ShaderRegistry::Get().GetEffectsCopy();
    g_active.settingsWidget = settingsWidget;

    for (size_t i = 0; i < effects.size(); ++i) {
        const auto& fx = effects[i];
        InjectedShaderWidgets sw;
        sw.shaderIndex = i;
        sw.lastChecked = fx.enabled;

        if (!BuildToggleRow(widgetTree, targetPanel, toggleTemplate, toggleTemplate,
                            fx.toggleLabel, fx.enabled, sw.rowWidget, sw.checkBox)) {
            VSLOG("WARN: Failed to build toggle row for shader '%s'", fx.id.c_str());
            continue;
        }

        for (size_t p = 0; p < fx.params.size(); ++p) {
            InjectedParamWidgets pw;
            pw.shaderIndex = i;
            pw.paramIndex = p;
            if (BuildSliderRow(widgetTree, targetPanel, sliderTemplate, sliderTemplate, fx.params[p], pw)) {
                sw.params.push_back(std::move(pw));
            } else {
                VSLOG("WARN: Failed to build slider row for '%s.%s'", fx.id.c_str(), fx.params[p].id.c_str());
            }
        }

        g_active.shaders.push_back(std::move(sw));
    }

    // Add trailing section spacer so the next section (GAME) keeps VHOLUME's exact spacing
    if (clsSpacer && spacerTemplate) {
        UObject* endSpacer = SpawnObject(clsSpacer, widgetTree);
        if (endSpacer) {
            CopySpacerProps(endSpacer, spacerTemplate);
            UObject* spSlot = PanelAddChild(targetPanel, endSpacer);
            CopySlotProperties(spSlot, GetObjProp(spacerTemplate, "Slot"));
        }
    }

    VSLOG("Successfully injected %zu shader group(s) into Widget_Settings!", g_active.shaders.size());
    g_inInjection = false;
}

static void SyncActiveWidgetsFromUI() {
    if (!g_active.settingsWidget || g_active.shaders.empty()) return;
    if (!IsValidObject(g_active.settingsWidget)) {
        g_active = {};
        return;
    }

    auto& reg = vs_shaders::ShaderRegistry::Get();

    for (auto& sw : g_active.shaders) {
        if (IsValidObject(sw.rowWidget) && IsA(sw.rowWidget, "Border")) {
            bool hov = WidgetIsHovered(sw.rowWidget);
            if (hov != sw.prevHovered) {
                sw.prevHovered = hov;
                BorderSetBrushColor(sw.rowWidget, 1.0f, 1.0f, 1.0f, hov ? 0.14f : 0.0f);
            }
        }
        if (IsValidObject(sw.checkBox)) {
            bool curChecked = CheckBoxIsChecked(sw.checkBox);
            if (curChecked != sw.lastChecked) {
                sw.lastChecked = curChecked;
                reg.SetEnabled(sw.shaderIndex, curChecked);
            }
        }

        for (auto& pw : sw.params) {
            if (IsValidObject(pw.rowWidget) && IsA(pw.rowWidget, "Border")) {
                bool hov = WidgetIsHovered(pw.rowWidget);
                if (hov != pw.prevHovered) {
                    pw.prevHovered = hov;
                    BorderSetBrushColor(pw.rowWidget, 1.0f, 1.0f, 1.0f, hov ? 0.14f : 0.0f);
                }
            }
            if (!IsValidObject(pw.slider)) continue;

            // Handle per-slider Reset button
            if (IsValidObject(pw.resetButton)) {
                bool pressed = ButtonIsPressed(pw.resetButton);
                if (pressed && !pw.prevResetPressed) {
                    reg.ResetParam(pw.shaderIndex, pw.paramIndex);
                    float def = reg.GetParamValue(pw.shaderIndex, pw.paramIndex);
                    pw.lastAppliedValue = def;
                    SliderSetValue(pw.slider, def);
                    if (IsValidObject(pw.valueText)) {
                        TextBlockSetText(pw.valueText, FormatParamValue(def, pw.decimals, pw.unitSuffix));
                    }
                    WidgetSetVisibility(pw.resetButton, 2); // Hidden
                }
                pw.prevResetPressed = pressed;
            }

            // Read live slider value
            float rawVal = SliderGetValue(pw.slider);
            float snapped = rawVal;
            if (pw.stepSize > 0.0f) {
                snapped = std::round((rawVal - pw.minVal) / pw.stepSize) * pw.stepSize + pw.minVal;
                if (snapped < pw.minVal) snapped = pw.minVal;
                if (snapped > pw.maxVal) snapped = pw.maxVal;
            }

            if (std::fabs(snapped - pw.lastAppliedValue) > 1e-3f) {
                pw.lastAppliedValue = snapped;
                reg.SetParamValue(pw.shaderIndex, pw.paramIndex, snapped);
                if (IsValidObject(pw.valueText)) {
                    TextBlockSetText(pw.valueText, FormatParamValue(snapped, pw.decimals, pw.unitSuffix));
                }
                if (IsValidObject(pw.resetButton)) {
                    bool atDefault = std::fabs(snapped - pw.defaultVal) < 1e-3f;
                    WidgetSetVisibility(pw.resetButton, atDefault ? 2 : 0);
                }
            }
        }
    }
}

static void SyncUIFromRegistry() {
    if (!IsValidObject(g_active.settingsWidget)) return;
    auto& reg = vs_shaders::ShaderRegistry::Get();

    for (auto& sw : g_active.shaders) {
        bool en = reg.IsEnabled(sw.shaderIndex);
        sw.lastChecked = en;
        if (IsValidObject(sw.checkBox)) CheckBoxSetIsChecked(sw.checkBox, en);

        for (auto& pw : sw.params) {
            float v = reg.GetParamValue(pw.shaderIndex, pw.paramIndex);
            pw.lastAppliedValue = v;
            if (IsValidObject(pw.slider)) SliderSetValue(pw.slider, v);
            if (IsValidObject(pw.valueText)) {
                TextBlockSetText(pw.valueText, FormatParamValue(v, pw.decimals, pw.unitSuffix));
            }
            if (IsValidObject(pw.resetButton)) {
                bool atDefault = std::fabs(v - pw.defaultVal) < 1e-3f;
                WidgetSetVisibility(pw.resetButton, atDefault ? 2 : 0);
            }
        }
    }
}

// Fast-path ProcessEvent callback (runs on every UObject::ProcessEvent)
static void OnProcessEvent(UObject* obj, UFunction* func, void* /*params*/, bool postCall) {
    if (g_inInjection) return;

    // 1. Lazily resolve Widget_Settings_C once it's loaded into GUObjectArray (checked at most once/sec)
    if (!g_settingsClass) {
        if (!postCall) return;
        ULONGLONG now = GetTickCount64();
        if (now - g_lastClassScanMs < 1000) return;
        g_lastClassScanMs = now;
        g_settingsClass = FindClass("Widget_Settings_C");
        if (g_settingsClass) {
            g_fnConstruct = FindFunction(g_settingsClass, "Construct");
            g_fnResetSettings = FindFunction(g_settingsClass,
                "BndEvt__Widget_Settings_Reset_Button_K2Node_ComponentBoundEvent_3_ClickDispatcher__DelegateSignature");
            VSLOG("Resolved Widget_Settings_C=%p Construct=%p ResetBtn=%p",
                g_settingsClass, g_fnConstruct, g_fnResetSettings);
        }
        return;
    }

    // 2. React to non-CDO Widget_Settings_C after construction (skip OnInitialized / PreConstruct)
    if (postCall && obj->ClassPrivate == g_settingsClass && !(obj->ObjectFlags & 0x10)) {
        if (g_fnResetSettings && func == g_fnResetSettings) {
            vs_shaders::ShaderRegistry::Get().ResetAllToDefaults();
            SyncUIFromRegistry();
            return;
        }
        if (g_active.settingsWidget != obj) {
            std::string fnName = GetObjectName(func);
            if (fnName != "OnInitialized" && fnName != "PreConstruct") {
                g_gameThreadId = GetCurrentThreadId();
                VSLOG("Widget_Settings_C active via %s (obj=%p) -> injecting UI", fnName.c_str(), obj);
                InjectIntoSettingsWidget(obj);
                return;
            }
        }
    }

    // 3. Poll active injected settings widgets at ~60 Hz on GameThread
    if (postCall && g_active.settingsWidget && g_gameThreadId == GetCurrentThreadId()) {
        ULONGLONG now = GetTickCount64();
        if (now - g_lastPollMs >= 16) {
            g_lastPollMs = now;
            SyncActiveWidgetsFromUI();
        }
    }
}

bool Initialize() {
    return vs_ue::Initialize(&OnProcessEvent);
}

void Shutdown() {
    g_active = {};
}

} // namespace vs_ui
