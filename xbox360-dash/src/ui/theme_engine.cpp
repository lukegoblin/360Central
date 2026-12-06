#include "theme_engine.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>

namespace c360 {

ThemeDefinition::ThemeDefinition()
    : id("360central-dark"),
      name("360Central Dark (Default)"),
      author("360Central"),
      default_layout("coverflow"),
      grid_cols(4),
      col_bg_primary(0xFF0D1117),
      col_bg_secondary(0xFF161B22),
      col_bg_elevated(0xFF21262D),
      col_border(0xFF30363D),
      col_accent(0xFF58A6FF),
      col_accent_soft(0xFF1F3B5C),
      col_xbox_green(0xFF3FB950),
      col_warning(0xFFD29922),
      col_danger(0xFFF85149),
      col_text_primary(0xFFE6EDF3),
      col_text_muted(0xFF8B949E),
      col_scrim(0xCC06090F) {}

bool ParseHexColorArgb(const std::string& hex, u32& out_argb) {
    std::string s = TrimAscii(hex);
    if (!s.empty() && s[0] == '#') s = s.substr(1);
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s = s.substr(2);
    if (s.size() != 6 && s.size() != 8) return false;

    char* endp = NULL;
    unsigned long v = std::strtoul(s.c_str(), &endp, 16);
    if (!endp || *endp != '\0') return false;

    if (s.size() == 6) {
        out_argb = 0xFF000000U | static_cast<u32>(v & 0x00FFFFFFUL);
    } else {
        out_argb = static_cast<u32>(v & 0xFFFFFFFFUL);
    }
    return true;
}

std::string FormatHexColorArgb(u32 argb) {
    char buf[16];
    C360_SNPRINTF(buf, sizeof(buf), "#%08X", argb);
    return std::string(buf);
}

ThemeDefinition MakeDefaultDarkTheme() {
    return ThemeDefinition();
}

ThemeDefinition MakeCoverflowClassicTheme() {
    ThemeDefinition t;
    t.id               = "coverflow-classic";
    t.name             = "Coverflow Classic";
    t.author           = "360Central";
    t.default_layout   = "coverflow";
    t.grid_cols        = 5;
    t.col_bg_primary   = 0xFF0A0F1A;
    t.col_bg_secondary = 0xFF121A2A;
    t.col_bg_elevated  = 0xFF1C273D;
    t.col_border       = 0xFF2B3B59;
    t.col_accent       = 0xFF38BDF8;
    t.col_accent_soft  = 0xFF173A5E;
    t.col_xbox_green   = 0xFF4ADE80;
    t.col_warning      = 0xFFFACC15;
    t.col_danger       = 0xFFFB7185;
    t.col_text_primary = 0xFFF1F5F9;
    t.col_text_muted   = 0xFF94A3B8;
    t.col_scrim        = 0xD8040812;
    return t;
}

ThemeDefinition MakeBladesRetroTheme() {
    ThemeDefinition t;
    t.id               = "blades-retro";
    t.name             = "Blades-Inspired";
    t.author           = "360Central";
    t.default_layout   = "blades";
    t.grid_cols        = 4;
    t.col_bg_primary   = 0xFF14191F;
    t.col_bg_secondary = 0xFF1F2730;
    t.col_bg_elevated  = 0xFF2B3540;
    t.col_border       = 0xFF4B5B6B;
    t.col_accent       = 0xFF7ED321; // Classic Xbox 360 Blades lime-emerald
    t.col_accent_soft  = 0xFF264718;
    t.col_xbox_green   = 0xFF9BE64B;
    t.col_warning      = 0xFFF5A623;
    t.col_danger       = 0xFFFF5A5F;
    t.col_text_primary = 0xFFF5F8FA;
    t.col_text_muted   = 0xFFAAB7C4;
    t.col_scrim        = 0xCC0A0E12;
    return t;
}

static void ParseColorField(const std::string& json_text, const char* key, u32& field) {
    std::string val;
    if (ExtractJsonStringField(json_text, key, val)) {
        u32 parsed = 0;
        if (ParseHexColorArgb(val, parsed)) field = parsed;
    }
}

bool ParseThemeJson(const std::string& json_text, ThemeDefinition& out_theme) {
    out_theme = MakeDefaultDarkTheme();
    std::string id;
    if (!ExtractJsonStringField(json_text, "id", id) || id.empty()) {
        return false;
    }
    out_theme.id = id;
    ExtractJsonStringField(json_text, "name", out_theme.name);
    if (out_theme.name.empty()) out_theme.name = out_theme.id;
    ExtractJsonStringField(json_text, "author", out_theme.author);
    ExtractJsonStringField(json_text, "default_layout", out_theme.default_layout);
    out_theme.default_layout = ToLowerAscii(out_theme.default_layout);
    if (out_theme.default_layout != "grid" &&
        out_theme.default_layout != "coverflow" &&
        out_theme.default_layout != "blades") {
        out_theme.default_layout = "coverflow";
    }

    int cols = 5;
    if (ExtractJsonIntField(json_text, "grid_cols", cols)) {
        if (cols < 3) cols = 3;
        if (cols > 6) cols = 6;
        out_theme.grid_cols = cols;
    }

    ParseColorField(json_text, "bg_primary", out_theme.col_bg_primary);
    ParseColorField(json_text, "bg_secondary", out_theme.col_bg_secondary);
    ParseColorField(json_text, "bg_elevated", out_theme.col_bg_elevated);
    ParseColorField(json_text, "border", out_theme.col_border);
    ParseColorField(json_text, "accent", out_theme.col_accent);
    ParseColorField(json_text, "accent_soft", out_theme.col_accent_soft);
    ParseColorField(json_text, "xbox_green", out_theme.col_xbox_green);
    ParseColorField(json_text, "warning", out_theme.col_warning);
    ParseColorField(json_text, "danger", out_theme.col_danger);
    ParseColorField(json_text, "text_primary", out_theme.col_text_primary);
    ParseColorField(json_text, "text_muted", out_theme.col_text_muted);
    ParseColorField(json_text, "scrim", out_theme.col_scrim);
    return true;
}

std::string SerializeThemeJson(const ThemeDefinition& t) {
    std::ostringstream ss;
    ss << "{\n";
    ss << "  \"schema_version\": 1,\n";
    ss << "  \"id\": \"" << EscapeJsonString(t.id) << "\",\n";
    ss << "  \"name\": \"" << EscapeJsonString(t.name) << "\",\n";
    ss << "  \"author\": \"" << EscapeJsonString(t.author) << "\",\n";
    ss << "  \"default_layout\": \"" << EscapeJsonString(t.default_layout) << "\",\n";
    ss << "  \"grid_cols\": " << t.grid_cols << ",\n";
    ss << "  \"colors\": {\n";
    ss << "    \"bg_primary\": \"" << FormatHexColorArgb(t.col_bg_primary) << "\",\n";
    ss << "    \"bg_secondary\": \"" << FormatHexColorArgb(t.col_bg_secondary) << "\",\n";
    ss << "    \"bg_elevated\": \"" << FormatHexColorArgb(t.col_bg_elevated) << "\",\n";
    ss << "    \"border\": \"" << FormatHexColorArgb(t.col_border) << "\",\n";
    ss << "    \"accent\": \"" << FormatHexColorArgb(t.col_accent) << "\",\n";
    ss << "    \"accent_soft\": \"" << FormatHexColorArgb(t.col_accent_soft) << "\",\n";
    ss << "    \"xbox_green\": \"" << FormatHexColorArgb(t.col_xbox_green) << "\",\n";
    ss << "    \"warning\": \"" << FormatHexColorArgb(t.col_warning) << "\",\n";
    ss << "    \"danger\": \"" << FormatHexColorArgb(t.col_danger) << "\",\n";
    ss << "    \"text_primary\": \"" << FormatHexColorArgb(t.col_text_primary) << "\",\n";
    ss << "    \"text_muted\": \"" << FormatHexColorArgb(t.col_text_muted) << "\",\n";
    ss << "    \"scrim\": \"" << FormatHexColorArgb(t.col_scrim) << "\"\n";
    ss << "  }\n";
    ss << "}\n";
    return ss.str();
}

ThemeManager::ThemeManager() : active_index_(0) {
    EnsureBuiltinsLoaded();
}

void ThemeManager::EnsureBuiltinsLoaded() {
    if (themes_.empty()) {
        themes_.push_back(MakeDefaultDarkTheme());
        themes_.push_back(MakeCoverflowClassicTheme());
        themes_.push_back(MakeBladesRetroTheme());
    }
    if (active_index_ < 0 || active_index_ >= static_cast<int>(themes_.size())) {
        active_index_ = 0;
    }
}

void ThemeManager::LoadThemesFromDir(const std::string& themes_dir) {
    std::string prev_id = ActiveTheme().id;
    themes_.clear();

    if (!themes_dir.empty()) {
        EnsureDir(themes_dir);
        // Seed built-in JSON themes if absent so users can inspect/customize them on-drive
        ThemeDefinition builtins[3] = {
            MakeDefaultDarkTheme(),
            MakeCoverflowClassicTheme(),
            MakeBladesRetroTheme()
        };
        for (int i = 0; i < 3; ++i) {
            std::string p = JoinPath(themes_dir, builtins[i].id + ".json");
            if (!FileExists(p)) {
                AtomicWriteTextFile(p, SerializeThemeJson(builtins[i]));
            }
        }

        std::vector<DirEntry> entries;
        if (ListDirectory(themes_dir, entries)) {
            for (size_t i = 0; i < entries.size(); ++i) {
                if (entries[i].is_dir || IsIgnorableDotfile(entries[i].name)) continue;
                if (GetExtensionLower(entries[i].name) != ".json") continue;
                std::ifstream ifs(entries[i].full_path.c_str(), std::ios::in | std::ios::binary);
                if (!ifs.is_open()) continue;
                std::ostringstream ss;
                ss << ifs.rdbuf();
                ThemeDefinition parsed;
                if (ParseThemeJson(ss.str(), parsed)) {
                    // Replace if same ID already present, else append
                    bool replaced = false;
                    for (size_t j = 0; j < themes_.size(); ++j) {
                        if (ToLowerAscii(themes_[j].id) == ToLowerAscii(parsed.id)) {
                            themes_[j] = parsed;
                            replaced = true;
                            break;
                        }
                    }
                    if (!replaced) themes_.push_back(parsed);
                }
            }
        }
    }

    // Guarantee built-ins always exist in stable order first
    ThemeDefinition req[3] = {
        MakeDefaultDarkTheme(),
        MakeCoverflowClassicTheme(),
        MakeBladesRetroTheme()
    };
    for (int i = 2; i >= 0; --i) {
        int found = -1;
        for (size_t j = 0; j < themes_.size(); ++j) {
            if (ToLowerAscii(themes_[j].id) == ToLowerAscii(req[i].id)) {
                found = static_cast<int>(j);
                break;
            }
        }
        if (found >= 0) {
            ThemeDefinition copy = themes_[static_cast<size_t>(found)];
            themes_.erase(themes_.begin() + found);
            themes_.insert(themes_.begin(), copy);
        } else {
            themes_.insert(themes_.begin(), req[i]);
        }
    }

    active_index_ = 0;
    SelectThemeById(prev_id);
}

const ThemeDefinition& ThemeManager::ActiveTheme() const {
    static ThemeDefinition s_fallback;
    if (themes_.empty()) return s_fallback;
    if (active_index_ < 0 || active_index_ >= static_cast<int>(themes_.size())) return themes_[0];
    return themes_[static_cast<size_t>(active_index_)];
}

bool ThemeManager::SelectThemeById(const std::string& theme_id) {
    if (theme_id.empty()) return false;
    std::string target = ToLowerAscii(theme_id);
    // Alias legacy "github-dark" setting to "360central-dark"
    if (target == "github-dark") target = "360central-dark";
    for (size_t i = 0; i < themes_.size(); ++i) {
        if (ToLowerAscii(themes_[i].id) == target) {
            active_index_ = static_cast<int>(i);
            return true;
        }
    }
    return false;
}

bool ThemeManager::SelectThemeByIndex(int idx) {
    if (themes_.empty()) return false;
    if (idx < 0 || idx >= static_cast<int>(themes_.size())) return false;
    active_index_ = idx;
    return true;
}

const ThemeDefinition& ThemeManager::CycleNextTheme() {
    EnsureBuiltinsLoaded();
    active_index_ = (active_index_ + 1) % static_cast<int>(themes_.size());
    return ActiveTheme();
}

} // namespace c360
