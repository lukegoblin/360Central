#ifndef C360_UI_THEME_ENGINE_H
#define C360_UI_THEME_ENGINE_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

// Data-driven ThemeDefinition loaded from Apps/360Central/themes/<id>.json
// Ships with 3 built-in themes: 360Central Dark (Default), Coverflow Classic, and Blades-Inspired.
struct ThemeDefinition {
    std::string id;              // e.g. "360central-dark", "coverflow-classic", "blades-retro"
    std::string name;            // Human-readable label shown in Theme Picker
    std::string author;
    std::string default_layout;  // "grid", "coverflow", or "blades"
    int grid_cols;               // Default 5 (4..6)

    // ARGB 32-bit palette tokens
    u32 col_bg_primary;
    u32 col_bg_secondary;
    u32 col_bg_elevated;
    u32 col_border;
    u32 col_accent;
    u32 col_accent_soft;
    u32 col_xbox_green;
    u32 col_warning;
    u32 col_danger;
    u32 col_text_primary;
    u32 col_text_muted;
    u32 col_scrim;

    ThemeDefinition();
};

// Parses "#RRGGBB" or "#AARRGGBB" hex string into ARGB u32
bool ParseHexColorArgb(const std::string& hex, u32& out_argb);

// Formats an ARGB u32 back to "#AARRGGBB"
std::string FormatHexColorArgb(u32 argb);

// Built-in theme constructors
ThemeDefinition MakeDefaultDarkTheme();
ThemeDefinition MakeCoverflowClassicTheme();
ThemeDefinition MakeBladesRetroTheme();

// Parses a JSON theme file into ThemeDefinition (missing fields fall back to default dark tokens)
bool ParseThemeJson(const std::string& json_text, ThemeDefinition& out_theme);
std::string SerializeThemeJson(const ThemeDefinition& theme);

// Manages Apps/360Central/themes/*.json with live switching (zero reboot required)
class ThemeManager {
public:
    ThemeManager();

    // Ensures the 3 built-in JSON theme files exist in themes_dir, then scans all *.json themes
    void LoadThemesFromDir(const std::string& themes_dir);

    const std::vector<ThemeDefinition>& Themes() const { return themes_; }
    const ThemeDefinition& ActiveTheme() const;
    int ActiveIndex() const { return active_index_; }

    // Switch live by theme ID (or index) without rebooting
    bool SelectThemeById(const std::string& theme_id);
    bool SelectThemeByIndex(int idx);
    const ThemeDefinition& CycleNextTheme();

private:
    std::vector<ThemeDefinition> themes_;
    int active_index_;

    void EnsureBuiltinsLoaded();
};

} // namespace c360

#endif // C360_UI_THEME_ENGINE_H
