#ifndef C360_SERVICES_TRAINERS_CHEATS_H
#define C360_SERVICES_TRAINERS_CHEATS_H

#include "core/config.h"
#include "core/library_db.h"

#include <string>
#include <vector>

namespace c360 {

struct Xbox360TrainerEntry {
    std::string id;
    std::string name;
    std::string author;
    std::string description;
    std::string xex_path;
    u32 title_id;
    bool enabled;

    Xbox360TrainerEntry() : title_id(0), enabled(false) {}
};

struct SalviaCheatEntry {
    int index;
    std::string desc;
    std::string code;
    bool enabled;

    SalviaCheatEntry() : index(0), enabled(false) {}
};

struct SalviaCheatDocument {
    std::string cht_path;
    std::string game_title;
    std::vector<SalviaCheatEntry> entries;

    int EnabledCount() const;
};

// Scans standard Xbox 360 trainer folders on all mounted drives for a specific TitleID
// (Apps/360Central/trainers/, Trainers/, Trainers/<TID>/, Apps/Aurora/User/Trainers/)
bool ScanXbox360Trainers(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    u32 title_id,
    const std::string& dash_dir,
    std::vector<Xbox360TrainerEntry>& out_trainers
);

// Persists/reads active trainer XEX path per TitleID in Apps/360Central/trainers/active_trainers.json
std::string GetActiveTrainerForTitle(const std::string& dash_dir, u32 title_id);
bool SetActiveTrainerForTitle(
    const std::string& dash_dir,
    u32 title_id,
    const std::string& trainer_xex_path
);

// Loads an Xbox 360 trainer XEX module into kernel memory before launching the game
bool LoadXbox360TrainerModule(
    const std::string& trainer_xex_path,
    std::string& out_message,
    bool dry_run = false
);

// Finds the matching Salvia 360 / Libretro .cht cheat file for a retro library item
std::string FindSalviaCheatFile(
    const LibraryItem& item,
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm
);

// Parses a Libretro / RetroArch .cht file (cheats = N, cheat<i>_desc/code/enable)
bool LoadSalviaCheatDocument(const std::string& cht_path, SalviaCheatDocument& out_doc);

// Atomically saves updated .cht cheat enable flags back to disk
bool SaveSalviaCheatDocument(const SalviaCheatDocument& doc);

} // namespace c360

#endif // C360_SERVICES_TRAINERS_CHEATS_H
