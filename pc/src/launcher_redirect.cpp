#include "launcher_redirect.h"

#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/logging.h>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#else
#include <cstdlib>
#include <sys/wait.h>
#include <unistd.h>
#endif

// A command-line flag, not an environment variable: reading those is one of
// the traits antivirus models count against a program (Microsoft flagged the
// 0.1.7 setup with GetEnvironmentVariableW in the game).
REXCVAR_DEFINE_BOOL(from_launcher, false, "Game",
                    "Started by the launcher's Play (it passes --from_launcher)");

void OpenLauncherIfNoGame(const std::filesystem::path& game_data_root) {
  std::error_code ec;
  if (!game_data_root.empty() && std::filesystem::exists(game_data_root, ec)) return;
#ifdef _WIN32
  // Started by the launcher's Play: it already found the game and is waiting
  // for this process, so a second launcher only looked like Play opening the
  // menu again. The exit code tells it what happened.
  if (REXCVAR_GET(from_launcher)) {
    REXLOG_ERROR("No game at game_data_root (from the config, or it couldn't be read)");
    ExitProcess(kNoGameExitCode);
  }
  std::filesystem::path launcher = rex::filesystem::GetExecutableFolder() / "Launcher.exe";
  if (!std::filesystem::exists(launcher, ec)) return;
  ShellExecuteW(nullptr, L"open", launcher.c_str(), nullptr, launcher.parent_path().c_str(),
                SW_SHOWNORMAL);
  ExitProcess(0);
#else
  // Started by the launcher's Play: it already found the game and is waiting
  // for this process.
  if (REXCVAR_GET(from_launcher)) {
    REXLOG_ERROR("No game at game_data_root (from the config, or it couldn't be read)");
    return;
  }
  std::filesystem::path launcher = rex::filesystem::GetExecutableFolder() / "Launcher";
  if (!std::filesystem::exists(launcher, ec)) {
    REXLOG_ERROR(
        "No game data at game_data_root (from fifawc14.toml or the command line). Set "
        "game_data_root to a folder containing default.xex, or to an .iso of the game.");
    return;
  }
  pid_t pid = fork();
  if (pid == 0) {
    std::string path = launcher.string();
    execl(path.c_str(), path.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  if (pid > 0) {
    int status = 0;
    waitpid(pid, &status, 0);
  }
  std::exit(0);
#endif
}
