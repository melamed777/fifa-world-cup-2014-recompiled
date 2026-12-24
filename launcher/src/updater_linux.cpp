#include "updater.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#include "log.h"

namespace launcher {

namespace fs = std::filesystem;

InstallKind DetectInstallKind(const fs::path& game_folder) {
  std::error_code ec;
  if (fs::exists(game_folder / "portable.txt", ec)) return InstallKind::kPortable;
  if (fs::exists(game_folder / "fifawc14.toml", ec)) return InstallKind::kDeveloper;
  return InstallKind::kInstalled;
}

bool IsNewerVersion(const std::string& candidate, const std::string& current) {
  auto parts = [](const std::string& version) {
    std::vector<long> numbers;
    std::istringstream stream(version);
    std::string part;
    while (std::getline(stream, part, '.')) numbers.push_back(std::strtol(part.c_str(), nullptr, 10));
    numbers.resize(4, 0);
    return numbers;
  };
  return parts(candidate) > parts(current);
}

std::optional<Release> CheckForUpdate(const std::string&, const std::string&) {
  // The Linux build is built from source; Windows release installers do not
  // apply here. Keep the same menu code, just never offer a Windows update.
  return std::nullopt;
}

fs::path UpdateWorkFolder() {
  const char* temp = std::getenv("TMPDIR");
  return fs::path(temp && *temp ? temp : "/tmp") / "fifa-world-cup-2014-recompiled-update";
}

void CleanUpAfterUpdate(const fs::path& game_folder) {
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(game_folder, ec)) {
    if (entry.path().extension() == ".old") fs::remove(entry.path(), ec);
  }
  fs::remove_all(UpdateWorkFolder(), ec);
}

UpdateJob::UpdateJob(Release release, InstallKind kind, fs::path game_folder)
    : release_(std::move(release)), kind_(kind), game_folder_(std::move(game_folder)) {
  work_ = UpdateWorkFolder();
  error_ = "Updates are not available in the Linux build.";
  state_ = State::kFailed;
}

UpdateJob::~UpdateJob() = default;

std::string UpdateJob::error() const {
  std::lock_guard lock(error_mutex_);
  return error_;
}

bool UpdateJob::Finish() { return false; }

}  // namespace launcher
