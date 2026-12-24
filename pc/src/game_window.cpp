#include "game_window.h"

#include "data_folder.h"

#include <algorithm>
#include <filesystem>

#include <rex/cvar.h>
#include <rex/ui/keybinds.h>
#include <rex/ui/window.h>

#ifdef _WIN32
#include <windows.h>
#include <commctrl.h>
#else
#include <SDL3/SDL.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string_view>
#include <vector>

#include <rex/ui/image_decode.h>
#endif

REXCVAR_DEFINE_BOOL(debug_keys, false, "Game",
                    "The SDK's overlays on their keys: F3 debug, F4 settings, F7 achievements, "
                    "` console (for developers; players don't get them)");

REXCVAR_DEFINE_INT32(windowed_width, 0, "Game",
                     "Windowed: the window's width in pixels (0 = as large as fits the screen). "
                     "Fitted to the screen if larger; kept 16:9.")
    .range(0, 8192);
REXCVAR_DEFINE_INT32(windowed_height, 0, "Game", "Windowed: the window's height (see windowed_width)")
    .range(0, 8192);

void RemoveDebugKeys() {
  if (REXCVAR_GET(debug_keys)) return;
  for (const char* bind : {"bind_debug_overlay", "bind_settings", "bind_achievements",
                           "bind_console"}) {
    rex::ui::UnregisterBind(bind);
  }
}

#ifdef _WIN32
namespace {

// The game's window: this process's SDL window (SDL is linked into the SDK's
// runtime DLL, so it's found by its window class, "SDL_app").
HWND FindGameWindow() {
  struct Search {
    DWORD process;
    HWND found;
  } search = {GetCurrentProcessId(), nullptr};
  EnumWindows(
      [](HWND candidate, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD process = 0;
        wchar_t name[32] = {};
        GetWindowThreadProcessId(candidate, &process);
        if (process != s->process || !GetClassNameW(candidate, name, 32) ||
            wcscmp(name, L"SDL_app") != 0) {
          return TRUE;
        }
        s->found = candidate;
        return FALSE;
      },
      reinterpret_cast<LPARAM>(&search));
  return search.found;
}

void SetIcon(HWND hwnd) {
  std::filesystem::path icon = DataFolder() / "icon.ico";
  std::error_code ec;
  if (!std::filesystem::exists(icon, ec)) return;
  auto load = [&](int metric_x, int metric_y) {
    return static_cast<HICON>(LoadImageW(nullptr, icon.c_str(), IMAGE_ICON,
                                         GetSystemMetrics(metric_x), GetSystemMetrics(metric_y),
                                         LR_LOADFROMFILE));
  };
  if (HICON big = load(SM_CXICON, SM_CYICON)) {
    SendMessageW(hwnd, WM_SETICON, ICON_BIG, LPARAM(big));
  }
  if (HICON little = load(SM_CXSMICON, SM_CYSMICON)) {
    SendMessageW(hwnd, WM_SETICON, ICON_SMALL, LPARAM(little));
  }
}

// The window's frame (title bar and borders) around a client area, in pixels.
SIZE FrameSize(HWND hwnd) {
  RECT rect = {0, 0, 0, 0};
  AdjustWindowRectExForDpi(&rect, DWORD(GetWindowLongW(hwnd, GWL_STYLE)), FALSE,
                           DWORD(GetWindowLongW(hwnd, GWL_EXSTYLE)), GetDpiForWindow(hwnd));
  return {rect.right - rect.left, rect.bottom - rect.top};
}

// Dragging an edge or corner keeps the client area 16:9: the edge being
// dragged decides, the other follows (as the launcher's window does).
LRESULT CALLBACK KeepAspect(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR,
                            DWORD_PTR) {
  if (message == WM_SIZING) {
    auto* rect = reinterpret_cast<RECT*>(lparam);
    SIZE frame = FrameSize(hwnd);
    int client_w = rect->right - rect->left - frame.cx;
    int client_h = rect->bottom - rect->top - frame.cy;
    bool corner = wparam == WMSZ_TOPLEFT || wparam == WMSZ_TOPRIGHT ||
                  wparam == WMSZ_BOTTOMLEFT || wparam == WMSZ_BOTTOMRIGHT;
    bool width_leads = wparam == WMSZ_LEFT || wparam == WMSZ_RIGHT ||
                       (corner && client_w * 9 >= client_h * 16);
    if (width_leads) {
      client_h = client_w * 9 / 16;
      if (wparam == WMSZ_TOPLEFT || wparam == WMSZ_TOPRIGHT) {
        rect->top = rect->bottom - client_h - frame.cy;
      } else {
        rect->bottom = rect->top + client_h + frame.cy;
      }
    } else {
      client_w = client_h * 16 / 9;
      if (wparam == WMSZ_TOPLEFT || wparam == WMSZ_BOTTOMLEFT) {
        rect->left = rect->right - client_w - frame.cx;
      } else {
        rect->right = rect->left + client_w + frame.cx;
      }
    }
    return TRUE;
  }
  return DefSubclassProc(hwnd, message, wparam, lparam);
}

// Windowed: the configured size (or, unset, as large as fits), 16:9, made to fit
// the work area of the screen the window is on together with its frame, and
// centred there.
void SizeWindow(rex::ui::Window* window, HWND hwnd) {
  MONITORINFO monitor = {sizeof(monitor)};
  if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &monitor)) return;
  const RECT& work = monitor.rcWork;
  int work_w = work.right - work.left, work_h = work.bottom - work.top;
  SIZE frame = FrameSize(hwnd);
  int max_w = work_w - frame.cx, max_h = work_h - frame.cy;
  int w = REXCVAR_GET(windowed_width), h = REXCVAR_GET(windowed_height);
  if (w <= 0 || h <= 0) {  // Automatic: the whole work area, then fitted below
    w = max_w;
    h = max_h;
  }
  // Fit, keeping 16:9.
  if (w * 9 > h * 16) w = h * 16 / 9;  // wider than 16:9 (Automatic on most screens)
  if (w > max_w) w = max_w, h = w * 9 / 16;
  if (h > max_h) h = max_h, w = h * 16 / 9;
  w = std::max(w, 640), h = std::max(h, 360);
  // The SDK keeps its own sizes in logical pixels (physical / display scale).
  float scale = float(GetDpiForWindow(hwnd)) / 96.0f;
  window->SetDesiredLogicalSize(uint32_t(w / scale + 0.5f), uint32_t(h / scale + 0.5f));
  RECT rect;
  GetWindowRect(hwnd, &rect);
  int outer_w = rect.right - rect.left, outer_h = rect.bottom - rect.top;
  SetWindowPos(hwnd, nullptr, work.left + (work_w - outer_w) / 2,
               work.top + std::max(0, (work_h - outer_h) / 2), 0, 0,
               SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

}  // namespace
#else
namespace {

uint16_t Le16(const uint8_t* p) {
  return uint16_t(p[0]) | uint16_t(p[1]) << 8;
}
uint32_t Le32(const uint8_t* p) {
  return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

// The ICO's largest picture as an SDL surface (the launcher writes 32-bit
// DIB entries; PNG entries are accepted too).
SDL_Surface* LoadIcoSurface(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return nullptr;
  std::vector<uint8_t> data((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
  if (data.size() < 6 || Le16(&data[0]) != 0 || Le16(&data[2]) != 1) return nullptr;
  const uint32_t count = Le16(&data[4]);
  if (data.size() < 6 + size_t(count) * 16) return nullptr;
  int best = -1, best_area = -1;
  for (uint32_t i = 0; i < count; ++i) {
    const uint8_t* entry = &data[6 + size_t(i) * 16];
    int w = entry[0] ? entry[0] : 256;
    int h = entry[1] ? entry[1] : 256;
    if (w * h > best_area) {
      best_area = w * h;
      best = int(i);
    }
  }
  if (best < 0) return nullptr;
  const uint8_t* entry = &data[6 + size_t(best) * 16];
  const uint32_t bytes = Le32(entry + 8);
  const uint32_t offset = Le32(entry + 12);
  if (offset > data.size() || bytes > data.size() - offset) return nullptr;
  const uint8_t* picture = data.data() + offset;

  // PNG-compressed icon entry.
  static constexpr uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
  if (bytes >= 8 && std::memcmp(picture, kPngSig, 8) == 0) {
    int width = 0, height = 0;
    auto rgba = rex::ui::DecodeImageRGBA(picture, bytes, width, height);
    if (rgba.empty() || width <= 0 || height <= 0) return nullptr;
    SDL_Surface* surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
    if (!surface) return nullptr;
    for (int y = 0; y < height; ++y) {
      std::memcpy(static_cast<uint8_t*>(surface->pixels) + size_t(y) * surface->pitch,
                  &rgba[size_t(y) * width * 4], size_t(width) * 4);
    }
    return surface;
  }

  // Uncompressed DIB entry: BITMAPINFOHEADER with the colour bitmap (BGRA,
  // bottom-up for positive heights) followed by the AND mask.
  if (bytes < 40) return nullptr;
  const uint32_t header_size = Le32(picture);
  const int32_t raw_width = int32_t(Le32(picture + 4));
  const int32_t raw_height = int32_t(Le32(picture + 8));
  const uint16_t bit_count = Le16(picture + 14);
  const uint32_t compression = Le32(picture + 16);
  if (header_size < 40 || header_size > bytes || bit_count != 32 || compression != 0) {
    return nullptr;
  }
  const int width = std::abs(raw_width), full_height = std::abs(raw_height);
  const int height = full_height / 2;  // colour bitmap + AND mask
  if (width <= 0 || height <= 0 || size_t(header_size) + size_t(width) * height * 4 > bytes) {
    return nullptr;
  }
  SDL_Surface* surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
  if (!surface) return nullptr;
  const uint8_t* pixels = picture + header_size;
  bool any_alpha = false;
  for (int i = 0; i < width * height; ++i) {
    if (pixels[size_t(i) * 4 + 3] != 0) {
      any_alpha = true;
      break;
    }
  }
  for (int y = 0; y < height; ++y) {
    const int source_y = raw_height > 0 ? height - 1 - y : y;
    const uint8_t* from = pixels + size_t(source_y) * width * 4;
    uint8_t* to = static_cast<uint8_t*>(surface->pixels) + size_t(y) * surface->pitch;
    for (int x = 0; x < width; ++x) {
      to[x * 4 + 0] = from[x * 4 + 2];
      to[x * 4 + 1] = from[x * 4 + 1];
      to[x * 4 + 2] = from[x * 4 + 0];
      to[x * 4 + 3] = any_alpha ? from[x * 4 + 3] : uint8_t(255);
    }
  }
  return surface;
}

// The game's own SDL window, found by the title SetUpGameWindow gives it.
SDL_Window* FindGameWindow(std::string_view title) {
  int count = 0;
  SDL_Window** windows = SDL_GetWindows(&count);
  if (!windows) return nullptr;
  SDL_Window* found = nullptr;
  for (int i = 0; i < count; ++i) {
    const char* candidate_title = SDL_GetWindowTitle(windows[i]);
    if (candidate_title && title == candidate_title) {
      found = windows[i];
      break;
    }
  }
  if (!found) {
    for (int i = 0; i < count; ++i) {
      if (SDL_GetWindowFlags(windows[i]) & SDL_WINDOW_RESIZABLE) {
        found = windows[i];
        break;
      }
    }
  }
  SDL_free(windows);
  return found;
}

void SetIcon(SDL_Window* window) {
  std::filesystem::path icon = DataFolder() / "icon.ico";
  std::error_code ec;
  if (!std::filesystem::exists(icon, ec)) return;
  if (SDL_Surface* surface = LoadIcoSurface(icon)) {
    SDL_SetWindowIcon(window, surface);
    SDL_DestroySurface(surface);
  }
}

// Windowed: the configured size (or, unset, as large as fits the usable area
// of the screen), fitted and centred, keeping 16:9. SDL itself keeps the
// aspect ratio while the user resizes the window (SDL_SetWindowAspectRatio).
void SizeWindow(rex::ui::Window* window, SDL_Window* sdl_window) {
  SDL_Rect usable = {};
  SDL_DisplayID display = SDL_GetDisplayForWindow(sdl_window);
  if (!SDL_GetDisplayUsableBounds(display, &usable) || usable.w <= 0 || usable.h <= 0) return;
  int top = 0, left = 0, bottom = 0, right = 0;
  SDL_GetWindowBordersSize(sdl_window, &top, &left, &bottom, &right);
  const int frame_w = left + right, frame_h = top + bottom;
  const int max_w = std::max(1, usable.w - frame_w);
  const int max_h = std::max(1, usable.h - frame_h);
  int w = REXCVAR_GET(windowed_width), h = REXCVAR_GET(windowed_height);
  if (w <= 0 || h <= 0) {  // Automatic: the whole usable area, fitted below
    w = max_w;
    h = max_h;
  }
  if (w * 9 > h * 16) w = h * 16 / 9;
  if (w > max_w) {
    w = max_w;
    h = w * 9 / 16;
  }
  if (h > max_h) {
    h = max_h;
    w = h * 16 / 9;
  }
  w = std::max(w, 640);
  h = std::max(h, 360);
  // The SDK keeps its own sizes in logical pixels (physical / display scale).
  window->SetDesiredLogicalSize(window->SizeToLogical(uint32_t(w)),
                                window->SizeToLogical(uint32_t(h)));
  int client_w = 0, client_h = 0;
  SDL_GetWindowSize(sdl_window, &client_w, &client_h);
  int outer_w = client_w + frame_w, outer_h = client_h + frame_h;
  SDL_SetWindowPosition(sdl_window, usable.x + (usable.w - outer_w) / 2,
                        usable.y + std::max(0, (usable.h - outer_h) / 2));
}

}  // namespace
#endif

void SetUpGameWindow(rex::ui::Window* window) {
  if (!window) return;
  window->SetTitle("2014 FIFA World Cup Brazil: Recompiled");
#ifdef _WIN32
  HWND hwnd = FindGameWindow();
  if (!hwnd) return;
  SetIcon(hwnd);
  SetWindowSubclass(hwnd, KeepAspect, 1, 0);
  if (!window->IsFullscreen()) SizeWindow(window, hwnd);
#else
  SDL_Window* sdl_window = FindGameWindow(window->GetTitle());
  if (!sdl_window) return;
  SetIcon(sdl_window);
  SDL_SetWindowAspectRatio(sdl_window, 16.0f / 9.0f, 16.0f / 9.0f);
  if (!window->IsFullscreen()) SizeWindow(window, sdl_window);
#endif
}
