#pragma once

namespace vs_ui {

// Initialize UE 5.4 reflection & hook Widget_Settings to inject modular shader controls.
bool Initialize();

// Shutdown UI hook state.
void Shutdown();

} // namespace vs_ui
