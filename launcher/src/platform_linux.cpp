#include "platform.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <thread>
#include <unordered_map>

#include <unistd.h>
#include <sys/wait.h>

#include "log.h"

namespace launcher::platform {

namespace fs = std::filesystem;

namespace {

std::string Lower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return char(std::tolower(c)); });
  return text;
}

std::string Env(const char* name) {
  const char* value = std::getenv(name);
  return value ? value : "";
}

std::vector<SDL_DisplayID> Displays() {
  std::vector<SDL_DisplayID> displays;
  int count = 0;
  SDL_DisplayID* ids = SDL_GetDisplays(&count);
  if (ids) {
    displays.assign(ids, ids + count);
    SDL_free(ids);
  }
  const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
  auto primary_it = std::find(displays.begin(), displays.end(), primary);
  if (primary_it != displays.end() && primary_it != displays.begin()) {
    std::iter_swap(displays.begin(), primary_it);
  }
  return displays;
}

// Starts a helper program (xdg-open) without blocking the caller.
void SpawnDetached(const std::vector<std::string>& args) {
  if (args.empty()) return;
  pid_t pid = fork();
  if (pid == 0) {
    std::vector<char*> argv;
    argv.reserve(args.size() + 1);
    for (const std::string& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    execvp(argv[0], argv.data());
    _exit(127);
  }
  if (pid > 0) {
    std::thread([pid] {
      int status = 0;
      waitpid(pid, &status, 0);
    }).detach();
  }
}

struct DialogState {
  std::mutex mutex;
  std::condition_variable done_cv;
  bool done = false;
  fs::path path;
};

void SDLCALL DialogCallback(void* userdata, const char* const* filelist, int) {
  auto* state = static_cast<DialogState*>(userdata);
  {
    std::lock_guard lock(state->mutex);
    if (filelist && filelist[0] && *filelist[0]) state->path = fs::u8path(filelist[0]);
    state->done = true;
  }
  state->done_cv.notify_all();
}

fs::path RunDialog(SDL_FileDialogType type, SDL_Window* window, const std::string& title,
                   const SDL_DialogFileFilter* filters, int filter_count) {
  DialogState state;
  SDL_PropertiesID props = SDL_CreateProperties();
  if (!props) return {};
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, title.c_str());
  SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, window);
  if (filters && filter_count > 0) {
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER,
                           const_cast<SDL_DialogFileFilter*>(filters));
    SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, filter_count);
  }
  SDL_ShowFileDialogWithProperties(type, DialogCallback, &state, props);
  SDL_DestroyProperties(props);

  // The portal/zenity backend may answer from another thread, and the portal
  // needs SDL's event loop pumped while it waits.
  for (;;) {
    {
      std::lock_guard lock(state.mutex);
      if (state.done) break;
    }
    SDL_PumpEvents();
    SDL_Delay(10);
  }
  std::lock_guard lock(state.mutex);
  return state.path;
}

const std::vector<fs::path>& FontIndex() {
  static const std::vector<fs::path> files = [] {
    std::vector<fs::path> found;
    std::vector<fs::path> roots = {"/usr/share/fonts", "/usr/local/share/fonts",
                                   "/run/current-system/sw/share/fonts"};
    const std::string home = Env("HOME");
    if (!home.empty()) {
      roots.push_back(fs::path(home) / ".local/share/fonts");
      roots.push_back(fs::path(home) / ".fonts");
    }
    for (const fs::path& root : roots) {
      std::error_code ec;
      if (!fs::is_directory(root, ec)) continue;
      for (auto it = fs::recursive_directory_iterator(root, ec);
           it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (it->is_regular_file(ec)) found.push_back(it->path());
      }
    }
    return found;
  }();
  return files;
}

fs::path DesktopFolder() {
  const std::string xdg = Env("XDG_DESKTOP_DIR");
  if (!xdg.empty()) return fs::u8path(xdg);
  const std::string home = Env("HOME");
  return home.empty() ? fs::path() : fs::path(home) / "Desktop";
}

fs::path DesktopShortcutPath() {
  fs::path desktop = DesktopFolder();
  if (desktop.empty()) return {};
  return desktop / "2014 FIFA World Cup Brazil - Recompiled.desktop";
}

}  // namespace

fs::path PickFile(SDL_Window* window, const std::string& title, const std::string& filter_name,
                  const std::string& filter_pattern) {
  SDL_DialogFileFilter filters[2] = {{filter_name.c_str(), filter_pattern.c_str()},
                                     {"All files", "*"}};
  return RunDialog(SDL_FILEDIALOG_OPENFILE, window, title, filters, 2);
}

fs::path PickFolder(SDL_Window* window, const std::string& title) {
  return RunDialog(SDL_FILEDIALOG_OPENFOLDER, window, title, nullptr, 0);
}

void OpenPath(const fs::path& path) {
  std::error_code ec;
  fs::create_directories(path, ec);
  std::u8string text = path.u8string();
  SpawnDetached({"xdg-open", std::string(reinterpret_cast<const char*>(text.c_str()))});
}

void OpenUrl(const std::string& url) { SpawnDetached({"xdg-open", url}); }

int MonitorCount() { return int(Displays().size()); }

std::pair<int, int> ScreenSize(int monitor) {
  std::vector<SDL_DisplayID> displays = Displays();
  if (displays.empty()) return {1920, 1080};
  size_t index = monitor >= 1 && size_t(monitor) <= displays.size() ? size_t(monitor - 1) : 0;
  const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(displays[index]);
  if (!mode) return {1920, 1080};
  float density = mode->pixel_density > 0.0f ? mode->pixel_density : 1.0f;
  return {int(float(mode->w) * density + 0.5f), int(float(mode->h) * density + 0.5f)};
}

int ScreenRefreshHz(int monitor) {
  std::vector<SDL_DisplayID> displays = Displays();
  if (displays.empty()) return 0;
  size_t index = monitor >= 1 && size_t(monitor) <= displays.size() ? size_t(monitor - 1) : 0;
  const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(displays[index]);
  if (!mode || mode->refresh_rate <= 1.0f) return 0;
  return int(mode->refresh_rate + 0.5f);
}

bool StartedByRecompLauncher() { return !Env("RECOMPLAUNCHER").empty(); }

fs::path ExeFolder() {
  std::error_code ec;
  fs::path exe = fs::read_symlink("/proc/self/exe", ec);
  if (ec || exe.empty()) return fs::current_path(ec);
  return exe.parent_path();
}

fs::path UserDataFolder() {
  const std::string xdg = Env("XDG_DATA_HOME");
  const std::string home = Env("HOME");
  fs::path base;
  if (!xdg.empty()) {
    base = fs::u8path(xdg);
  } else if (!home.empty()) {
    base = fs::path(home) / ".local" / "share";
  } else {
    base = fs::current_path();
  }
  fs::path folder = base / "2014 FIFA World Cup Brazil";
  fs::path old = base / "fifawc14";
  std::error_code ec;
  if (!fs::exists(folder, ec) && fs::is_directory(old, ec)) {
    fs::rename(old, folder, ec);
    Log("saves moved to %s%s", folder.u8string().c_str(), ec ? " (failed)" : "");
  }
  return folder;
}

fs::path FindSystemFont(const std::vector<std::string>& names) {
  for (const std::string& name : names) {
    const std::string wanted = Lower(name);
    for (const fs::path& file : FontIndex()) {
      if (Lower(file.filename().string()) == wanted) return file;
    }
  }
  return {};
}

bool HasDesktopShortcut() {
  std::error_code ec;
  fs::path shortcut = DesktopShortcutPath();
  return !shortcut.empty() && fs::exists(shortcut, ec);
}

bool CreateDesktopShortcut(const fs::path& data_folder) {
  if (HasDesktopShortcut()) return true;
  fs::path shortcut = DesktopShortcutPath();
  if (shortcut.empty()) return false;
  std::error_code ec;
  fs::create_directories(shortcut.parent_path(), ec);
  fs::path exe = ExeFolder() / "Launcher";
  if (!fs::exists(exe, ec)) exe = ExeFolder() / "fifawc14-launcher";
  if (!fs::exists(exe, ec)) return false;
  std::string exec = exe.string();
  auto quote = [](std::string text) {
    std::string out = "\"";
    for (char c : text) {
      if (c == '"' || c == '\\' || c == '`' || c == '$') out += '\\';
      out += c;
    }
    out += "\"";
    return out;
  };
  std::ofstream out(shortcut, std::ios::trunc);
  if (!out) return false;
  out << "[Desktop Entry]\n"
      << "Type=Application\n"
      << "Name=2014 FIFA World Cup Brazil: Recompiled\n"
      << "Comment=2014 FIFA World Cup Brazil: Recompiled\n"
      << "Exec=" << quote(exec) << "\n"
      << "Path=" << quote(exe.parent_path().string()) << "\n";
  fs::path icon = data_folder / "icon.ico";
  if (fs::exists(icon, ec)) out << "Icon=" << icon.string() << "\n";
  out << "Terminal=false\n"
      << "Categories=Game;\n";
  out.close();
  if (!out) return false;
  fs::permissions(shortcut, fs::perms::owner_all | fs::perms::group_read | fs::perms::others_read,
                  fs::perm_options::add, ec);
  return true;
}

}  // namespace launcher::platform
