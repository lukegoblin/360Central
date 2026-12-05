#include "file_manager.h"

#include <algorithm>
#include <cstdio>
#include <fstream>

#if defined(_XBOX)
#include <xtl.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace c360 {

bool RemoveEmptyDirectory(const std::string& dir_path) {
    std::string norm = NormalizeSlashes(dir_path);
    if (!DirExists(norm)) return true;
#if defined(_XBOX) || defined(_WIN32)
    SetFileAttributesA(norm.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryA(norm.c_str()) != 0;
#else
    return rmdir(norm.c_str()) == 0;
#endif
}

bool DeletePathRecursive(const std::string& path) {
    std::string norm = NormalizeSlashes(path);
    if (FileExists(norm)) {
        return DeleteFilePath(norm);
    }
    if (!DirExists(norm)) {
        return false;
    }

    std::vector<DirEntry> children;
    if (ListDirectory(norm, children)) {
        for (size_t i = 0; i < children.size(); ++i) {
            if (!DeletePathRecursive(children[i].full_path)) {
                return false;
            }
        }
    }
    return RemoveEmptyDirectory(norm);
}

bool CopyFileChunked(const std::string& src_path, const std::string& dst_path, u64* out_bytes_copied) {
    if (out_bytes_copied) *out_bytes_copied = 0;
    std::string src = NormalizeSlashes(src_path);
    std::string dst = NormalizeSlashes(dst_path);
    if (src == dst) return true;

    std::string dst_parent = DirName(dst);
    if (!dst_parent.empty()) EnsureDir(dst_parent);

    std::ifstream ifs(src.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;

    std::ofstream ofs(dst.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    std::vector<char> buf(65536);
    u64 copied = 0;
    while (ifs.good()) {
        ifs.read(&buf[0], static_cast<std::streamsize>(buf.size()));
        std::streamsize got = ifs.gcount();
        if (got > 0) {
            ofs.write(&buf[0], got);
            if (!ofs.good()) return false;
            copied += static_cast<u64>(got);
        }
    }
    ofs.flush();
    if (out_bytes_copied) *out_bytes_copied = copied;
    return ofs.good();
}

bool CopyPathRecursive(const std::string& src_path, const std::string& dst_path, u64* out_bytes_copied) {
    if (out_bytes_copied) *out_bytes_copied = 0;
    std::string src = NormalizeSlashes(src_path);
    std::string dst = NormalizeSlashes(dst_path);
    if (src == dst) return true;

    if (FileExists(src)) {
        return CopyFileChunked(src, dst, out_bytes_copied);
    }
    if (!DirExists(src)) {
        return false;
    }

    // Prevent infinite recursion when copying a directory into a subdirectory of itself
    std::string src_lo = ToLowerAscii(src);
    std::string dst_lo = ToLowerAscii(dst);
    if (dst_lo.size() > src_lo.size() &&
        dst_lo.compare(0, src_lo.size(), src_lo) == 0 &&
        (dst_lo[src_lo.size()] == '\\' || dst_lo[src_lo.size()] == '/')) {
        return false;
    }

    if (!EnsureDir(dst)) return false;

    std::vector<DirEntry> entries;
    if (!ListDirectory(src, entries)) return true;

    u64 total = 0;
    for (size_t i = 0; i < entries.size(); ++i) {
        std::string child_dst = JoinPath(dst, entries[i].name);
        u64 sub_bytes = 0;
        if (!CopyPathRecursive(entries[i].full_path, child_dst, &sub_bytes)) {
            return false;
        }
        total += sub_bytes;
    }
    if (out_bytes_copied) *out_bytes_copied = total;
    return true;
}

bool RenameOrMovePath(const std::string& src_path, const std::string& dst_path) {
    std::string src = NormalizeSlashes(src_path);
    std::string dst = NormalizeSlashes(dst_path);
    if (src == dst) return true;

    std::string dst_parent = DirName(dst);
    if (!dst_parent.empty()) EnsureDir(dst_parent);

    // Try fast atomic rename first (works when source & destination are on the same volume)
#if defined(_XBOX) || defined(_WIN32)
    if (MoveFileA(src.c_str(), dst.c_str()) != 0) {
        return true;
    }
#else
    if (std::rename(src.c_str(), dst.c_str()) == 0) {
        return true;
    }
#endif

    // Cross-volume fallback: recursive copy followed by deleting source
    if (!CopyPathRecursive(src, dst, NULL)) {
        return false;
    }
    return DeletePathRecursive(src);
}

FilePane::FilePane()
    : drive_label("Drives"),
      drive_free_bytes(0),
      drive_total_bytes(0),
      selected_index(0),
      scroll_offset(0) {}

FileManager::FileManager()
    : active_pane_(0) {}

static bool EntrySortLess(const DirEntry& a, const DirEntry& b) {
    if (a.name == "..") return true;
    if (b.name == "..") return false;
    if (a.is_dir != b.is_dir) return a.is_dir;
    return ToLowerAscii(a.name) < ToLowerAscii(b.name);
}

void FileManager::PopulateDriveRoot(FilePane& pane, const std::vector<MountedDriveInfo>& drives) {
    pane.current_dir.clear();
    pane.drive_label = "Mounted Storage Devices";
    pane.drive_free_bytes = 0;
    pane.drive_total_bytes = 0;
    pane.entries.clear();

    for (size_t i = 0; i < drives.size(); ++i) {
        if (!drives[i].available) continue;
        DirEntry e;
        e.name = drives[i].mount_name;
        e.full_path = drives[i].mount_name;
        e.is_dir = true;
        e.size_bytes = drives[i].free_bytes;
        pane.entries.push_back(e);
        pane.drive_free_bytes += drives[i].free_bytes;
        pane.drive_total_bytes += drives[i].total_bytes;
    }
    ClampPane(pane);
}

void FileManager::Init(const std::vector<MountedDriveInfo>& drives) {
    panes_[0].current_dir.clear();
    panes_[1].current_dir.clear();
    active_pane_ = 0;
    RefreshBoth(drives);
}

void FileManager::RefreshBoth(const std::vector<MountedDriveInfo>& drives) {
    RefreshPane(0, drives);
    RefreshPane(1, drives);
}

void FileManager::RefreshPane(int pane_idx, const std::vector<MountedDriveInfo>& drives) {
    FilePane& pane = panes_[pane_idx == 1 ? 1 : 0];
    if (pane.current_dir.empty()) {
        PopulateDriveRoot(pane, drives);
        return;
    }

    if (!DirExists(pane.current_dir)) {
        PopulateDriveRoot(pane, drives);
        return;
    }

    // Match drive stats for header display
    pane.drive_label = pane.current_dir;
    pane.drive_free_bytes = 0;
    pane.drive_total_bytes = 0;
    std::string cur_lo = ToLowerAscii(pane.current_dir);
    for (size_t i = 0; i < drives.size(); ++i) {
        if (!drives[i].available) continue;
        std::string m_lo = ToLowerAscii(drives[i].mount_name);
        if (cur_lo.compare(0, m_lo.size(), m_lo) == 0) {
            pane.drive_free_bytes = drives[i].free_bytes;
            pane.drive_total_bytes = drives[i].total_bytes;
            break;
        }
    }

    pane.entries.clear();
    DirEntry parent_e;
    parent_e.name = "..";
    parent_e.is_dir = true;
    pane.entries.push_back(parent_e);

    std::vector<DirEntry> raw;
    if (ListDirectory(pane.current_dir, raw)) {
        for (size_t i = 0; i < raw.size(); ++i) {
            if (raw[i].name == "." || raw[i].name == "..") continue;
            pane.entries.push_back(raw[i]);
        }
    }
    std::sort(pane.entries.begin(), pane.entries.end(), EntrySortLess);
    ClampPane(pane);
}

void FileManager::SetActivePane(int idx) {
    active_pane_ = (idx == 1) ? 1 : 0;
}

void FileManager::SwitchPane() {
    active_pane_ = (active_pane_ == 0) ? 1 : 0;
}

void FileManager::ClampPane(FilePane& pane, int visible_rows) {
    if (pane.entries.empty()) {
        pane.selected_index = 0;
        pane.scroll_offset = 0;
        return;
    }
    int count = static_cast<int>(pane.entries.size());
    if (pane.selected_index < 0) pane.selected_index = 0;
    if (pane.selected_index >= count) pane.selected_index = count - 1;
    if (visible_rows < 1) visible_rows = 1;
    if (pane.selected_index < pane.scroll_offset) {
        pane.scroll_offset = pane.selected_index;
    } else if (pane.selected_index >= pane.scroll_offset + visible_rows) {
        pane.scroll_offset = pane.selected_index - visible_rows + 1;
    }
    if (pane.scroll_offset < 0) pane.scroll_offset = 0;
}

void FileManager::MoveSelection(int delta, int visible_rows) {
    FilePane& pane = panes_[active_pane_];
    if (pane.entries.empty()) return;
    pane.selected_index += delta;
    ClampPane(pane, visible_rows);
}

const DirEntry* FileManager::SelectedEntry() const {
    const FilePane& pane = panes_[active_pane_];
    if (pane.entries.empty()) return NULL;
    if (pane.selected_index < 0 || pane.selected_index >= static_cast<int>(pane.entries.size())) return NULL;
    const DirEntry& e = pane.entries[static_cast<size_t>(pane.selected_index)];
    if (e.name == "..") return NULL;
    return &e;
}

bool FileManager::NavigateUp(const std::vector<MountedDriveInfo>& drives) {
    FilePane& pane = panes_[active_pane_];
    if (pane.current_dir.empty()) return false;

    // Check if we are currently at a drive mount root
    std::string cur_norm = NormalizeSlashes(pane.current_dir);
    for (size_t i = 0; i < drives.size(); ++i) {
        if (ToLowerAscii(NormalizeSlashes(drives[i].mount_name)) == ToLowerAscii(cur_norm)) {
            pane.current_dir.clear();
            pane.selected_index = 0;
            pane.scroll_offset = 0;
            RefreshPane(active_pane_, drives);
            return true;
        }
    }

    std::string parent = DirName(cur_norm);
    if (parent.empty() || parent == cur_norm) {
        pane.current_dir.clear();
    } else {
        pane.current_dir = parent;
    }
    pane.selected_index = 0;
    pane.scroll_offset = 0;
    RefreshPane(active_pane_, drives);
    return true;
}

bool FileManager::EnterSelected(const std::vector<MountedDriveInfo>& drives, std::string& out_launch_path) {
    out_launch_path.clear();
    FilePane& pane = panes_[active_pane_];
    if (pane.entries.empty()) return false;
    if (pane.selected_index < 0 || pane.selected_index >= static_cast<int>(pane.entries.size())) return false;

    const DirEntry chosen = pane.entries[static_cast<size_t>(pane.selected_index)];
    if (chosen.name == "..") {
        return NavigateUp(drives);
    }
    if (chosen.is_dir) {
        pane.current_dir = chosen.full_path;
        pane.selected_index = 0;
        pane.scroll_offset = 0;
        RefreshPane(active_pane_, drives);
        return true;
    }

    std::string ext = GetExtensionLower(chosen.name);
    if (ext == ".xex" || ext == ".xbe") {
        out_launch_path = chosen.full_path;
        return true;
    }
    return false;
}

bool FileManager::CopySelectedToOtherPane(const std::vector<MountedDriveInfo>& drives, std::string& out_msg) {
    const DirEntry* src = SelectedEntry();
    const FilePane& dst_pane = OtherPane();
    if (!src || ActivePane().current_dir.empty()) {
        out_msg = "Select a file or folder inside a drive to copy.";
        return false;
    }
    if (dst_pane.current_dir.empty()) {
        out_msg = "Open a destination folder in the opposite pane first.";
        return false;
    }

    std::string dst_full = JoinPath(dst_pane.current_dir, src->name);
    u64 bytes = 0;
    if (!CopyPathRecursive(src->full_path, dst_full, &bytes)) {
        out_msg = "Copy failed for " + src->name;
        return false;
    }
    RefreshBoth(drives);
    out_msg = "Copied " + src->name + " (" + FormatSizeHuman(bytes) + ")";
    return true;
}

bool FileManager::MoveSelectedToOtherPane(const std::vector<MountedDriveInfo>& drives, std::string& out_msg) {
    const DirEntry* src = SelectedEntry();
    const FilePane& dst_pane = OtherPane();
    if (!src || ActivePane().current_dir.empty()) {
        out_msg = "Select a file or folder inside a drive to move.";
        return false;
    }
    if (dst_pane.current_dir.empty()) {
        out_msg = "Open a destination folder in the opposite pane first.";
        return false;
    }

    std::string dst_full = JoinPath(dst_pane.current_dir, src->name);
    if (!RenameOrMovePath(src->full_path, dst_full)) {
        out_msg = "Move failed for " + src->name;
        return false;
    }
    RefreshBoth(drives);
    out_msg = "Moved " + src->name;
    return true;
}

bool FileManager::DeleteSelected(const std::vector<MountedDriveInfo>& drives, std::string& out_msg) {
    const DirEntry* src = SelectedEntry();
    if (!src || ActivePane().current_dir.empty()) {
        out_msg = "Select a file or folder inside a drive to delete.";
        return false;
    }
    std::string name = src->name;
    if (!DeletePathRecursive(src->full_path)) {
        out_msg = "Delete failed for " + name;
        return false;
    }
    RefreshBoth(drives);
    out_msg = "Deleted " + name;
    return true;
}

bool FileManager::RenameSelected(
    const std::string& new_name,
    const std::vector<MountedDriveInfo>& drives,
    std::string& out_msg
) {
    const DirEntry* src = SelectedEntry();
    if (!src || ActivePane().current_dir.empty()) {
        out_msg = "Select a file or folder inside a drive to rename.";
        return false;
    }
    std::string clean = TrimAscii(new_name);
    if (clean.empty() || clean == "." || clean == ".." ||
        clean.find('/') != std::string::npos || clean.find('\\') != std::string::npos) {
        out_msg = "Invalid filename.";
        return false;
    }
    std::string dst_full = JoinPath(ActivePane().current_dir, clean);
    if (!RenameOrMovePath(src->full_path, dst_full)) {
        out_msg = "Rename failed.";
        return false;
    }
    RefreshBoth(drives);
    out_msg = "Renamed to " + clean;
    return true;
}

bool FileManager::MakeDirectory(
    const std::string& folder_name,
    const std::vector<MountedDriveInfo>& drives,
    std::string& out_msg
) {
    if (ActivePane().current_dir.empty()) {
        out_msg = "Open a drive before creating a folder.";
        return false;
    }
    std::string clean = TrimAscii(folder_name);
    if (clean.empty() || clean == "." || clean == ".." ||
        clean.find('/') != std::string::npos || clean.find('\\') != std::string::npos) {
        out_msg = "Invalid folder name.";
        return false;
    }
    std::string target = JoinPath(ActivePane().current_dir, clean);
    if (!EnsureDir(target)) {
        out_msg = "Could not create folder " + clean;
        return false;
    }
    RefreshBoth(drives);
    out_msg = "Created folder " + clean;
    return true;
}

} // namespace c360
