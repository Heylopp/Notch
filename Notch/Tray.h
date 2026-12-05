#pragma once
// Tray.h -- the NotchNook-style file shelf: folder scan/persistence,
// jumbo shell icons, clipboard-capture chips, rubber-band multi-select,
// and drag-out. Mirrors the Python build's tray_files / _scan_tray_dir /
// _draw_tray_badge / rubber-band + multi-select logic.

#include <windows.h>
#include <string>
#include <vector>
#include <optional>
#include "Renderer.h" // TrayChipView

struct TrayFile {
    std::wstring path;
    std::wstring label;   // display name, middle-elided so the extension stays visible ("Annual R...pdf")
    ULONGLONG added = 0;  // creation time (FILETIME ticks): newest files are listed first
    HICON icon = nullptr; // jumbo (256px ideally) shell icon, cached per-extension
    bool clipboard_badge = false;
    bool selected = false;
};

class Tray {
public:
    // The tray IS a folder: whatever is in it is what the tray shows. Default is
    // %LOCALAPPDATA%/NotchOverlay/Tray; the location is remembered in
    // %LOCALAPPDATA%/NotchOverlay/tray.ini ([tray] dir=...), which the settings menu will write through setDir().
    void init();
    const std::wstring& dir() const { return dir_; }

    // Points the tray at another folder (created if missing) and remembers it. Files already in the old folder
    // stay where they are. Returns false (and changes nothing) if the folder cannot be created.
    // persist=false is for a temporary folder (the local copy of a tray shared by another PC): it is not remembered, so the
    // next start (and restoreSavedDir()) goes back to the folder the user chose.
    bool setDir(const std::wstring& newDir, bool persist = true);

    // The folder the user chose in Settings (tray.ini), or the default one. Does not touch the current folder.
    std::wstring savedDir() const;
    // Back to savedDir() (after a temporary folder).
    bool restoreSavedDir();
    // %LOCALAPPDATA%/NotchOverlay/Tray -- what the tray uses until the user picks another folder.
    static std::wstring defaultDir();

    // Opens the tray folder in Explorer.
    void openFolder() const;

    // Move every file from the current folder into `newDir` (used when the user switches folder and wants the files to come along).
    // Call BEFORE setDir. Returns how many files could not be moved.
    int moveFilesTo(const std::wstring& newDir);

    // Re-reads the folder from disk; call periodically (every ~1.5s, like
    // the Python build's _tray_rescan_timer) since Explorer/other
    // processes can change it out from under us.
    void rescan();

    std::vector<TrayChipView> toChipViews() const;
    int count() const { return (int)files_.size(); }   // every file in the folder (the card shows the first few)
    const std::vector<TrayFile>& files() const { return files_; }

    // Copies a dropped/pasted file into the tray dir; returns the new path.
    std::optional<std::wstring> importFile(const std::wstring& sourcePath);

    // Ctrl+V: pulls whatever's on the OS clipboard (text or image) in as a
    // new chip, marked with the clipboard badge, same as the Python build.
    bool importFromClipboard();

    void toggleSelect(int index, bool additive);
    void rubberBandSelect(const RECT& rectLogical, const std::vector<RECT>& chipRects);
    void clearSelection();
    std::vector<int> selectedIndices() const;
    void deleteSelected(); // removes files from disk + list

    void removeAt(int index); // used after a successful drag-out

private:
    HICON getShellIcon(const std::wstring& path);
    std::wstring elideLabel(const std::wstring& filename) const;
    static std::wstring configPath();
    bool ensureDir(const std::wstring& dir);

    std::wstring dir_;
    std::vector<TrayFile> files_;
};
