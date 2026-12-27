#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace files {

struct AppInfo {
    std::string id;          // e.g. "org.gnome.TextEditor.desktop"
    std::string name;        // e.g. "Text Editor"
    std::string icon;        // e.g. "org.gnome.TextEditor"
    std::string exec;        // e.g. "gnome-text-editor %U"
    std::string desktopPath; // e.g. "/usr/share/applications/org.gnome.TextEditor.desktop"
    bool isDefault = false;
};

class DesktopApps {
public:
    static DesktopApps &instance();

    // Returns installed applications capable of opening this MIME type
    std::vector<AppInfo> appsFor(const std::string &mime, const std::string &filePath = "");

    // The default app for this MIME type (empty if none)
    AppInfo defaultApp(const std::string &mime, const std::string &filePath = "");

    // Launch a file with the specified desktop file or ID
    static bool launch(const std::string &desktopPathOrId, const std::string &filePath);
    static bool launch(const std::string &desktopPathOrId, const std::vector<std::string> &filePaths);
    static std::vector<std::string> launchCommand(const std::string &desktopPathOrId, const std::vector<std::string> &filePaths);

    // Set default application for a MIME type
    bool setDefaultApp(const std::string &mime, const std::string &desktopId);

    // Reload desktop associations
    void reloadAssociations();

private:
    DesktopApps();
    void loadAssociations();

    std::vector<std::string> appDirs_;
    bool associationsLoaded_ = false;

    // MIME -> list of desktop IDs
    std::unordered_map<std::string, std::vector<std::string>> defaults_;
    std::unordered_map<std::string, std::vector<std::string>> added_;
    std::unordered_map<std::string, std::vector<std::string>> removed_;
    std::unordered_map<std::string, std::vector<std::string>> cache_;

    // Desktop ID -> AppInfo cache
    std::unordered_map<std::string, AppInfo> appCache_;

    AppInfo findApp(const std::string &rawId);
};

}  // namespace files
