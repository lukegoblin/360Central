#ifndef C360_SERVICES_FILE_MANAGER_H
#define C360_SERVICES_FILE_MANAGER_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

// Reusable cross-platform recursive filesystem primitives (Xbox 360 / Win32 / POSIX)
bool RemoveEmptyDirectory(const std::string& dir_path);
bool DeletePathRecursive(const std::string& path);
bool CopyFileChunked(const std::string& src_path, const std::string& dst_path, u64* out_bytes_copied = NULL);
bool CopyPathRecursive(const std::string& src_path, const std::string& dst_path, u64* out_bytes_copied = NULL);
bool RenameOrMovePath(const std::string& src_path, const std::string& dst_path);

struct FilePane {
    std::string current_dir;        // "" = mounted drives list root
    std::string drive_label;        // Display title for pane header
    u64 drive_free_bytes;
    u64 drive_total_bytes;
    std::vector<DirEntry> entries;
    int selected_index;
    int scroll_offset;

    FilePane();
};

class FileManager {
public:
    FileManager();

    // Initializes or refreshes both panes from mounted drives
    void Init(const std::vector<MountedDriveInfo>& drives);
    void RefreshPane(int pane_idx, const std::vector<MountedDriveInfo>& drives);
    void RefreshBoth(const std::vector<MountedDriveInfo>& drives);

    // Navigation
    int ActivePaneIndex() const { return active_pane_; }
    int OtherPaneIndex() const { return active_pane_ == 0 ? 1 : 0; }
    void SetActivePane(int idx);
    void SwitchPane();

    const FilePane& Pane(int idx) const { return panes_[idx == 1 ? 1 : 0]; }
    FilePane& ActivePane() { return panes_[active_pane_]; }
    const FilePane& ActivePane() const { return panes_[active_pane_]; }
    const FilePane& OtherPane() const { return panes_[OtherPaneIndex()]; }

    void MoveSelection(int delta, int visible_rows = 12);
    // Opens selected drive/folder; if a launchable .xex or .xbe is selected, sets out_launch_path.
    bool EnterSelected(const std::vector<MountedDriveInfo>& drives, std::string& out_launch_path);
    bool NavigateUp(const std::vector<MountedDriveInfo>& drives);

    // File operations targeting active pane selection -> opposite pane destination
    bool CopySelectedToOtherPane(const std::vector<MountedDriveInfo>& drives, std::string& out_msg);
    bool MoveSelectedToOtherPane(const std::vector<MountedDriveInfo>& drives, std::string& out_msg);
    bool DeleteSelected(const std::vector<MountedDriveInfo>& drives, std::string& out_msg);
    bool RenameSelected(const std::string& new_name, const std::vector<MountedDriveInfo>& drives, std::string& out_msg);
    bool MakeDirectory(const std::string& folder_name, const std::vector<MountedDriveInfo>& drives, std::string& out_msg);

    // Returns currently highlighted entry in active pane (NULL if empty or "..")
    const DirEntry* SelectedEntry() const;

private:
    FilePane panes_[2];
    int active_pane_;

    void PopulateDriveRoot(FilePane& pane, const std::vector<MountedDriveInfo>& drives);
    void ClampPane(FilePane& pane, int visible_rows = 12);
};

} // namespace c360

#endif // C360_SERVICES_FILE_MANAGER_H
