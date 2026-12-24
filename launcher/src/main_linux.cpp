// The Linux launcher: the same game-styled ImGui menu as the Windows launcher
// (ui.cpp/setup.cpp), drawn with SDL3 + OpenGL3 instead of Win32 + Direct3D 11.
//
//   Launcher [--game-folder <folder with fifawc14>] [--screenshot <png>]
//            [--commands down,accept,...] [--audio-report <txt>]
//            [--offer <folder|iso>] [--icon <ico>]

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <png.h>

#include <imgui.h>
#include <imgui_impl_opengl3.h>
#include <imgui_impl_sdl3.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "about.h"
#include "audio.h"
#include "controllers.h"
#include "game_check.h"
#include "game_files.h"
#include "game_source.h"
#include "i18n.h"
#include "icon.h"
#include "log.h"
#include "platform.h"
#include "settings.h"
#include "setup.h"
#include "textures.h"
#include "ui.h"
#include "updater.h"
#include "virtual_keys.h"
#include "watchdog.h"

namespace fs = std::filesystem;

namespace {

constexpr const char* kAppName = "2014 FIFA World Cup Brazil: Recompiled";

SDL_Window* g_window = nullptr;
SDL_GLContext g_gl_context = nullptr;
TextureDevice g_texture_device;
launcher::Ui* g_ui = nullptr;
launcher::Setup* g_setup = nullptr;
launcher::Audio* g_audio = nullptr;
launcher::Controllers g_controllers;
pid_t g_game_pid = -1;
fs::path g_game_log;
uintmax_t g_game_log_start = 0;
bool g_quit_requested = false;
bool g_focused = true;
int g_windowed_x = 0, g_windowed_y = 0, g_windowed_w = 1100, g_windowed_h = 700;
bool g_windowed_valid = false;

void ShowError(const std::string& text) {
  launcher::Log("error: %s", text.c_str());
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, kAppName, text.c_str(), g_window);
}

std::string Utf8(const fs::path& path) {
  std::u8string text = path.u8string();
  return std::string(reinterpret_cast<const char*>(text.data()), text.size());
}

// The game's data folder from fifawc14.toml (game_data_root = "..." or '...').
fs::path GameDataRoot(const fs::path& data_folder) {
  std::ifstream config(data_folder / "fifawc14.toml");
  std::string line;
  std::regex pattern(R"re(^\s*game_data_root\s*=\s*(?:"([^"]*)"|'([^']*)'))re");
  std::smatch match;
  while (std::getline(config, line)) {
    if (std::regex_search(line, match, pattern)) {
      return fs::u8path(match[1].matched ? match[1].str() : match[2].str());
    }
  }
  return {};
}

fs::path UserFolder() { return launcher::platform::UserDataFolder(); }

fs::path DataFolder(const fs::path& game_folder) {
  std::error_code ec;
  if (fs::exists(game_folder / "portable.txt", ec) ||
      fs::exists(game_folder / "fifawc14.toml", ec)) {
    return game_folder;
  }
  fs::path folder = UserFolder();
  fs::create_directories(folder, ec);
  return folder;
}

fs::path SavesFolder(const fs::path& game_folder) {
  std::error_code ec;
  if (fs::exists(game_folder / "portable.txt", ec)) return game_folder / "saves";
  return UserFolder();
}

// fifawc14.toml: created if missing, and given the settings the game needs on
// Linux (the same game fixes as Windows, with Vulkan's full resolve readback).
void EnsureGameConfig(const fs::path& data_folder) {
  fs::path path = data_folder / "fifawc14.toml";
  bool created = !fs::exists(path);
  launcher::GameConfig config(path);
  auto require = [&](const char* key, const char* value) {
    if (config.Get(key, "").empty()) config.Set(key, value);
  };
  require("gpu_plugin", "\"xenos\"");
  require("gpu_allow_invalid_fetch_constants", "true");
  require("readback_resolve", "\"full\"");
  require("protect_zero", "false");
  require("execute_unclipped_draw_vs_on_cpu", "true");
  require("async_shader_compilation", "false");
  require("clear_memory_page_state", "false");
  require("vsync", "true");
  require("vulkan_allow_present_mode_immediate", "false");
  require("vulkan_allow_present_mode_mailbox", "false");
  require("vulkan_allow_present_mode_fifo_relaxed", "false");
  if (config.Get("swap_post_effect", "\"none\"") != "\"none\"") {
    config.Set("swap_post_effect", "\"none\"");
  }
  // Keep the old SDK window_width / window_height migration.
  for (const char* axis : {"width", "height"}) {
    std::string old = config.Get(std::string("window_") + axis, "0");
    if (old != "0" && !old.empty()) {
      config.Set(std::string("windowed_") + axis, old);
      config.Set(std::string("window_") + axis, "0");
    }
  }
  for (const auto& [key, value] : launcher::KeyboardSettings()) {
    if (key == "mnk_mode" || key == "mnk_exact_modifiers") {
      config.Set(key, value);
    } else {
      require(key.c_str(), value.c_str());
    }
  }
  if (created) {
    config.Set("present_interval_cap", "1");
    config.Set("frame_rate_floor", "60");
    config.Set("anisotropic_override", "5");
    config.Set("log_file", "\"fifawc14.log\"");
    config.Set("log_level", "\"info\"");
  }
  config.Save();
}

bool SaveGameLocation(const fs::path& data_folder, const fs::path& location) {
  launcher::GameConfig config(data_folder / "fifawc14.toml");
  std::u8string utf8 = location.generic_u8string();
  config.Set("game_data_root",
             "\"" + std::string(reinterpret_cast<const char*>(utf8.c_str())) + "\"");
  return config.Save();
}

std::string LastGameLogLine(const std::string& marker) {
  std::error_code ec;
  uintmax_t size = fs::file_size(g_game_log, ec);
  if (ec) return {};
  std::ifstream log(g_game_log, std::ios::binary);
  if (size >= g_game_log_start) log.seekg(std::streamoff(g_game_log_start));
  std::string line, reason;
  while (std::getline(log, line)) {
    size_t at = line.find(marker);
    if (at != std::string::npos) reason = line.substr(at + marker.size());
  }
  while (!reason.empty() && (reason.back() == '\r' || reason.back() == ' ')) reason.pop_back();
  return reason;
}

std::string StartGame(const fs::path& game_folder) {
  if (g_game_pid > 0) return {};
  fs::path exe = game_folder / "fifawc14";
  std::error_code ec;
  if (!fs::exists(exe, ec)) {
    launcher::Log("play: %s is missing", Utf8(exe).c_str());
    return launcher::T("The game (fifawc14) is missing from the launcher's folder.");
  }
  int pipefd[2];
  if (pipe(pipefd) != 0) return launcher::T("The game couldn't be started.");
  fcntl(pipefd[1], F_SETFD, FD_CLOEXEC);
  pid_t pid = fork();
  if (pid == 0) {
    close(pipefd[0]);
    std::string dir = game_folder.string();
    if (chdir(dir.c_str()) != 0) {
      int error = errno;
      ssize_t ignored = write(pipefd[1], &error, sizeof(error));
      (void)ignored;
      _exit(127);
    }
    std::string path = exe.string();
    execl(path.c_str(), path.c_str(), "--from_launcher", static_cast<char*>(nullptr));
    int error = errno;
    ssize_t ignored = write(pipefd[1], &error, sizeof(error));
    (void)ignored;
    _exit(127);
  }
  close(pipefd[1]);
  if (pid < 0) {
    close(pipefd[0]);
    return launcher::T("The game couldn't be started.");
  }
  int child_error = 0;
  ssize_t got = read(pipefd[0], &child_error, sizeof(child_error));
  close(pipefd[0]);
  if (got > 0) {
    int status = 0;
    waitpid(pid, &status, 0);
    launcher::Log("play: starting %s failed, error %d (%s)", Utf8(exe).c_str(), child_error,
                  std::strerror(child_error));
    return launcher::Tf("The game (fifawc14) couldn't be started (error {0}).",
                        {std::to_string(child_error)});
  }
  g_game_pid = pid;
  g_game_log = DataFolder(game_folder) / "fifawc14.log";
  g_game_log_start = fs::file_size(g_game_log, ec);
  if (ec) g_game_log_start = 0;
  SDL_HideWindow(g_window);
  return {};
}

std::string GameExitMessage(int status) {
  int code = 0;
  if (WIFEXITED(status)) {
    code = WEXITSTATUS(status);
  } else if (WIFSIGNALED(status)) {
    code = 128 + WTERMSIG(status);
  }
  if (code == 0) return {};
  if (code == 128 + SIGILL) {
    return launcher::T("The game stopped because your processor doesn't support SSE4.2, which the "
                       "game needs (Intel from 2008 on, AMD from 2011).");
  }
  std::string reason = LastGameLogLine("Guest stopped: ");
  if (!reason.empty()) launcher::Log("game stopped: %s", reason.c_str());
  std::string message = launcher::Tf("The game closed unexpectedly (error {0}). Please report it "
                                     "with fifawc14.log (Settings, Data, Logs opens its folder).",
                                     {std::to_string(code)});
  return reason.empty() ? message : message + " [" + reason + "]";
}

void SendCommand(launcher::Command command, launcher::InputDevice device);

void PollController(float dt) {
  using launcher::Controllers;
  enum : uint32_t {
    kUp = Controllers::kUp, kDown = Controllers::kDown, kLeft = Controllers::kLeft,
    kRight = Controllers::kRight, kSouth = Controllers::kSouth, kEast = Controllers::kEast,
    kNorth = Controllers::kNorth
  };
  static uint32_t previous = 0;
  static float repeat = 0;
  g_controllers.Poll();
  uint32_t buttons = g_controllers.Buttons();
  if (g_ui) {
    g_ui->SetControllerStyle(g_controllers.PlayStation() ? launcher::ControllerStyle::kPlayStation
                                                         : launcher::ControllerStyle::kXbox);
    float scroll = g_controllers.Scroll();
    if (g_focused) {
      const bool* keys = SDL_GetKeyboardState(nullptr);
      if (keys && keys[SDL_SCANCODE_PAGEDOWN]) scroll += 1.0f;
      if (keys && keys[SDL_SCANCODE_PAGEUP]) scroll -= 1.0f;
    }
    g_ui->SetScrollInput(std::clamp(scroll, -1.0f, 1.0f));
  }
  uint32_t pressed = buttons & ~previous;
  const uint32_t directions = kUp | kDown | kLeft | kRight;
  if (buttons & directions & previous) {
    repeat -= dt;
    if (repeat <= 0) {
      pressed |= buttons & directions;
      repeat = 0.12f;
    }
  } else {
    repeat = 0.4f;
  }
  previous = buttons;
  constexpr auto kPad = launcher::InputDevice::kController;
  if (pressed & kUp) SendCommand(launcher::Command::kUp, kPad);
  if (pressed & kDown) SendCommand(launcher::Command::kDown, kPad);
  if (pressed & kLeft) SendCommand(launcher::Command::kLeft, kPad);
  if (pressed & kRight) SendCommand(launcher::Command::kRight, kPad);
  if (pressed & kSouth) SendCommand(launcher::Command::kAccept, kPad);
  if (pressed & kEast) SendCommand(launcher::Command::kBack, kPad);
  if ((pressed & kNorth) && g_ui) g_ui->SkipSong();
}

void SendCommand(launcher::Command command, launcher::InputDevice device) {
  if (g_ui) {
    g_ui->OnCommand(command, device);
  } else if (g_setup) {
    g_setup->OnCommand(command);
  }
}

int SdlKeyToVk(SDL_Keycode key) {
  if (key >= 'a' && key <= 'z') return key - 'a' + 'A';
  if (key >= '0' && key <= '9') return int(key);
  switch (key) {
    case SDLK_BACKSPACE: return VK_BACK;
    case SDLK_TAB: return VK_TAB;
    case SDLK_RETURN: return VK_RETURN;
    case SDLK_ESCAPE: return VK_ESCAPE;
    case SDLK_SPACE: return VK_SPACE;
    case SDLK_PAGEUP: return VK_PRIOR;
    case SDLK_PAGEDOWN: return VK_NEXT;
    case SDLK_END: return VK_END;
    case SDLK_HOME: return VK_HOME;
    case SDLK_LEFT: return VK_LEFT;
    case SDLK_UP: return VK_UP;
    case SDLK_RIGHT: return VK_RIGHT;
    case SDLK_DOWN: return VK_DOWN;
    case SDLK_INSERT: return VK_INSERT;
    case SDLK_DELETE: return VK_DELETE;
    case SDLK_KP_0: return VK_NUMPAD0;
    case SDLK_KP_1: return VK_NUMPAD1;
    case SDLK_KP_2: return VK_NUMPAD2;
    case SDLK_KP_3: return VK_NUMPAD3;
    case SDLK_KP_4: return VK_NUMPAD4;
    case SDLK_KP_5: return VK_NUMPAD5;
    case SDLK_KP_6: return VK_NUMPAD6;
    case SDLK_KP_7: return VK_NUMPAD7;
    case SDLK_KP_8: return VK_NUMPAD8;
    case SDLK_KP_9: return VK_NUMPAD9;
    case SDLK_KP_MULTIPLY: return VK_MULTIPLY;
    case SDLK_KP_PLUS: return VK_ADD;
    case SDLK_KP_MINUS: return VK_SUBTRACT;
    case SDLK_KP_PERIOD: return VK_DECIMAL;
    case SDLK_KP_DIVIDE: return VK_DIVIDE;
    case SDLK_KP_ENTER: return VK_RETURN;
    case SDLK_F1: return VK_F1;
    case SDLK_F2: return VK_F2;
    case SDLK_F3: return VK_F3;
    case SDLK_F4: return VK_F4;
    case SDLK_F5: return VK_F5;
    case SDLK_F6: return VK_F6;
    case SDLK_F7: return VK_F7;
    case SDLK_F8: return VK_F8;
    case SDLK_F9: return VK_F9;
    case SDLK_F10: return VK_F10;
    case SDLK_F11: return VK_F11;
    case SDLK_F12: return VK_F12;
    case SDLK_LSHIFT: return VK_LSHIFT;
    case SDLK_RSHIFT: return VK_RSHIFT;
    case SDLK_LCTRL: return VK_LCONTROL;
    case SDLK_RCTRL: return VK_RCONTROL;
    case SDLK_LALT: return VK_LMENU;
    case SDLK_RALT: return VK_RMENU;
    case SDLK_CAPSLOCK: return VK_CAPITAL;
    case SDLK_COMMA: return VK_OEM_COMMA;
    case SDLK_PERIOD: return VK_OEM_PERIOD;
    case SDLK_MINUS: return VK_OEM_MINUS;
    case SDLK_EQUALS: return VK_OEM_PLUS;
    case SDLK_SEMICOLON: return VK_OEM_1;
    case SDLK_SLASH: return VK_OEM_2;
    case SDLK_GRAVE: return VK_OEM_3;
    case SDLK_LEFTBRACKET: return VK_OEM_4;
    case SDLK_BACKSLASH: return VK_OEM_5;
    case SDLK_RIGHTBRACKET: return VK_OEM_6;
    case SDLK_APOSTROPHE: return VK_OEM_7;
    default: return 0;
  }
}

void SaveWindowPlacement(const fs::path& data_folder) {
  int x = 0, y = 0, w = 0, h = 0;
  if (g_windowed_valid) {
    x = g_windowed_x, y = g_windowed_y, w = g_windowed_w, h = g_windowed_h;
  } else {
    SDL_GetWindowPosition(g_window, &x, &y);
    SDL_GetWindowSize(g_window, &w, &h);
  }
  launcher::GameConfig config(data_folder / "launcher.toml");
  config.Set("window_x", std::to_string(x));
  config.Set("window_y", std::to_string(y));
  config.Set("window_width", std::to_string(w));
  config.Set("window_height", std::to_string(h));
  config.Save();
}

void ToggleFullscreen() {
  const SDL_WindowFlags flags = SDL_GetWindowFlags(g_window);
  if (!(flags & SDL_WINDOW_FULLSCREEN)) {
    SDL_GetWindowPosition(g_window, &g_windowed_x, &g_windowed_y);
    SDL_GetWindowSize(g_window, &g_windowed_w, &g_windowed_h);
    g_windowed_valid = true;
    SDL_SetWindowFullscreen(g_window, true);
  } else {
    SDL_SetWindowFullscreen(g_window, false);
    if (g_windowed_valid) {
      SDL_SetWindowSize(g_window, g_windowed_w, g_windowed_h);
      SDL_SetWindowPosition(g_window, g_windowed_x, g_windowed_y);
    }
  }
}

void RunCommands(const std::function<void(launcher::Command)>& send, const std::string& list) {
  std::stringstream stream(list);
  std::string name;
  while (std::getline(stream, name, ',')) {
    launcher::Command command = name == "up"       ? launcher::Command::kUp
                                : name == "down"   ? launcher::Command::kDown
                                : name == "left"   ? launcher::Command::kLeft
                                : name == "right"  ? launcher::Command::kRight
                                : name == "accept" ? launcher::Command::kAccept
                                : name == "back"   ? launcher::Command::kBack
                                                   : launcher::Command::kNone;
    send(command);
  }
}

bool WritePng(const fs::path& png, int width, int height, const std::vector<uint8_t>& rgba) {
  FILE* file = std::fopen(png.c_str(), "wb");
  if (!file) return false;
  png_structp png_ptr = png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
  if (!png_ptr) {
    std::fclose(file);
    return false;
  }
  png_infop info_ptr = png_create_info_struct(png_ptr);
  if (!info_ptr) {
    png_destroy_write_struct(&png_ptr, nullptr);
    std::fclose(file);
    return false;
  }
  if (setjmp(png_jmpbuf(png_ptr))) {
    png_destroy_write_struct(&png_ptr, &info_ptr);
    std::fclose(file);
    return false;
  }
  png_init_io(png_ptr, file);
  png_set_IHDR(png_ptr, info_ptr, png_uint_32(width), png_uint_32(height), 8,
               PNG_COLOR_TYPE_RGBA, PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT,
               PNG_FILTER_TYPE_DEFAULT);
  png_write_info(png_ptr, info_ptr);
  std::vector<png_bytep> rows;
  rows.resize(size_t(height));
  for (int y = 0; y < height; ++y) {
    rows[size_t(y)] = const_cast<png_bytep>(&rgba[size_t(y) * width * 4]);
  }
  png_write_image(png_ptr, rows.data());
  png_write_end(png_ptr, nullptr);
  png_destroy_write_struct(&png_ptr, &info_ptr);
  std::fclose(file);
  return true;
}

bool WriteRgbaPng(const fs::path& png, const std::vector<uint8_t>& rgba, int width, int height) {
  if (width <= 0 || height <= 0 || rgba.size() < size_t(width) * height * 4) return false;
  return WritePng(png, width, height, rgba);
}

bool InitializeWindow(bool hidden, int width, int height, int x, int y) {
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
  SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
  SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
  SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
  SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
  SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE;
  if (hidden) flags |= SDL_WINDOW_HIDDEN;
  g_window = SDL_CreateWindow(kAppName, width, height, flags);
  if (!g_window) {
    launcher::Log("SDL_CreateWindow failed: %s", SDL_GetError());
    return false;
  }
  if (!hidden && x != 0 && y != 0) SDL_SetWindowPosition(g_window, x, y);
  g_gl_context = SDL_GL_CreateContext(g_window);
  if (!g_gl_context) {
    launcher::Log("SDL_GL_CreateContext failed: %s", SDL_GetError());
    return false;
  }
  SDL_GL_MakeCurrent(g_window, g_gl_context);
  SDL_GL_SetSwapInterval(1);
  if (!hidden) {
    SDL_SetWindowMinimumSize(g_window, 990, 630);
    SDL_SetWindowMaximumSize(g_window, 1760, 1120);
    SDL_SetWindowAspectRatio(g_window, 11.0f / 7.0f, 11.0f / 7.0f);
  }
  return true;
}

bool Screenshot(const std::function<void(float, float, float)>& frame_ui, const fs::path& png) {
  int width = 0, height = 0;
  SDL_GetWindowSizeInPixels(g_window, &width, &height);
  if (width <= 0 || height <= 0) return false;
  ImGui::GetIO().DisplaySize = ImVec2(float(width), float(height));
  for (int i = 0; i < 30; ++i) {
    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::GetIO().DisplaySize = ImVec2(float(width), float(height));
    ImGui::NewFrame();
    frame_ui(float(width), float(height), 1.0f / 30.0f);
    ImGui::Render();
    glViewport(0, 0, width, height);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
  }
  glFinish();
  std::vector<uint8_t> pixels(size_t(width) * height * 4);
  glPixelStorei(GL_PACK_ALIGNMENT, 1);
  glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
  std::vector<uint8_t> flipped(size_t(width) * height * 4);
  for (int y = 0; y < height; ++y) {
    std::memcpy(&flipped[size_t(y) * width * 4],
                &pixels[size_t(height - 1 - y) * width * 4], size_t(width) * 4);
  }
  return WritePng(png, width, height, flipped);
}

}  // namespace

int main(int argc, char** argv) {
  fs::path game_folder = launcher::platform::ExeFolder();
  fs::path screenshot;
  std::string commands;
  fs::path audio_report;
  fs::path offer;
  fs::path icon_test;
  for (int i = 1; i + 1 < argc; ++i) {
    std::string arg = argv[i];
    if (arg == "--game-folder") game_folder = argv[++i];
    else if (arg == "--screenshot") screenshot = argv[++i];
    else if (arg == "--commands") commands = argv[++i];
    else if (arg == "--audio-report") audio_report = argv[++i];
    else if (arg == "--offer") offer = argv[++i];
    else if (arg == "--icon") icon_test = argv[++i];
    else if (arg == "--update-feed") ++i;
  }
  game_folder = fs::absolute(game_folder);

  fs::path data_folder = DataFolder(game_folder);
  launcher::OpenLog(data_folder / "launcher.log");
  launcher::Log("game folder: %s, data: %s", Utf8(game_folder).c_str(),
                Utf8(data_folder).c_str());
  launcher::CleanUpAfterUpdate(game_folder);
  EnsureGameConfig(data_folder);
  {
    launcher::GameConfig config(data_folder / "launcher.toml");
    std::string code = config.Get("language", "");
    if (code.size() >= 2 && code.front() == '"') code = code.substr(1, code.size() - 2);
    launcher::SetLanguage(launcher::LanguageFromCode(code, launcher::Language::kEnglish));
  }

  std::unique_ptr<launcher::GameSource> source;
  std::vector<uint32_t> game_languages;
  if (offer.empty()) {
    fs::path data_root = GameDataRoot(data_folder);
    if (!data_root.empty()) source = launcher::OpenGameSource(data_root);
    if (source) {
      launcher::GameCheck check = launcher::CheckGame(*source);
      if (check.result != launcher::GameCheck::Result::kFound) {
        launcher::Log("the game at '%s' doesn't check out (result %d), asking",
                      Utf8(data_root).c_str(), int(check.result));
        source.reset();
      }
      game_languages = check.languages;
    } else {
      launcher::Log("no game at '%s', asking", Utf8(data_root).c_str());
    }
  }

  if (!audio_report.empty()) {
    if (!source) return 1;
    launcher::GameFiles files(*source);
    std::ofstream report(audio_report);
    const char* banks[] = {"audiodata/uisfx/ui_sfx_core_menu", "audiodata/eatrax/eatrax_01",
                           "audiodata/eatrax/eatrax_02"};
    for (const char* name : banks) {
      launcher::SoundBank bank;
      bool loaded = bank.Load(files, name);
      report << name << ": " << (loaded ? bank.entries().size() : 0) << " sounds" << std::endl;
      for (size_t i = 0; loaded && i < bank.entries().size() && i < 6; ++i) {
        auto start = std::chrono::steady_clock::now();
        launcher::Pcm pcm;
        bool ok = launcher::DecodeSps(bank.Stream(files, i), pcm);
        double ms = std::chrono::duration<double, std::milli>(
                        std::chrono::steady_clock::now() - start)
                        .count();
        size_t frames = pcm.channels ? pcm.samples.size() / pcm.channels : 0;
        int peak = 0;
        for (int16_t v : pcm.samples) peak = std::max(peak, std::abs(int(v)));
        report << "  " << bank.entries()[i].name << ": " << (ok ? "ok" : "FAILED") << ", "
               << pcm.sample_rate << " Hz x" << pcm.channels << ", "
               << (pcm.sample_rate ? double(frames) / pcm.sample_rate : 0) << " s, peak " << peak
               << ", decoded in " << ms << " ms" << std::endl;
      }
    }
    return 0;
  }
  if (!icon_test.empty()) {
    if (!source) return 1;
    launcher::GameFiles files(*source);
    return launcher::WriteGameIcon(files, icon_test) ? 0 : 2;
  }

  if (!SDL_Init(SDL_INIT_VIDEO)) {
    launcher::Log("SDL_Init(VIDEO) failed: %s", SDL_GetError());
    return 1;
  }
  SDL_InitSubSystem(SDL_INIT_GAMEPAD);
  SDL_InitSubSystem(SDL_INIT_AUDIO);
  ImGui::CreateContext();
  ImGui::GetIO().IniFilename = nullptr;

  if (!screenshot.empty()) {
    if (!InitializeWindow(true, 1100, 700, 0, 0)) return 1;
    ImGui_ImplSDL3_InitForOpenGL(g_window, g_gl_context);
    ImGui_ImplOpenGL3_Init("#version 150");
    bool ok = false;
    if (!source) {
      launcher::Setup setup;
      if (!setup.Load()) return 2;
      if (!offer.empty()) setup.Offer(offer);
      RunCommands([&](launcher::Command command) { setup.OnCommand(command); }, commands);
      ok = Screenshot([&](float w, float h, float dt) { setup.Frame(w, h, dt); }, screenshot);
    } else {
      launcher::GameFiles files(*source);
      launcher::Ui ui;
      if (!ui.Load(&g_texture_device, files, data_folder, SavesFolder(game_folder))) return 2;
      bool change_game = false;
      ui.on_play = [&] {
        if (!fs::exists(game_folder / "fifawc14"))
          ui.ShowMessage(launcher::T("The game (fifawc14) is missing from the launcher's folder."));
      };
      ui.on_change_game = [&] { change_game = true; };
      RunCommands(
          [&](launcher::Command command) { ui.OnCommand(command, launcher::InputDevice::kKeyboard); },
          commands);
      if (change_game) {
        launcher::Setup setup;
        if (!setup.Load()) return 2;
        setup.AllowBack(source->location());
        ok = Screenshot([&](float w, float h, float dt) { setup.Frame(w, h, dt); }, screenshot);
      } else {
        ok = Screenshot([&](float w, float h, float dt) { ui.Frame(w, h, dt); }, screenshot);
      }
    }
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DestroyContext(g_gl_context);
    SDL_DestroyWindow(g_window);
    SDL_Quit();
    return ok ? 0 : 3;
  }

  // Windowed placement from launcher.toml, if it has the launcher's 11:7 shape.
  launcher::GameConfig placement(data_folder / "launcher.toml");
  int width = 1100, height = 700, x = 0, y = 0;
  int saved_w = std::stoi(placement.Get("window_width", "0"));
  int saved_h = std::stoi(placement.Get("window_height", "0"));
  if (saved_w > 0 && saved_h > 0 && std::abs(saved_w * 7 - saved_h * 11) < 40) {
    width = std::clamp(saved_w, 990, 1760);
    height = std::clamp(saved_h, 630, 1120);
    x = std::stoi(placement.Get("window_x", "0"));
    y = std::stoi(placement.Get("window_y", "0"));
  }
  if (!InitializeWindow(false, width, height, x, y)) return 1;
  ImGui_ImplSDL3_InitForOpenGL(g_window, g_gl_context);
  ImGui_ImplOpenGL3_Init("#version 150");
  g_controllers.Start();

  std::unique_ptr<launcher::GameFiles> files;
  std::unique_ptr<launcher::Ui> ui;
  std::unique_ptr<launcher::Audio> audio;
  bool change_game = false;
  auto load_menu = [&]() -> bool {
    files = std::make_unique<launcher::GameFiles>(*source);
    launcher::Log("game data: %s, %zu files in its archives", Utf8(source->location()).c_str(),
                  files->entry_count());
    bool anthem_first;
    {
      launcher::GameConfig first_start(data_folder / "launcher.toml");
      anthem_first = first_start.Get("anthem_played", "false") != "true";
      if (anthem_first) {
        first_start.Set("anthem_played", "true");
        first_start.Save();
      }
    }
    fs::path icon = launcher::IconPath(data_folder);
    std::error_code ec;
    {
      launcher::GameConfig made(data_folder / "launcher.toml");
      std::string source_picture = std::string("\"") + launcher::IconSource() + "\"";
      if ((!fs::exists(icon, ec) || made.Get("icon_source", "") != source_picture) &&
          launcher::WriteGameIcon(*files, icon)) {
        made.Set("icon_source", source_picture);
        made.Save();
        launcher::RefreshShellIcons(icon);
      }
    }
    ui = std::make_unique<launcher::Ui>();
    if (!ui->Load(&g_texture_device, *files, data_folder, SavesFolder(game_folder))) {
      ShowError(launcher::T("The menu's art couldn't be read from the game's files."));
      return false;
    }
    audio = std::make_unique<launcher::Audio>();
    audio->Load(*files, anthem_first);
    g_audio = audio.get();
    ui->SetAudio(audio.get());
    ui->on_play = [&] {
      audio->SetMusic(false, 0.0f);
      launcher::GameConfig config(data_folder / "fifawc14.toml");
      uint32_t language = launcher::Info(launcher::CurrentLanguage()).xbox;
      if (!game_languages.empty() &&
          std::find(game_languages.begin(), game_languages.end(), language) ==
              game_languages.end()) {
        language = 1;
      }
      config.Set("user_language", std::to_string(language));
      auto quoted = [](const char* text) { return std::string("\"") + text + "\""; };
      config.Set("quit_hold", quoted(launcher::T("Hold")));
      config.Set("quit_to_quit", quoted(launcher::T("to quit")));
      config.Set("quit_quitting", quoted(launcher::T("Quitting")));
      int rate = std::atoi(config.Get("frame_rate_floor", "0").c_str());
      if (rate <= 0) rate = 60;
      int screen = launcher::platform::ScreenRefreshHz(std::atoi(config.Get("monitor", "0").c_str()));
      if (config.Get("vsync", "true") == "true" && screen > 0) rate = std::min(rate, screen);
      config.Set("video_mode_refresh_rate", std::to_string(rate));
      launcher::Log("play: %d FPS on a %d Hz screen", rate, screen);
      config.Save();
      std::string problem = StartGame(game_folder);
      if (!problem.empty()) {
        ui->ApplySoundSettings();
        ui->ShowMessage(problem);
      }
    };
    ui->on_quit = [] { g_quit_requested = true; };
    ui->on_change_game = [&] { change_game = true; };
    ui->on_open_page = [](const std::string& url) {
      if (!url.starts_with("https://github.com/")) return;
      launcher::platform::OpenUrl(url);
    };
    ui->on_update = [] {};
    g_ui = ui.get();
    fs::path font = data_folder / "futurastd-condensed.ttf";
    if (!fs::exists(font, ec)) {
      if (auto data = files->Read("data/ui/fonts/futurastd-condensed.ttf")) {
        std::ofstream(font, std::ios::binary)
            .write(reinterpret_cast<const char*>(data->data()), std::streamsize(data->size()));
      }
    }
    fs::path panel = data_folder / "quit-panel.png";
    if (!fs::exists(panel, ec)) {
      if (auto dds = files->Read("data/ui/imgassets/custompanels/custompanels_42.dds")) {
        int w = 0, h = 0;
        std::vector<uint8_t> rgba = launcher::DecodeDds(*dds, &w, &h);
        if (!rgba.empty()) WriteRgbaPng(panel, rgba, w, h);
      }
    }
    launcher::SetWindowIcon(g_window, icon);
    return true;
  };

  std::unique_ptr<launcher::Setup> setup;
  std::unique_ptr<launcher::GameSource> chosen;
  int pick = 0;
  bool leaving = false;
  bool going_back = false;
  float black = 0.0f;
  auto open_setup = [&]() -> bool {
    setup = std::make_unique<launcher::Setup>();
    if (!setup->Load()) {
      ShowError(launcher::T("The system UI font is missing."));
      return false;
    }
    setup->on_choose_folder = [&] { pick = 1; };
    setup->on_choose_iso = [&] { pick = 2; };
    setup->on_continue = [&](std::unique_ptr<launcher::GameSource> found) {
      chosen = std::move(found);
      game_languages = setup->check().languages;
      leaving = true;
    };
    setup->on_back = [&] { going_back = true; };
    setup->on_language = [&] {
      launcher::GameConfig config(data_folder / "launcher.toml");
      config.Set("language",
                 std::string("\"") + launcher::Info(launcher::CurrentLanguage()).code + "\"");
      config.Save();
    };
    if (source) setup->AllowBack(source->location());
    g_setup = setup.get();
    g_ui = nullptr;
    return true;
  };
  if (source) {
    if (!load_menu()) return 2;
  } else {
    if (!open_setup()) return 2;
    if (!offer.empty()) setup->Offer(offer);
  }
  SDL_ShowWindow(g_window);
  launcher::SetWindowIcon(g_window, launcher::IconPath(data_folder));

  auto last = std::chrono::steady_clock::now();
  auto clock = [] { return std::chrono::steady_clock::now(); };
  auto ms = [](auto a, auto b) { return std::chrono::duration<double, std::milli>(b - a).count(); };
  while (!g_quit_requested) {
    auto t_start = clock();
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      ImGui_ImplSDL3_ProcessEvent(&event);
      switch (event.type) {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
          g_quit_requested = true;
          break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
          g_focused = true;
          launcher::Log("window activated");
          break;
        case SDL_EVENT_WINDOW_FOCUS_LOST:
          g_focused = false;
          launcher::Log("window deactivated");
          break;
        case SDL_EVENT_DROP_BEGIN:
          if (g_setup) g_setup->SetDragging(true);
          break;
        case SDL_EVENT_DROP_COMPLETE:
          if (g_setup) g_setup->SetDragging(false);
          break;
        case SDL_EVENT_DROP_FILE:
          if (g_setup && event.drop.data) g_setup->Offer(fs::u8path(event.drop.data));
          break;
        case SDL_EVENT_KEY_DOWN: {
          const unsigned vk = unsigned(SdlKeyToVk(event.key.key));
          const bool extended = event.key.scancode == SDL_SCANCODE_KP_ENTER;
          const bool repeat = event.key.repeat;
          if (g_ui && g_ui->OnKey(vk, extended, repeat)) break;
          if (event.key.key == SDLK_F11 ||
              (event.key.key == SDLK_RETURN && (event.key.mod & SDL_KMOD_ALT))) {
            ToggleFullscreen();
            break;
          }
          constexpr auto kKeys = launcher::InputDevice::kKeyboard;
          switch (event.key.key) {
            case SDLK_UP:
            case SDLK_W: SendCommand(launcher::Command::kUp, kKeys); break;
            case SDLK_DOWN:
            case SDLK_S: SendCommand(launcher::Command::kDown, kKeys); break;
            case SDLK_LEFT:
            case SDLK_A: SendCommand(launcher::Command::kLeft, kKeys); break;
            case SDLK_RIGHT:
            case SDLK_D: SendCommand(launcher::Command::kRight, kKeys); break;
            case SDLK_RETURN:
            case SDLK_SPACE: SendCommand(launcher::Command::kAccept, kKeys); break;
            case SDLK_ESCAPE:
            case SDLK_BACKSPACE: SendCommand(launcher::Command::kBack, kKeys); break;
            case SDLK_N:
              if (g_ui) g_ui->SkipSong();
              break;
            default: break;
          }
          break;
        }
        default: break;
      }
    }
    if (g_quit_requested) break;

    if (g_game_pid > 0) {
      int status = 0;
      pid_t waited = waitpid(g_game_pid, &status, WNOHANG);
      if (waited == g_game_pid) {
        g_game_pid = -1;
        launcher::Log("game exited with status %d", status);
        std::string message = GameExitMessage(status);
        std::string after = launcher::GameConfig(data_folder / "launcher.toml")
                                .Get("after_game", launcher::platform::StartedByRecompLauncher()
                                                       ? "\"close\""
                                                       : "\"menu\"");
        if (message.empty() && after == "\"close\"") {
          g_quit_requested = true;
          continue;
        }
        SDL_ShowWindow(g_window);
        SDL_RaiseWindow(g_window);
        for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
          ImGui::GetIO().AddMouseButtonEvent(button, false);
        }
        if (ui) ui->ApplySoundSettings();
        if (!message.empty() && ui) ui->ShowMessage(message);
      } else {
        SDL_Delay(10);
        continue;
      }
    }

    auto now = std::chrono::steady_clock::now();
    float frame_seconds = std::chrono::duration<float>(now - last).count();
    float dt = std::min(frame_seconds, 0.1f);
    last = now;
    auto t_messages = clock();
    PollController(dt);
    auto t_controller = clock();
    if (audio) audio->Update();
    auto t_audio = clock();

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();
    int drawable_w = 0, drawable_h = 0;
    SDL_GetWindowSizeInPixels(g_window, &drawable_w, &drawable_h);
    int window_w = 0, window_h = 0;
    SDL_GetWindowSize(g_window, &window_w, &window_h);
    if (g_setup) {
      g_setup->Frame(float(window_w), float(window_h), dt);
    } else if (g_ui) {
      g_ui->Frame(float(window_w), float(window_h), dt);
    }
    if (black > 0) {
      ImGui::GetForegroundDrawList()->AddRectFilled(
          ImVec2(0, 0), ImVec2(float(window_w), float(window_h)),
          IM_COL32(0, 0, 0, int(255 * std::min(black, 1.0f))));
    }
    ImGui::Render();
    auto t_ui = clock();
    glViewport(0, 0, drawable_w, drawable_h);
    glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    auto t_draw = clock();
    SDL_GL_SwapWindow(g_window);
    auto t_end = clock();

    static auto started = std::chrono::steady_clock::now();
    static bool cleaned = false;
    if (!cleaned && std::chrono::steady_clock::now() - started > std::chrono::seconds(5)) {
      cleaned = true;
      launcher::CleanUpAfterUpdate(game_folder);
    }
    if (change_game) {
      change_game = false;
      if (!open_setup()) return 2;
    }
    if (g_setup) {
      if (pick) {
        fs::path picked =
            pick == 2 ? launcher::platform::PickFile(
                            g_window, launcher::T("The game's disc image"),
                            launcher::T("Disc images (*.iso)"), "*.iso")
                      : launcher::platform::PickFolder(
                            g_window, launcher::T("The game's folder (with default.xex)"));
        pick = 0;
        for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
          ImGui::GetIO().AddMouseButtonEvent(button, false);
        }
        if (!picked.empty()) setup->Offer(picked);
        last = std::chrono::steady_clock::now();
      }
      if (going_back) {
        going_back = false;
        g_setup = nullptr;
        setup.reset();
        g_ui = ui.get();
      } else if (leaving && (black += dt / 0.3f) >= 1.0f) {
        leaving = false;
        g_setup = nullptr;
        setup.reset();
        g_ui = nullptr;
        g_audio = nullptr;
        audio.reset();
        ui.reset();
        files.reset();
        source = std::move(chosen);
        bool saved = SaveGameLocation(data_folder, source->location());
        launcher::Log("game chosen: %s%s", Utf8(source->location()).c_str(),
                      saved ? "" : " (fifawc14.toml couldn't be written)");
        if (!load_menu()) return 2;
        if (!saved) {
          ui->ShowMessage(launcher::Tf(
              "The game's location couldn't be saved to fifawc14.toml in {0}, so the game "
              "won't find it.",
              {Utf8(data_folder)}));
        }
        last = std::chrono::steady_clock::now();
      }
    } else if (black > 0) {
      black -= dt / 0.6f;
    }
    if (ms(t_start, t_end) > 200) {
      launcher::Log("slow frame %.0f ms: messages %.0f, controller %.0f, audio %.0f, ui %.0f, "
                    "draw %.0f, present %.0f%s",
                    ms(t_start, t_end), ms(t_start, t_messages), ms(t_messages, t_controller),
                    ms(t_controller, t_audio), ms(t_audio, t_ui), ms(t_ui, t_draw),
                    ms(t_draw, t_end), g_focused ? "" : " (in background)");
    }
  }

  if (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN) ToggleFullscreen();
  SaveWindowPlacement(data_folder);
  ImGui_ImplOpenGL3_Shutdown();
  ImGui_ImplSDL3_Shutdown();
  ImGui::DestroyContext();
  SDL_GL_DestroyContext(g_gl_context);
  SDL_DestroyWindow(g_window);
  SDL_Quit();
  return 0;
}
