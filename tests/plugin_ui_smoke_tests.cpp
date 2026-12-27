#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace {

constexpr int kUiVisibleClients = 101;
constexpr int kUiActiveList = 102;
constexpr int kUiSearch = 103;
constexpr int kUiAdd = 201;
constexpr int kUiRemove = 202;
constexpr int kUiClear = 203;
constexpr int kUiRefresh = 204;
constexpr int kUiClose = 205;
constexpr int kUiModeBlacklist = 206;
constexpr int kUiModeWhitelist = 207;
constexpr int kUiStrengthNatural = 208;
constexpr int kUiStrengthStandard = 209;
constexpr int kUiStrengthStrong = 210;
constexpr int kUiCaptureEnabled = 211;
constexpr int kUiPlaybackEnabled = 212;
constexpr int kUiStatus = 301;
constexpr int kUiActiveGroup = 302;
constexpr int kUiTitle = 303;
constexpr int kUiDescription = 304;
constexpr int kUiAvailableGroup = 305;
constexpr int kUiModeHint = 306;
constexpr int kUiModeLabel = 307;
constexpr int kUiSearchLabel = 308;
constexpr int kUiStrengthLabel = 309;
constexpr int kUiStrengthHint = 310;
constexpr int kUiProcessingLabel = 311;
constexpr int kUiProcessingHint = 312;

#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #expression);                                               \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

using ConfigureFunction = void (*)(void *, void *);
using ShutdownFunction = void (*)();

BOOL CALLBACK find_preview_window(HWND window, LPARAM result) {
  char title[128]{};
  GetWindowTextA(window, title, static_cast<int>(sizeof(title)));
  if (std::strcmp(title, "TS3 EasyDeNoise Settings") == 0) {
    *reinterpret_cast<HWND *>(result) = window;
    return FALSE;
  }
  return TRUE;
}

HWND wait_for_preview_window() {
  for (int attempt = 0; attempt < 100; ++attempt) {
    HWND result = nullptr;
    EnumWindows(find_preview_window, reinterpret_cast<LPARAM>(&result));
    if (result != nullptr) {
      return result;
    }
    Sleep(20);
  }
  return nullptr;
}

BOOL CALLBACK count_preview_windows(HWND window, LPARAM result) {
  char title[128]{};
  GetWindowTextA(window, title, static_cast<int>(sizeof(title)));
  if (std::strcmp(title, "TS3 EasyDeNoise Settings") == 0) {
    ++*reinterpret_cast<int *>(result);
  }
  return TRUE;
}

RECT child_rect(HWND parent, int id) {
  HWND child = GetDlgItem(parent, id);
  CHECK(child != nullptr);
  RECT rect{};
  CHECK(GetWindowRect(child, &rect));
  MapWindowPoints(nullptr, parent, reinterpret_cast<POINT *>(&rect), 2);
  CHECK(rect.right > rect.left);
  CHECK(rect.bottom > rect.top);
  return rect;
}

void check_control_text(HWND window, int id, const char *expected) {
  char text[128]{};
  GetWindowTextA(GetDlgItem(window, id), text, static_cast<int>(sizeof(text)));
  CHECK(std::strcmp(text, expected) == 0);
}

void check_next_tab(HWND window, int from, int to) {
  CHECK(GetNextDlgTabItem(window, GetDlgItem(window, from), FALSE) ==
        GetDlgItem(window, to));
}

void check_layout(HWND window) {
  RECT client{};
  CHECK(GetClientRect(window, &client));
  const int required_controls[]{kUiVisibleClients,  kUiActiveList,
                                kUiSearch,          kUiAdd,
                                kUiRemove,          kUiClear,
                                kUiRefresh,         kUiClose,
                                kUiModeBlacklist,   kUiModeWhitelist,
                                kUiStatus,          kUiActiveGroup,
                                kUiTitle,           kUiDescription,
                                kUiAvailableGroup,  kUiModeHint,
                                kUiModeLabel,       kUiSearchLabel,
                                 kUiStrengthNatural, kUiStrengthStandard,
                                 kUiStrengthStrong,  kUiStrengthLabel,
                                 kUiStrengthHint,    kUiCaptureEnabled,
                                 kUiPlaybackEnabled, kUiProcessingLabel,
                                 kUiProcessingHint};
  for (const int id : required_controls) {
    const RECT rect = child_rect(window, id);
    CHECK(rect.left >= client.left);
    CHECK(rect.top >= client.top);
    CHECK(rect.right <= client.right);
    CHECK(rect.bottom <= client.bottom);
  }

  const RECT available = child_rect(window, kUiVisibleClients);
  const RECT active = child_rect(window, kUiActiveList);
  const RECT search = child_rect(window, kUiSearch);
  const RECT add = child_rect(window, kUiAdd);
  const RECT remove = child_rect(window, kUiRemove);
  CHECK(available.right < active.left);
  CHECK(available.top == active.top);
  CHECK(available.bottom == active.bottom);
  CHECK(search.right <= available.right);
  CHECK(search.bottom <= available.top);
  CHECK(add.left == available.left);
  CHECK(add.top > available.bottom);
  CHECK(remove.left == active.left);
  CHECK(remove.top == add.top);
}

bool save_window_bitmap(HWND window, const char *path) {
  RECT window_rect{};
  if (!GetWindowRect(window, &window_rect)) {
    return false;
  }
  const int width = window_rect.right - window_rect.left;
  const int height = window_rect.bottom - window_rect.top;
  HDC window_context = GetWindowDC(window);
  if (window_context == nullptr) {
    return false;
  }
  HDC memory_context = CreateCompatibleDC(window_context);
  HBITMAP bitmap = CreateCompatibleBitmap(window_context, width, height);
  if (memory_context == nullptr || bitmap == nullptr) {
    if (bitmap != nullptr) {
      DeleteObject(bitmap);
    }
    if (memory_context != nullptr) {
      DeleteDC(memory_context);
    }
    ReleaseDC(window, window_context);
    return false;
  }

  HGDIOBJ old_bitmap = SelectObject(memory_context, bitmap);
  constexpr UINT kRenderFullContent = 0x00000002U;
  const bool rendered =
      PrintWindow(window, memory_context, kRenderFullContent) != FALSE;

  BITMAPINFO bitmap_info{};
  bitmap_info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bitmap_info.bmiHeader.biWidth = width;
  bitmap_info.bmiHeader.biHeight = height;
  bitmap_info.bmiHeader.biPlanes = 1;
  bitmap_info.bmiHeader.biBitCount = 32;
  bitmap_info.bmiHeader.biCompression = BI_RGB;
  const DWORD pixel_bytes = static_cast<DWORD>(width * height * 4);
  std::vector<unsigned char> pixels(pixel_bytes);
  const bool copied =
      rendered &&
      GetDIBits(memory_context, bitmap, 0, static_cast<UINT>(height),
                pixels.data(), &bitmap_info, DIB_RGB_COLORS) != 0;

  bool saved = false;
  if (copied) {
    HANDLE file = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
      BITMAPFILEHEADER file_header{};
      file_header.bfType = 0x4D42;
      file_header.bfOffBits =
          sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
      file_header.bfSize = file_header.bfOffBits + pixel_bytes;
      DWORD written = 0;
      saved =
          WriteFile(file, &file_header, sizeof(file_header), &written,
                    nullptr) != FALSE &&
          written == sizeof(file_header) &&
          WriteFile(file, &bitmap_info.bmiHeader, sizeof(bitmap_info.bmiHeader),
                    &written, nullptr) != FALSE &&
          written == sizeof(bitmap_info.bmiHeader) &&
          WriteFile(file, pixels.data(), pixel_bytes, &written, nullptr) !=
              FALSE &&
          written == pixel_bytes;
      CloseHandle(file);
    }
  }

  SelectObject(memory_context, old_bitmap);
  DeleteObject(bitmap);
  DeleteDC(memory_context);
  ReleaseDC(window, window_context);
  return saved;
}

} // namespace

int main(int argc, char **argv) {
  CHECK(argc == 2 || argc == 3);
  (void)SetProcessDPIAware();
  HMODULE plugin = LoadLibraryA(argv[1]);
  CHECK(plugin != nullptr);
  const auto configure = reinterpret_cast<ConfigureFunction>(
      GetProcAddress(plugin, "ts3plugin_configure"));
  const auto shutdown = reinterpret_cast<ShutdownFunction>(
      GetProcAddress(plugin, "ts3plugin_shutdown"));
  CHECK(configure != nullptr);
  CHECK(shutdown != nullptr);

  const ULONGLONG start = GetTickCount64();
  configure(nullptr, nullptr);
  CHECK(GetTickCount64() - start < 2000);
  HWND window = wait_for_preview_window();
  CHECK(window != nullptr);
  check_layout(window);
  CHECK(SendMessageA(GetDlgItem(window, kUiStrengthStandard), BM_GETCHECK, 0,
                     0) == BST_CHECKED);
  CHECK(SendMessageA(GetDlgItem(window, kUiCaptureEnabled), BM_GETCHECK, 0, 0) ==
        BST_CHECKED);
  CHECK(SendMessageA(GetDlgItem(window, kUiPlaybackEnabled), BM_GETCHECK, 0,
                     0) == BST_CHECKED);
  check_control_text(window, kUiActiveGroup, "Speakers to denoise (0)");
  check_control_text(window, kUiModeHint, "Add speakers to denoise their audio.");
  check_control_text(window, kUiStatus, "No connected speakers.");
  check_next_tab(window, kUiCaptureEnabled, kUiPlaybackEnabled);
  check_next_tab(window, kUiPlaybackEnabled, kUiStrengthStandard);
  check_next_tab(window, kUiStrengthStandard, kUiModeBlacklist);
  check_next_tab(window, kUiModeBlacklist, kUiSearch);
  SendMessageA(GetDlgItem(window, kUiCaptureEnabled), BM_CLICK, 0, 0);
  CHECK(SendMessageA(GetDlgItem(window, kUiCaptureEnabled), BM_GETCHECK, 0, 0) ==
        BST_UNCHECKED);
  SendMessageA(GetDlgItem(window, kUiCaptureEnabled), BM_CLICK, 0, 0);
  CHECK(SendMessageA(GetDlgItem(window, kUiCaptureEnabled), BM_GETCHECK, 0, 0) ==
        BST_CHECKED);

  configure(nullptr, nullptr);
  int matching_windows = 0;
  EnumWindows(count_preview_windows,
              reinterpret_cast<LPARAM>(&matching_windows));
  CHECK(matching_windows == 1);

  CHECK(SetWindowPos(window, nullptr, 0, 0, 1180, 720,
                     SWP_NOMOVE | SWP_NOZORDER));
  Sleep(50);
  check_layout(window);

  SendMessageA(GetDlgItem(window, kUiModeWhitelist), BM_CLICK, 0, 0);
  CHECK(SendMessageA(GetDlgItem(window, kUiModeWhitelist), BM_GETCHECK, 0, 0) ==
        BST_CHECKED);
  check_control_text(window, kUiActiveGroup, "Speakers to bypass (0)");
  check_control_text(window, kUiModeHint, "All speakers are denoised.");
  SendMessageA(GetDlgItem(window, kUiPlaybackEnabled), BM_CLICK, 0, 0);
  check_control_text(window, kUiModeHint, "Playback denoising is off.");
  SendMessageA(GetDlgItem(window, kUiPlaybackEnabled), BM_CLICK, 0, 0);
  check_control_text(window, kUiModeHint, "All speakers are denoised.");
  SendMessageA(GetDlgItem(window, kUiStrengthStrong), BM_CLICK, 0, 0);
  CHECK(SendMessageA(GetDlgItem(window, kUiStrengthStrong), BM_GETCHECK, 0,
                     0) == BST_CHECKED);
  check_control_text(window, kUiStrengthHint,
                     "Smoothly reduces more residual noise between words.");
  check_next_tab(window, kUiPlaybackEnabled, kUiStrengthStrong);
  check_next_tab(window, kUiStrengthStrong, kUiModeWhitelist);
  check_next_tab(window, kUiModeWhitelist, kUiSearch);
  MINMAXINFO limits{};
  SendMessageA(window, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&limits));
  CHECK(SetWindowPos(window, nullptr, 0, 0, limits.ptMinTrackSize.x,
                     limits.ptMinTrackSize.y, SWP_NOMOVE | SWP_NOZORDER));
  check_layout(window);
  if (argc == 3) {
    CHECK(save_window_bitmap(window, argv[2]));
  }

  CHECK(PostMessageA(GetDlgItem(window, kUiSearch), WM_KEYDOWN, VK_ESCAPE, 0));
  for (int attempt = 0; attempt < 100 && IsWindow(window); ++attempt) {
    Sleep(20);
  }
  CHECK(!IsWindow(window));
  configure(nullptr, nullptr);
  HWND reopened_window = wait_for_preview_window();
  CHECK(reopened_window != nullptr);
  check_layout(reopened_window);
  SendMessageA(reopened_window, WM_CLOSE, 0, 0);
  shutdown();
  FreeLibrary(plugin);
  return 0;
}
