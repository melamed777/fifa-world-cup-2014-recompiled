// The session report at the top of fifawc14.log: what a bug report needs to know
// without asking the player. Version, processor, memory, screen, power source and
// mode, game data type and the settings in effect.
//
// Players post their logs in public, so nothing here names the person or the PC:
// no paths (settings holding one are left out), no user or computer name.

#include "system_report.h"

#ifdef _WIN32
#include <windows.h>
#include <intrin.h>
#else
#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
#include <cpuid.h>
#endif
#endif

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>

namespace {

// The settings a report always needs, also at their default values.
constexpr const char* kKeySettings[] = {
    "resolution_scale",        "present_effect",        "fullscreen",
    "fullscreen_exclusive",    "video_mode_refresh_rate", "vsync_to_display",
    "frame_rate_floor",        "present_interval_cap",  "present_late_tolerance",
    "anisotropic_override",
};

#ifdef _WIN32
std::string ProcessorName() {
  int regs[4] = {};
  __cpuid(regs, 0x80000000);
  if (uint32_t(regs[0]) < 0x80000004) {
    return "unknown";
  }
  char name[49] = {};
  for (int i = 0; i < 3; ++i) {
    __cpuid(regs, 0x80000002 + i);
    std::memcpy(name + i * 16, regs, 16);
  }
  std::string text(name);
  size_t first = text.find_first_not_of(' ');
  if (first == std::string::npos) {
    return "unknown";
  }
  return text.substr(first, text.find_last_not_of(' ') - first + 1);
}

uint32_t PhysicalCores() {
  DWORD size = 0;
  GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
  if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !size) {
    return 0;
  }
  std::vector<uint8_t> buffer(size);
  auto* info = reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data());
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, info, &size)) {
    return 0;
  }
  uint32_t cores = 0;
  for (DWORD offset = 0; offset < size;) {
    auto* entry =
        reinterpret_cast<SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(buffer.data() + offset);
    ++cores;
    offset += entry->Size;
  }
  return cores;
}

// Laptops hold the GPU and CPU back on battery or in a power-saving mode, which looks
// like the game being slow. The power plan is the classic one (Balanced, High
// performance...); the power mode is the slider in Windows' power settings, which only
// applies to Balanced (PowerGetEffectiveOverlayScheme, Windows 10 1809 and later).
// powrprof.dll is looked up at run time.
std::string PowerState() {
  std::string text;
  SYSTEM_POWER_STATUS status = {};
  if (GetSystemPowerStatus(&status)) {
    bool has_battery = status.BatteryFlag != 128 && status.BatteryFlag != 255;
    if (!has_battery) {
      text = "no battery";
    } else {
      text = status.ACLineStatus == 1 ? "plugged in" : "on battery";
      if (status.BatteryLifePercent <= 100) {
        text += fmt::format(" {}%", status.BatteryLifePercent);
      }
      if (status.SystemStatusFlag & 1) {
        text += ", battery saver on";
      }
    }
  }
  using ActiveSchemeFn = DWORD(WINAPI*)(HKEY, GUID**);
  using OverlaySchemeFn = DWORD(WINAPI*)(GUID*);
  HMODULE powrprof = LoadLibraryExW(L"powrprof.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (powrprof) {
    // The power plan. The power mode slider only applies to the Balanced plan.
    static const GUID kPlanBalanced = {
        0x381b4222, 0xf694, 0x41f0, {0x96, 0x85, 0xff, 0x5b, 0xb2, 0x60, 0xdf, 0x2e}};
    static const GUID kPlanHighPerformance = {
        0x8c5e7fda, 0xe8bf, 0x4a96, {0x9a, 0x85, 0xa6, 0xe2, 0x3a, 0x8c, 0x63, 0x5c}};
    static const GUID kPlanPowerSaver = {
        0xa1841308, 0x3541, 0x4fab, {0xbc, 0x81, 0xf7, 0x15, 0x56, 0xf2, 0x0b, 0x4a}};
    static const GUID kPlanUltimate = {
        0xe9a42b02, 0xd5df, 0x448d, {0xaa, 0x00, 0x03, 0xf1, 0x47, 0x49, 0xeb, 0x61}};
    bool balanced = true;
    auto get_active =
        reinterpret_cast<ActiveSchemeFn>(GetProcAddress(powrprof, "PowerGetActiveScheme"));
    GUID* plan = nullptr;
    if (get_active && get_active(nullptr, &plan) == ERROR_SUCCESS && plan) {
      const char* name = "custom";
      if (IsEqualGUID(*plan, kPlanBalanced)) {
        name = "balanced";
      } else if (IsEqualGUID(*plan, kPlanHighPerformance)) {
        name = "high performance";
      } else if (IsEqualGUID(*plan, kPlanPowerSaver)) {
        name = "power saver";
      } else if (IsEqualGUID(*plan, kPlanUltimate)) {
        name = "ultimate performance";
      }
      balanced = IsEqualGUID(*plan, kPlanBalanced);
      text += fmt::format("{}power plan {}", text.empty() ? "" : ", ", name);
      LocalFree(plan);
    }
    auto get_overlay = reinterpret_cast<OverlaySchemeFn>(
        GetProcAddress(powrprof, "PowerGetEffectiveOverlayScheme"));
    GUID overlay = {};
    if (balanced && get_overlay && get_overlay(&overlay) == ERROR_SUCCESS) {
      static const GUID kBestPerformance = {
          0xded574b5, 0x45a0, 0x4f42, {0x87, 0x37, 0x46, 0x34, 0x5c, 0x09, 0xc2, 0x38}};
      static const GUID kBestEfficiency = {
          0x961cc777, 0x2547, 0x4f9d, {0x81, 0x74, 0x7d, 0x86, 0x18, 0x1b, 0x8a, 0x7a}};
      static const GUID kBetterBattery = {
          0x3af9b8d9, 0x7c97, 0x431d, {0xad, 0x78, 0x34, 0xa8, 0xbf, 0xea, 0x43, 0x9f}};
      const char* mode = "balanced";
      if (IsEqualGUID(overlay, kBestPerformance)) {
        mode = "best performance";
      } else if (IsEqualGUID(overlay, kBestEfficiency)) {
        mode = "best power efficiency";
      } else if (IsEqualGUID(overlay, kBetterBattery)) {
        mode = "better battery";
      }
      text += fmt::format("{}power mode {}", text.empty() ? "" : ", ", mode);
    }
    FreeLibrary(powrprof);
  }
  return text.empty() ? "unknown" : text;
}
#else
std::string Trim(std::string_view value) {
  size_t first = value.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) return {};
  size_t last = value.find_last_not_of(" \t\r\n");
  return std::string(value.substr(first, last - first + 1));
}

std::string ReadFirstLine(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::string line;
  if (!std::getline(in, line)) return {};
  return Trim(line);
}

std::string ProcessorName() {
  std::ifstream in("/proc/cpuinfo");
  std::string line;
  while (std::getline(in, line)) {
    size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    std::string key = Trim(std::string_view(line).substr(0, colon));
    if (key == "model name" || key == "Processor" || key == "Hardware") {
      std::string value = Trim(std::string_view(line).substr(colon + 1));
      if (!value.empty()) return value;
    }
  }
#if defined(__linux__) && (defined(__x86_64__) || defined(__i386__))
  unsigned regs[4] = {};
  if (__get_cpuid(0x80000000, &regs[0], &regs[1], &regs[2], &regs[3]) &&
      regs[0] >= 0x80000004) {
    char name[49] = {};
    for (unsigned i = 0; i < 3; ++i) {
      __get_cpuid(0x80000002u + i, &regs[0], &regs[1], &regs[2], &regs[3]);
      std::memcpy(name + i * 16, regs, 16);
    }
    return Trim(name);
  }
#endif
  return "unknown";
}

uint32_t PhysicalCores() {
  std::ifstream in("/proc/cpuinfo");
  if (!in) return std::thread::hardware_concurrency();
  std::set<std::string> cores;
  int logical = 0;
  std::string physical, core;
  auto flush = [&] {
    if (!physical.empty() && !core.empty()) cores.insert(physical + ":" + core);
    physical.clear();
    core.clear();
  };
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty()) {
      flush();
      continue;
    }
    size_t colon = line.find(':');
    if (colon == std::string::npos) continue;
    std::string key = Trim(std::string_view(line).substr(0, colon));
    std::string value = Trim(std::string_view(line).substr(colon + 1));
    if (key == "processor") {
      ++logical;
    } else if (key == "physical id") {
      physical = value;
    } else if (key == "core id") {
      core = value;
    }
  }
  flush();
  if (!cores.empty()) return static_cast<uint32_t>(cores.size());
  if (logical > 0) return static_cast<uint32_t>(logical);
  return std::thread::hardware_concurrency();
}

std::string PowerState() {
  std::string text;
  bool has_battery = false;
  std::error_code ec;
  for (std::filesystem::directory_iterator it("/sys/class/power_supply", ec), end;
       !ec && it != end; it.increment(ec)) {
    const std::filesystem::path& dir = it->path();
    std::string type = ReadFirstLine(dir / "type");
    if (type == "Battery") {
      std::string present = ReadFirstLine(dir / "present");
      if (present == "0") continue;
      has_battery = true;
      std::string status = ReadFirstLine(dir / "status");
      std::string capacity = ReadFirstLine(dir / "capacity");
      if (status == "Charging" || status == "Full") {
        text = "plugged in";
      } else if (status == "Discharging") {
        text = "on battery";
      } else if (!status.empty()) {
        text = status;
      }
      if (!capacity.empty()) {
        text += fmt::format(" {}%", capacity);
      }
      if (status == "Discharging") {
        std::string power_save = ReadFirstLine(dir / "power_save");
        if (power_save == "1") text += ", power save on";
      }
      break;
    }
  }
  if (!has_battery) {
    // Desktop or a handheld where the battery is exposed differently: still
    // report the AC adapter state if sysfs has one.
    bool online = false;
    bool found_mains = false;
    for (std::filesystem::directory_iterator it("/sys/class/power_supply", ec), end;
         !ec && it != end; it.increment(ec)) {
      if (ReadFirstLine(it->path() / "type") == "Mains") {
        found_mains = true;
        if (ReadFirstLine(it->path() / "online") == "1") online = true;
      }
    }
    if (found_mains) {
      text = online ? "plugged in" : "on battery";
    } else {
      text = "no battery";
    }
  }
  std::string profile = ReadFirstLine("/sys/firmware/acpi/platform_profile");
  if (!profile.empty()) {
    text += fmt::format("{}platform profile {}", text.empty() ? "" : ", ", profile);
  }
  std::string governor = ReadFirstLine("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor");
  if (!governor.empty()) {
    text += fmt::format("{}governor {}", text.empty() ? "" : ", ", governor);
  }
  return text.empty() ? "unknown" : text;
}

uint64_t MemoryKb(const char* key) {
  std::ifstream in("/proc/meminfo");
  std::string line;
  while (std::getline(in, line)) {
    if (line.compare(0, std::strlen(key), key) != 0) continue;
    size_t colon = line.find(':');
    if (colon == std::string::npos) return 0;
    std::istringstream value(line.substr(colon + 1));
    uint64_t kb = 0;
    value >> kb;
    return kb;
  }
  return 0;
}
#endif

bool HoldsPath(std::string_view value) {
  return value.find('/') != std::string_view::npos || value.find('\\') != std::string_view::npos;
}

std::string Settings() {
  std::vector<std::string> names(std::begin(kKeySettings), std::end(kKeySettings));
  for (const std::string& name : rex::cvar::ListModifiedFlags()) {
    const rex::cvar::FlagEntry* flag = rex::cvar::GetFlagInfo(name);
    // The keyboard layout is long and says little.
    if (flag && flag->category.find("Input") == std::string::npos &&
        name.rfind("mnk_", 0) != 0 && name != "from_launcher" &&
        std::find(names.begin(), names.end(), name) == names.end()) {
      names.push_back(name);
    }
  }
  std::string text;
  for (const std::string& name : names) {
    if (!rex::cvar::GetFlagInfo(name)) {
      continue;
    }
    std::string value = rex::cvar::GetFlagByName(name);
    if (!HoldsPath(value)) {
      text += fmt::format(" {}={}", name, value);
    }
  }
  return text;
}

}  // namespace

void LogSystemReport(const std::filesystem::path& game_data_root) {
  REXLOG_INFO("2014 FIFA World Cup Brazil: Recompiled {}", GAME_VERSION);
#ifdef _WIN32
  SYSTEM_INFO system = {};
  GetNativeSystemInfo(&system);
  REXLOG_INFO("processor: {}, {} cores, {} threads", ProcessorName(), PhysicalCores(),
              system.dwNumberOfProcessors);
  MEMORYSTATUSEX memory = {sizeof(memory)};
  if (GlobalMemoryStatusEx(&memory)) {
    REXLOG_INFO("memory: {} MB, {} MB free", memory.ullTotalPhys >> 20, memory.ullAvailPhys >> 20);
  }
  REXLOG_INFO("screen: {}x{}", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
#else
  REXLOG_INFO("processor: {}, {} cores, {} threads", ProcessorName(), PhysicalCores(),
              std::thread::hardware_concurrency());
  uint64_t total_kb = MemoryKb("MemTotal");
  uint64_t available_kb = MemoryKb("MemAvailable");
  if (total_kb) {
    REXLOG_INFO("memory: {} MB, {} MB free", total_kb >> 10, available_kb >> 10);
  }
  int screen_w = 0, screen_h = 0;
  if (const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(SDL_GetPrimaryDisplay())) {
    screen_w = mode->w;
    screen_h = mode->h;
  }
  REXLOG_INFO("screen: {}x{}", screen_w, screen_h);
#endif
  REXLOG_INFO("power: {}", PowerState());
  std::error_code ec;
  REXLOG_INFO("game data: {}",
              std::filesystem::is_directory(game_data_root, ec) ? "folder" : "disc image");
  REXLOG_INFO("settings:{}", Settings());
}
