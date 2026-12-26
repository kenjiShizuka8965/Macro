#pragma once
// dev.gfx.* settings <-> gfx::Switches (see GfxSwitchSettings.cpp).
namespace macro {
class Settings;
void DefineGfxSwitchSettings(Settings& settings);
void ApplyGfxSwitchSettings(const Settings& settings);
} // namespace macro
