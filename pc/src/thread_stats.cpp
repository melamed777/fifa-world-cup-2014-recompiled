// Per-thread CPU use, for finding which thread limits the frame rate.
//
// With log_thread_cpu = N (seconds), a background thread logs every N seconds
// the process threads that used at least 10% of a core in that window, busiest
// first, by name ("thread cpu:"). The game's own threads and the runtime's (GPU
// command processor, audio, vblank) are named, so a thread pinned near 100% in
// slow scenes is the one to optimise.

#include "thread_stats.h"

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#else
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include <rex/cvar.h>
#include <rex/logging.h>

// On by default (every 30 s): players send logs, and a thread pinned near 100%
// (heat, low frame rates) is then in them.
REXCVAR_DEFINE_INT32(log_thread_cpu, 30, "Debug",
                     "Every N seconds log the threads that used at least 10% of a core, by "
                     "name. 0 = off.")
    .range(0, 3600);

namespace {

#ifdef _WIN32
uint64_t FileTimeTo100ns(const FILETIME& time) {
  return (uint64_t(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

std::string ThreadName(HANDLE thread) {
  PWSTR description = nullptr;
  std::string name;
  if (SUCCEEDED(GetThreadDescription(thread, &description)) && description) {
    int length = WideCharToMultiByte(CP_UTF8, 0, description, -1, nullptr, 0, nullptr, nullptr);
    if (length > 1) {
      name.resize(length - 1);
      WideCharToMultiByte(CP_UTF8, 0, description, -1, name.data(), length, nullptr, nullptr);
    }
    LocalFree(description);
  }
  return name.empty() ? "(unnamed)" : name;
}

void Run(int interval_seconds) {
  DWORD process_id = GetCurrentProcessId();
  std::unordered_map<DWORD, uint64_t> previous_cpu;
  auto previous_wall = std::chrono::steady_clock::now();
  uint64_t previous_idle = 0, previous_total = 0, previous_game = 0;
  auto read_pc_times = [](uint64_t& idle, uint64_t& total, uint64_t& game) {
    FILETIME idle_time, kernel_time, user_time, creation, exit, process_kernel, process_user;
    if (!GetSystemTimes(&idle_time, &kernel_time, &user_time) ||
        !GetProcessTimes(GetCurrentProcess(), &creation, &exit, &process_kernel, &process_user)) {
      return false;
    }
    idle = FileTimeTo100ns(idle_time);
    total = FileTimeTo100ns(kernel_time) + FileTimeTo100ns(user_time);
    game = FileTimeTo100ns(process_kernel) + FileTimeTo100ns(process_user);
    return true;
  };
  read_pc_times(previous_idle, previous_total, previous_game);
  while (true) {
    std::this_thread::sleep_for(std::chrono::seconds(interval_seconds));
    auto now = std::chrono::steady_clock::now();
    double wall_100ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - previous_wall).count() / 100.0;
    previous_wall = now;

    struct Entry {
      double percent;
      DWORD id;
      std::string name;
    };
    std::vector<Entry> busy;
    std::unordered_map<DWORD, uint64_t> current_cpu;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
      continue;
    }
    THREADENTRY32 entry = {sizeof(entry)};
    for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry)) {
      if (entry.th32OwnerProcessID != process_id) {
        continue;
      }
      HANDLE thread = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ThreadID);
      if (!thread) {
        continue;
      }
      FILETIME creation, exit, kernel, user;
      if (GetThreadTimes(thread, &creation, &exit, &kernel, &user)) {
        uint64_t cpu = FileTimeTo100ns(kernel) + FileTimeTo100ns(user);
        current_cpu[entry.th32ThreadID] = cpu;
        auto previous = previous_cpu.find(entry.th32ThreadID);
        if (previous != previous_cpu.end() && wall_100ns > 0) {
          double percent = (cpu - previous->second) * 100.0 / wall_100ns;
          if (percent >= 10.0) {
            busy.push_back({percent, entry.th32ThreadID, ThreadName(thread)});
          }
        }
      }
      CloseHandle(thread);
    }
    CloseHandle(snapshot);
    previous_cpu = std::move(current_cpu);

    std::sort(busy.begin(), busy.end(),
              [](const Entry& a, const Entry& b) { return a.percent > b.percent; });
    std::string text;
    for (const Entry& thread : busy) {
      text += fmt::format("  {} [t{}] {:.0f}%", thread.name, thread.id, thread.percent);
    }
    REXLOG_INFO("thread cpu ({} s):{}", interval_seconds, text.empty() ? " all under 10%" : text);

    // The whole PC next to the game: a full processor with no single thread
    // pinned means too few cores, or something else using them.
    uint64_t idle, total, game;
    if (read_pc_times(idle, total, game)) {
      uint64_t total_delta = total - previous_total;
      if (previous_total && total_delta) {
        MEMORYSTATUSEX memory = {sizeof(memory)};
        GlobalMemoryStatusEx(&memory);
        REXLOG_INFO("pc load ({} s): processor {:.0f}%, the game {:.0f}% of that total; memory {}% in use",
                    interval_seconds, (total_delta - (idle - previous_idle)) * 100.0 / total_delta,
                    (game - previous_game) * 100.0 / total_delta, memory.dwMemoryLoad);
      }
      previous_idle = idle;
      previous_total = total;
      previous_game = game;
    }
  }
}
#else
const long kClockTicks = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;

uint64_t TicksTo100ns(uint64_t ticks) {
  return ticks * 10000000ull / static_cast<uint64_t>(kClockTicks);
}

std::string Trim(std::string_view value) {
  size_t first = value.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) return {};
  size_t last = value.find_last_not_of(" \t\r\n");
  return std::string(value.substr(first, last - first + 1));
}

// Reads utime + stime from /proc/self/stat or /proc/self/task/<tid>/stat. The
// comm field (field 2) can contain spaces and parentheses, so it's skipped by
// finding the last ')'.
bool ReadThreadTicks(const std::filesystem::path& stat_path, uint64_t& cpu_ticks) {
  std::ifstream in(stat_path);
  std::string line;
  if (!std::getline(in, line)) return false;
  size_t close = line.rfind(')');
  if (close == std::string::npos) return false;
  std::istringstream fields(line.substr(close + 1));
  // Fields after comm: state (3), ... utime (14), stime (15).
  std::string token;
  uint64_t utime = 0, stime = 0;
  for (int field = 3; field <= 15; ++field) {
    if (!(fields >> token)) return false;
    if (field == 14) utime = std::strtoull(token.c_str(), nullptr, 10);
    if (field == 15) stime = std::strtoull(token.c_str(), nullptr, 10);
  }
  cpu_ticks = utime + stime;
  return true;
}

std::string ThreadName(const std::filesystem::path& task_dir) {
  std::ifstream in(task_dir / "comm");
  std::string line;
  if (!std::getline(in, line)) return "(unnamed)";
  std::string name = Trim(line);
  return name.empty() ? "(unnamed)" : name;
}

// Whole-system CPU times from the first line of /proc/stat, in 100 ns units.
bool ReadSystemTimes(uint64_t& idle_100ns, uint64_t& total_100ns) {
  std::ifstream in("/proc/stat");
  std::string line;
  if (!std::getline(in, line) || line.compare(0, 4, "cpu ") != 0) return false;
  std::istringstream values(line.substr(4));
  uint64_t fields[10] = {};
  for (uint64_t& field : fields) {
    if (!(values >> field)) break;
  }
  // user nice system idle iowait irq softirq steal guest guest_nice. The guest
  // times are already included in user and nice.
  uint64_t idle = fields[3] + fields[4];
  uint64_t total = 0;
  for (int i = 0; i < 8; ++i) total += fields[i];
  idle_100ns = TicksTo100ns(idle);
  total_100ns = TicksTo100ns(total);
  return true;
}

// Percentage of RAM in use from /proc/meminfo.
uint32_t MemoryLoadPercent() {
  std::ifstream in("/proc/meminfo");
  uint64_t total = 0, available = 0;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream values(line);
    std::string key;
    uint64_t kb = 0;
    if (!(values >> key >> kb)) continue;
    if (key == "MemTotal:") total = kb;
    else if (key == "MemAvailable:") available = kb;
  }
  if (!total) return 0;
  if (available > total) available = total;
  return static_cast<uint32_t>((total - available) * 100 / total);
}

void Run(int interval_seconds) {
  std::unordered_map<uint64_t, uint64_t> previous_cpu;
  auto previous_wall = std::chrono::steady_clock::now();
  uint64_t previous_idle = 0, previous_total = 0, previous_game = 0;
  auto read_pc_times = [](uint64_t& idle, uint64_t& total, uint64_t& game) {
    if (!ReadSystemTimes(idle, total)) return false;
    uint64_t game_ticks = 0;
    if (!ReadThreadTicks("/proc/self/stat", game_ticks)) return false;
    game = TicksTo100ns(game_ticks);
    return true;
  };
  read_pc_times(previous_idle, previous_total, previous_game);
  while (true) {
    std::this_thread::sleep_for(std::chrono::seconds(interval_seconds));
    auto now = std::chrono::steady_clock::now();
    double wall_100ns =
        std::chrono::duration_cast<std::chrono::nanoseconds>(now - previous_wall).count() / 100.0;
    previous_wall = now;

    struct Entry {
      double percent;
      uint64_t id;
      std::string name;
    };
    std::vector<Entry> busy;
    std::unordered_map<uint64_t, uint64_t> current_cpu;
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/proc/self/task", ec), end; !ec && it != end;
         it.increment(ec)) {
      const std::string id_text = it->path().filename().string();
      if (id_text.empty() ||
          !std::all_of(id_text.begin(), id_text.end(),
                       [](unsigned char c) { return c >= '0' && c <= '9'; })) {
        continue;
      }
      const uint64_t id = std::strtoull(id_text.c_str(), nullptr, 10);
      uint64_t ticks = 0;
      if (!ReadThreadTicks(it->path() / "stat", ticks)) continue;
      uint64_t cpu = TicksTo100ns(ticks);
      current_cpu[id] = cpu;
      auto previous = previous_cpu.find(id);
      if (previous != previous_cpu.end() && wall_100ns > 0) {
        double percent = (cpu - previous->second) * 100.0 / wall_100ns;
        if (percent >= 10.0) {
          busy.push_back({percent, id, ThreadName(it->path())});
        }
      }
    }
    previous_cpu = std::move(current_cpu);

    std::sort(busy.begin(), busy.end(),
              [](const Entry& a, const Entry& b) { return a.percent > b.percent; });
    std::string text;
    for (const Entry& thread : busy) {
      text += fmt::format("  {} [t{}] {:.0f}%", thread.name, thread.id, thread.percent);
    }
    REXLOG_INFO("thread cpu ({} s):{}", interval_seconds, text.empty() ? " all under 10%" : text);

    // The whole PC next to the game: a full processor with no single thread
    // pinned means too few cores, or something else using them.
    uint64_t idle, total, game;
    if (read_pc_times(idle, total, game)) {
      uint64_t total_delta = total - previous_total;
      if (previous_total && total_delta) {
        REXLOG_INFO("pc load ({} s): processor {:.0f}%, the game {:.0f}% of that total; memory {}% in use",
                    interval_seconds, (total_delta - (idle - previous_idle)) * 100.0 / total_delta,
                    (game - previous_game) * 100.0 / total_delta, MemoryLoadPercent());
      }
      previous_idle = idle;
      previous_total = total;
      previous_game = game;
    }
  }
}
#endif

}  // namespace

void StartThreadCpuLog() {
  int interval_seconds = REXCVAR_GET(log_thread_cpu);
  if (interval_seconds > 0) {
    std::thread(Run, interval_seconds).detach();
  }
}
