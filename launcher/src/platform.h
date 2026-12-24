// Linux platform services for the launcher (SDL3 window/dialogs, XDG paths,
// monitor queries, desktop shortcuts and opening files/URLs).
#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

struct SDL_Window;

namespace launcher::platform {

// Synchronous file/folder pickers (empty path if cancelled).
std::filesystem::path PickFile(SDL_Window* window, const std::string& title,
                               const std::string& filter_name,
                               const std::string& filter_pattern);
std::filesystem::path PickFolder(SDL_Window* window, const std::string& title);

// Opens a folder/file or a URL with the desktop's default application.
void OpenPath(const std::filesystem::path& path);
void OpenUrl(const std::string& url);

int MonitorCount();
std::pair<int, int> ScreenSize(int monitor);
int ScreenRefreshHz(int monitor);

bool StartedByRecompLauncher();
std::filesystem::path ExeFolder();
std::filesystem::path UserDataFolder();

// Finds an installed font by file name (e.g. "DejaVuSans.ttf").
std::filesystem::path FindSystemFont(const std::vector<std::string>& names);

bool HasDesktopShortcut();
bool CreateDesktopShortcut(const std::filesystem::path& data_folder);

}  // namespace launcher::platform
