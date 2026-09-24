#include "playback_list_window.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "teamspeak/public_errors.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace teamspeak_rnoise {

#if defined(_WIN32)
namespace {

constexpr UINT kThreadShowWindow = WM_APP + 10U;
constexpr UINT kUiBringToFront = WM_APP + 11U;
constexpr const char *kWindowClassName = "TeamSpeakRNNoisePlaybackListsWindow";

using namespace playback_list_ui;

} // namespace

namespace detail {

struct PlaybackListWindowRuntime {
  explicit PlaybackListWindowRuntime(PlaybackListWindowServices value)
      : services(value) {}

  PlaybackListWindowServices services;
  std::mutex mutex;
  std::condition_variable ready_condition;
  std::thread worker;
  std::atomic<HWND> window{nullptr};
  std::atomic<uint64> pending_server{0};
  DWORD thread_id = 0;
  bool ready = false;
  bool stopping = false;

  void show(uint64 server_connection_handler_id) noexcept;
  void shutdown() noexcept;
  void thread_main() noexcept;
};

} // namespace detail

namespace {

struct ClientDisplay {
  anyID client_id = 0;
  std::string nickname;
  std::string uid;
  std::string search_key;
};

struct DenoiseListWindowState {
  detail::PlaybackListWindowRuntime *runtime = nullptr;
  uint64 server_connection_handler_id = 0;
  PlaybackListMode displayed_mode = PlaybackListMode::Blacklist;
  std::vector<ClientDisplay> clients;
  UINT dpi = 96;
  HFONT title_font = nullptr;
  HFONT body_font = nullptr;
  HFONT label_font = nullptr;
  HBRUSH background_brush = nullptr;
  HBRUSH field_brush = nullptr;
};

std::string lowercase_ascii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char character) {
                   return static_cast<char>(std::tolower(character));
                 });
  return value;
}

bool is_uid_in_set(const std::unordered_set<std::string> &values,
                   const std::string &uid) {
  return !uid.empty() && values.find(uid) != values.end();
}

bool get_client_string(const PlaybackListWindowServices &services,
                       uint64 server_connection_handler_id, anyID client_id,
                       std::size_t flag, std::string *value) {
  if (value == nullptr || services.ts3_functions == nullptr ||
      services.ts3_functions->getClientVariableAsString == nullptr) {
    return false;
  }

  char *allocated_value = nullptr;
  const unsigned int error = services.ts3_functions->getClientVariableAsString(
      server_connection_handler_id, client_id, flag, &allocated_value);
  if (error != ERROR_ok || allocated_value == nullptr) {
    if (allocated_value != nullptr &&
        services.ts3_functions->freeMemory != nullptr) {
      services.ts3_functions->freeMemory(allocated_value);
    }
    return false;
  }

  *value = allocated_value;
  if (services.ts3_functions->freeMemory != nullptr) {
    services.ts3_functions->freeMemory(allocated_value);
  }
  return !value->empty();
}

std::vector<ClientDisplay>
get_visible_clients(const PlaybackListWindowServices &services,
                    uint64 server_connection_handler_id) {
  std::vector<ClientDisplay> clients;
  if (services.ts3_functions == nullptr || services.router == nullptr ||
      services.audio_processor == nullptr ||
      services.ts3_functions->getClientList == nullptr ||
      services.ts3_functions->freeMemory == nullptr) {
    return clients;
  }

  anyID own_client_id = 0;
  if (services.ts3_functions->getClientID != nullptr) {
    (void)services.ts3_functions->getClientID(server_connection_handler_id,
                                              &own_client_id);
  }

  anyID *client_ids = nullptr;
  if (services.ts3_functions->getClientList(server_connection_handler_id,
                                            &client_ids) != ERROR_ok ||
      client_ids == nullptr) {
    return clients;
  }

  for (anyID *it = client_ids; *it != 0; ++it) {
    if (*it == own_client_id) {
      continue;
    }

    ClientDisplay client;
    client.client_id = *it;
    if (!get_client_string(services, server_connection_handler_id, *it,
                           CLIENT_NICKNAME, &client.nickname)) {
      client.nickname = "Client " + std::to_string(*it);
    }
    if (get_client_string(services, server_connection_handler_id, *it,
                          CLIENT_UNIQUE_IDENTIFIER, &client.uid)) {
      services.router->remember_client(server_connection_handler_id, *it,
                                       client.uid);
      (void)services.audio_processor->prepare_playback(
          server_connection_handler_id, *it);
    }
    client.search_key = lowercase_ascii(client.nickname + " " + client.uid +
                                        " " + std::to_string(client.client_id));
    clients.push_back(std::move(client));
  }

  services.ts3_functions->freeMemory(client_ids);
  return clients;
}

void reset_uid_streams(const PlaybackListWindowServices &services,
                       std::string_view uid) noexcept {
  if (services.router == nullptr || services.audio_processor == nullptr) {
    return;
  }
  try {
    const auto clients = services.router->cached_clients_for_uid(uid);
    for (const auto &client : clients) {
      services.audio_processor->reset_client(
          client.server_connection_handler_id, client.client_id);
    }
  } catch (...) {
    services.audio_processor->reset_playback();
  }
}

void routing_changed(const PlaybackListWindowServices &services,
                     const std::string *affected_uid = nullptr) noexcept {
  if (services.audio_processor != nullptr) {
    if (affected_uid == nullptr) {
      services.audio_processor->reset_playback();
    } else {
      reset_uid_streams(services, *affected_uid);
    }
  }
  if (services.config_changed != nullptr) {
    services.config_changed();
  }
}

DenoiseListWindowState *get_window_state(HWND hwnd) noexcept {
  return reinterpret_cast<DenoiseListWindowState *>(
      GetWindowLongPtrA(hwnd, GWLP_USERDATA));
}

UINT query_window_dpi(HWND hwnd) noexcept {
  HDC device_context = GetDC(hwnd);
  const int dpi = device_context != nullptr
                      ? GetDeviceCaps(device_context, LOGPIXELSX)
                      : 96;
  if (device_context != nullptr) {
    ReleaseDC(hwnd, device_context);
  }
  return static_cast<UINT>(dpi > 0 ? dpi : 96);
}

int scale_for_window(HWND hwnd, int value) noexcept {
  const auto *state = get_window_state(hwnd);
  const UINT dpi = state != nullptr ? state->dpi : query_window_dpi(hwnd);
  return MulDiv(value, static_cast<int>(dpi), 96);
}

HFONT create_ui_font(UINT dpi, int point_size, int weight) noexcept {
  return CreateFontA(-MulDiv(point_size, static_cast<int>(dpi), 72), 0, 0, 0,
                     weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                     OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                     DEFAULT_PITCH | FF_DONTCARE, "Segoe UI");
}

void delete_window_fonts(DenoiseListWindowState *state) noexcept {
  if (state == nullptr) {
    return;
  }
  if (state->title_font != nullptr) {
    DeleteObject(state->title_font);
    state->title_font = nullptr;
  }
  if (state->body_font != nullptr) {
    DeleteObject(state->body_font);
    state->body_font = nullptr;
  }
  if (state->label_font != nullptr) {
    DeleteObject(state->label_font);
    state->label_font = nullptr;
  }
}

void apply_window_fonts(HWND hwnd, DenoiseListWindowState *state) noexcept {
  if (state == nullptr) {
    return;
  }
  EnumChildWindows(
      hwnd,
      [](HWND child, LPARAM font) -> BOOL {
        SendMessageA(child, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
        return TRUE;
      },
      reinterpret_cast<LPARAM>(state->body_font));
  SendMessageA(GetDlgItem(hwnd, kTitle), WM_SETFONT,
               reinterpret_cast<WPARAM>(state->title_font), TRUE);
  SendMessageA(GetDlgItem(hwnd, kAvailableGroup), WM_SETFONT,
               reinterpret_cast<WPARAM>(state->label_font), TRUE);
  SendMessageA(GetDlgItem(hwnd, kActiveGroup), WM_SETFONT,
               reinterpret_cast<WPARAM>(state->label_font), TRUE);
}

void recreate_window_fonts(HWND hwnd, DenoiseListWindowState *state) noexcept {
  if (state == nullptr) {
    return;
  }
  delete_window_fonts(state);
  state->title_font = create_ui_font(state->dpi, 18, FW_SEMIBOLD);
  state->body_font = create_ui_font(state->dpi, 9, FW_NORMAL);
  state->label_font = create_ui_font(state->dpi, 10, FW_SEMIBOLD);
  apply_window_fonts(hwnd, state);
}

void layout_denoise_list_window(HWND hwnd) noexcept {
  RECT client_rect{};
  if (!GetClientRect(hwnd, &client_rect)) {
    return;
  }
  const int width = client_rect.right - client_rect.left;
  const int height = client_rect.bottom - client_rect.top;
  const int margin = scale_for_window(hwnd, 24);
  const int control_gap = scale_for_window(hwnd, 132);
  const int column_width = std::max(scale_for_window(hwnd, 220),
                                    (width - margin * 2 - control_gap) / 2);
  const int right_x = margin + column_width + control_gap;
  const int title_y = scale_for_window(hwnd, 16);
  const int description_y = scale_for_window(hwnd, 52);
  const int processing_y = scale_for_window(hwnd, 91);
  const int mode_y = scale_for_window(hwnd, 132);
  const int strength_y = scale_for_window(hwnd, 173);
  const int list_header_y = scale_for_window(hwnd, 222);
  const int list_y = scale_for_window(hwnd, 254);
  const int footer_height = scale_for_window(hwnd, 62);
  const int list_height =
      std::max(scale_for_window(hwnd, 170), height - list_y - footer_height);
  const int button_width = scale_for_window(hwnd, 96);
  const int button_height = scale_for_window(hwnd, 34);
  const int center_x = margin + column_width + (control_gap - button_width) / 2;

  MoveWindow(GetDlgItem(hwnd, kTitle), margin, title_y, width - margin * 2,
             scale_for_window(hwnd, 30), TRUE);
  MoveWindow(GetDlgItem(hwnd, kDescription), margin, description_y,
             width - margin * 2, scale_for_window(hwnd, 28), TRUE);
  MoveWindow(GetDlgItem(hwnd, kProcessingLabel), margin,
             processing_y + scale_for_window(hwnd, 7),
             scale_for_window(hwnd, 108), scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kCaptureEnabled),
             margin + scale_for_window(hwnd, 112), processing_y,
             scale_for_window(hwnd, 142), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kPlaybackEnabled),
             margin + scale_for_window(hwnd, 260), processing_y,
             scale_for_window(hwnd, 142), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kProcessingHint),
             margin + scale_for_window(hwnd, 420),
             processing_y + scale_for_window(hwnd, 7),
             width - margin * 2 - scale_for_window(hwnd, 420),
             scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kModeLabel), margin,
             mode_y + scale_for_window(hwnd, 7), scale_for_window(hwnd, 108),
             scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kModeBlacklist),
             margin + scale_for_window(hwnd, 112), mode_y,
             scale_for_window(hwnd, 110), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kModeWhitelist),
             margin + scale_for_window(hwnd, 228), mode_y,
             scale_for_window(hwnd, 110), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kModeHint), margin + scale_for_window(hwnd, 356),
             mode_y + scale_for_window(hwnd, 7),
             width - margin * 2 - scale_for_window(hwnd, 356),
             scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kStrengthLabel), margin,
             strength_y + scale_for_window(hwnd, 7),
             scale_for_window(hwnd, 108), scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kStrengthNatural),
             margin + scale_for_window(hwnd, 112), strength_y,
             scale_for_window(hwnd, 100), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kStrengthStandard),
             margin + scale_for_window(hwnd, 218), strength_y,
             scale_for_window(hwnd, 100), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kStrengthStrong),
             margin + scale_for_window(hwnd, 324), strength_y,
             scale_for_window(hwnd, 100), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kStrengthHint),
             margin + scale_for_window(hwnd, 440),
             strength_y + scale_for_window(hwnd, 7),
             width - margin * 2 - scale_for_window(hwnd, 440),
             scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kAvailableGroup), margin, list_header_y,
             scale_for_window(hwnd, 128), scale_for_window(hwnd, 24), TRUE);
  MoveWindow(GetDlgItem(hwnd, kSearchLabel),
             margin + scale_for_window(hwnd, 136),
             list_header_y + scale_for_window(hwnd, 2),
             scale_for_window(hwnd, 50), scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kSearch), margin + scale_for_window(hwnd, 188),
             list_header_y - scale_for_window(hwnd, 3),
             column_width - scale_for_window(hwnd, 188),
             scale_for_window(hwnd, 29), TRUE);
  MoveWindow(GetDlgItem(hwnd, kActiveGroup), right_x, list_header_y,
             column_width - scale_for_window(hwnd, 94),
             scale_for_window(hwnd, 24), TRUE);
  MoveWindow(GetDlgItem(hwnd, kClear),
             right_x + column_width - scale_for_window(hwnd, 88),
             list_header_y - scale_for_window(hwnd, 3),
             scale_for_window(hwnd, 88), scale_for_window(hwnd, 29), TRUE);
  MoveWindow(GetDlgItem(hwnd, kVisibleClients), margin, list_y, column_width,
             list_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kActiveList), right_x, list_y, column_width,
             list_height, TRUE);

  const int center_y =
      list_y + list_height / 2 - button_height - scale_for_window(hwnd, 6);
  MoveWindow(GetDlgItem(hwnd, kAdd), center_x, center_y, button_width,
             button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kRemove), center_x,
             center_y + button_height + scale_for_window(hwnd, 12),
             button_width, button_height, TRUE);

  const int footer_y = list_y + list_height + scale_for_window(hwnd, 14);
  MoveWindow(GetDlgItem(hwnd, kRefresh), margin, footer_y,
             scale_for_window(hwnd, 92), button_height, TRUE);
  MoveWindow(GetDlgItem(hwnd, kStatus), margin + scale_for_window(hwnd, 108),
             footer_y + scale_for_window(hwnd, 7),
             width - margin * 2 - scale_for_window(hwnd, 222),
             scale_for_window(hwnd, 22), TRUE);
  MoveWindow(GetDlgItem(hwnd, kClose),
             width - margin - scale_for_window(hwnd, 98), footer_y,
             scale_for_window(hwnd, 98), button_height, TRUE);
}

std::string current_search_text(HWND hwnd) {
  HWND search = GetDlgItem(hwnd, kSearch);
  const int length = GetWindowTextLengthA(search);
  if (length <= 0) {
    return {};
  }
  std::vector<char> buffer(static_cast<std::size_t>(length) + 1U, '\0');
  GetWindowTextA(search, buffer.data(), static_cast<int>(buffer.size()));
  return lowercase_ascii(buffer.data());
}

void free_listbox_uid_items(HWND listbox) noexcept {
  const LRESULT count = SendMessageA(listbox, LB_GETCOUNT, 0, 0);
  if (count == LB_ERR) {
    return;
  }
  for (LRESULT index = 0; index < count; ++index) {
    auto *uid = reinterpret_cast<std::string *>(
        SendMessageA(listbox, LB_GETITEMDATA, static_cast<WPARAM>(index), 0));
    delete uid;
  }
}

void listbox_add_client(HWND listbox, const ClientDisplay &client,
                        const PlaybackRoutingSnapshot &routing) {
  std::string label =
      client.nickname + "  (ID " + std::to_string(client.client_id) + ")";
  if (!client.uid.empty()) {
    const bool in_blacklist = is_uid_in_set(routing.blacklist_uids, client.uid);
    const bool in_whitelist = is_uid_in_set(routing.whitelist_uids, client.uid);
    if (in_blacklist && in_whitelist) {
      label += " [blacklist, whitelist]";
    } else if (in_blacklist) {
      label += " [blacklist]";
    } else if (in_whitelist) {
      label += " [whitelist]";
    }
  }
  const LRESULT index = SendMessageA(listbox, LB_ADDSTRING, 0,
                                     reinterpret_cast<LPARAM>(label.c_str()));
  if (index >= 0) {
    SendMessageA(listbox, LB_SETITEMDATA, static_cast<WPARAM>(index),
                 static_cast<LPARAM>(client.client_id));
  }
}

void populate_denoise_list_window(HWND hwnd, DenoiseListWindowState &state,
                                  const PlaybackRoutingSnapshot &routing) {
  HWND clients_list = GetDlgItem(hwnd, kVisibleClients);
  HWND active_list = GetDlgItem(hwnd, kActiveList);
  SendMessageA(clients_list, LB_RESETCONTENT, 0, 0);
  free_listbox_uid_items(active_list);
  SendMessageA(active_list, LB_RESETCONTENT, 0, 0);

  const std::string search_text = current_search_text(hwnd);
  std::unordered_set<std::string> displayed_uids;
  const bool blacklist_mode = routing.mode == PlaybackListMode::Blacklist;
  const auto settings = state.runtime->services.audio_processor->settings();
  const auto suppression_mode = settings.suppression_mode;
  const char *suppression_label =
      suppression_mode == SuppressionMode::Natural  ? "Natural"
      : suppression_mode == SuppressionMode::Strong ? "Strong"
                                                    : "Standard";
  state.displayed_mode = routing.mode;
  const auto &active_uids =
      blacklist_mode ? routing.blacklist_uids : routing.whitelist_uids;
  std::size_t visible_count = 0;
  for (const auto &client : state.clients) {
    if (!search_text.empty() &&
        client.search_key.find(search_text) == std::string::npos) {
      continue;
    }
    listbox_add_client(clients_list, client, routing);
    ++visible_count;
  }

  for (const auto &client : state.clients) {
    if (!is_uid_in_set(active_uids, client.uid)) {
      continue;
    }
    std::string label =
        client.nickname + "  (ID " + std::to_string(client.client_id) + ")";
    const LRESULT index = SendMessageA(active_list, LB_ADDSTRING, 0,
                                       reinterpret_cast<LPARAM>(label.c_str()));
    if (index >= 0) {
      auto *uid = new (std::nothrow) std::string(client.uid);
      if (uid != nullptr) {
        SendMessageA(active_list, LB_SETITEMDATA, static_cast<WPARAM>(index),
                     reinterpret_cast<LPARAM>(uid));
        displayed_uids.insert(client.uid);
      }
    }
  }

  for (const auto &uid_value : active_uids) {
    if (displayed_uids.find(uid_value) != displayed_uids.end()) {
      continue;
    }
    const std::string label = "UID: " + uid_value;
    const LRESULT index = SendMessageA(active_list, LB_ADDSTRING, 0,
                                       reinterpret_cast<LPARAM>(label.c_str()));
    if (index >= 0) {
      auto *uid = new (std::nothrow) std::string(uid_value);
      if (uid != nullptr) {
        SendMessageA(active_list, LB_SETITEMDATA, static_cast<WPARAM>(index),
                     reinterpret_cast<LPARAM>(uid));
      }
    }
  }

  const bool capture_active = settings.enabled && settings.capture_enabled;
  const bool playback_active = settings.enabled && settings.playback_enabled;
  char status[320]{};
  std::snprintf(status, sizeof(status),
                "Mic %s  |  Playback %s  |  %s  |  %s  |  %zu shown  |  "
                "%zu active",
                capture_active ? "on" : "off",
                playback_active ? "on" : "off",
                blacklist_mode ? "Blacklist" : "Whitelist", suppression_label,
                visible_count, active_uids.size());
  SetWindowTextA(GetDlgItem(hwnd, kStatus), status);
  SetWindowTextA(GetDlgItem(hwnd, kActiveGroup),
                 blacklist_mode ? "Users to denoise" : "Users to bypass");
  SetWindowTextA(
      GetDlgItem(hwnd, kModeHint),
      blacklist_mode
          ? "Only listed users are denoised; everyone else is unchanged."
          : "Everyone is denoised except users in this list.");
  SendMessageA(GetDlgItem(hwnd, kModeBlacklist), BM_SETCHECK,
               blacklist_mode ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageA(GetDlgItem(hwnd, kModeWhitelist), BM_SETCHECK,
               blacklist_mode ? BST_UNCHECKED : BST_CHECKED, 0);
  SendMessageA(GetDlgItem(hwnd, kCaptureEnabled), BM_SETCHECK,
               capture_active ? BST_CHECKED : BST_UNCHECKED, 0);
  SendMessageA(GetDlgItem(hwnd, kPlaybackEnabled), BM_SETCHECK,
               playback_active ? BST_CHECKED : BST_UNCHECKED, 0);
  SetWindowTextA(
      GetDlgItem(hwnd, kProcessingHint),
      settings.enabled
          ? "Changes apply immediately and are saved automatically."
          : "Both channels are paused; enable either switch to resume.");
  SendMessageA(GetDlgItem(hwnd, kStrengthNatural), BM_SETCHECK,
               suppression_mode == SuppressionMode::Natural ? BST_CHECKED
                                                            : BST_UNCHECKED,
               0);
  SendMessageA(GetDlgItem(hwnd, kStrengthStandard), BM_SETCHECK,
               suppression_mode == SuppressionMode::Standard ? BST_CHECKED
                                                             : BST_UNCHECKED,
               0);
  SendMessageA(GetDlgItem(hwnd, kStrengthStrong), BM_SETCHECK,
               suppression_mode == SuppressionMode::Strong ? BST_CHECKED
                                                           : BST_UNCHECKED,
               0);
  const char *strength_hint =
      suppression_mode == SuppressionMode::Natural
          ? "Preserves extra voice detail while speech is present."
      : suppression_mode == SuppressionMode::Strong
          ? "Smoothly reduces more residual noise between words."
          : "Original RNNoise output with no additional processing.";
  SetWindowTextA(GetDlgItem(hwnd, kStrengthHint), strength_hint);
  EnableWindow(GetDlgItem(hwnd, kAdd), FALSE);
  EnableWindow(GetDlgItem(hwnd, kRemove), FALSE);
  EnableWindow(GetDlgItem(hwnd, kClear), active_uids.empty() ? FALSE : TRUE);
}

void refresh_denoise_list_window(HWND hwnd) {
  auto *state = get_window_state(hwnd);
  if (state == nullptr || state->runtime == nullptr ||
      state->runtime->services.router == nullptr) {
    return;
  }
  state->clients = get_visible_clients(state->runtime->services,
                                       state->server_connection_handler_id);
  std::sort(state->clients.begin(), state->clients.end(),
            [](const ClientDisplay &left, const ClientDisplay &right) {
              return left.search_key < right.search_key;
            });
  populate_denoise_list_window(hwnd, *state,
                               state->runtime->services.router->snapshot());
}

void add_selected_client_to_active_list(HWND hwnd) {
  const LRESULT selected =
      SendMessageA(GetDlgItem(hwnd, kVisibleClients), LB_GETCURSEL, 0, 0);
  if (selected == LB_ERR) {
    return;
  }
  const auto client_id = static_cast<anyID>(
      SendMessageA(GetDlgItem(hwnd, kVisibleClients), LB_GETITEMDATA,
                   static_cast<WPARAM>(selected), 0));
  auto *state = get_window_state(hwnd);
  if (state == nullptr || state->runtime == nullptr || client_id == 0) {
    return;
  }
  const auto &services = state->runtime->services;
  std::string uid;
  if (get_client_string(services, state->server_connection_handler_id,
                        client_id, CLIENT_UNIQUE_IDENTIFIER, &uid)) {
    services.router->remember_client(state->server_connection_handler_id,
                                     client_id, uid);
    (void)services.audio_processor->prepare_playback(
        state->server_connection_handler_id, client_id);
    if (services.router->add_uid(state->displayed_mode, uid)) {
      routing_changed(services, &uid);
    }
  }
  refresh_denoise_list_window(hwnd);
}

void remove_selected_uid_entry(HWND hwnd) {
  HWND list = GetDlgItem(hwnd, kActiveList);
  const LRESULT selected = SendMessageA(list, LB_GETCURSEL, 0, 0);
  if (selected == LB_ERR) {
    return;
  }
  auto *state = get_window_state(hwnd);
  auto *uid = reinterpret_cast<std::string *>(
      SendMessageA(list, LB_GETITEMDATA, static_cast<WPARAM>(selected), 0));
  if (state != nullptr && state->runtime != nullptr && uid != nullptr &&
      state->runtime->services.router->remove_uid(state->displayed_mode,
                                                  *uid)) {
    routing_changed(state->runtime->services, uid);
  }
  refresh_denoise_list_window(hwnd);
}

void clear_active_uid_set(HWND hwnd) {
  auto *state = get_window_state(hwnd);
  if (state == nullptr || state->runtime == nullptr) {
    return;
  }
  const auto routing = state->runtime->services.router->snapshot();
  const auto &active_uids = state->displayed_mode == PlaybackListMode::Blacklist
                                ? routing.blacklist_uids
                                : routing.whitelist_uids;
  if (active_uids.empty()) {
    return;
  }
  const char *message = state->displayed_mode == PlaybackListMode::Blacklist
                            ? "Clear every user from the playback blacklist?"
                            : "Clear every user from the playback whitelist?";
  if (MessageBoxA(hwnd, message, "TS3 EasyDeNoise",
                  MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) {
    return;
  }
  if (state->runtime->services.router->clear(state->displayed_mode)) {
    routing_changed(state->runtime->services);
  }
  refresh_denoise_list_window(hwnd);
}

void set_suppression_mode(HWND hwnd, SuppressionMode mode) {
  auto *state = get_window_state(hwnd);
  if (state == nullptr || state->runtime == nullptr ||
      state->runtime->services.audio_processor == nullptr) {
    return;
  }
  auto &services = state->runtime->services;
  if (services.audio_processor->settings().suppression_mode != mode) {
    services.audio_processor->set_suppression_mode(mode);
    if (services.config_changed != nullptr) {
      services.config_changed();
    }
  }
  populate_denoise_list_window(hwnd, *state, services.router->snapshot());
}

void set_channel_processing_enabled(HWND hwnd, bool capture, bool enabled) {
  auto *state = get_window_state(hwnd);
  if (state == nullptr || state->runtime == nullptr ||
      state->runtime->services.audio_processor == nullptr ||
      state->runtime->services.router == nullptr) {
    return;
  }

  auto &services = state->runtime->services;
  const auto settings = services.audio_processor->settings();
  const bool current =
      settings.enabled &&
      (capture ? settings.capture_enabled : settings.playback_enabled);
  if (current != enabled) {
    if (enabled && !settings.enabled) {
      // Preserve the other channel's currently effective off state when the
      // legacy global switch is resumed from this two-switch panel.
      if (capture) {
        services.audio_processor->set_playback_enabled(false);
        services.audio_processor->set_capture_enabled(true);
      } else {
        services.audio_processor->set_capture_enabled(false);
        services.audio_processor->set_playback_enabled(true);
      }
      services.audio_processor->set_enabled(true);
    } else if (capture) {
      services.audio_processor->set_capture_enabled(enabled);
    } else {
      services.audio_processor->set_playback_enabled(enabled);
    }
    if (services.config_changed != nullptr) {
      services.config_changed();
    }
  }
  populate_denoise_list_window(hwnd, *state, services.router->snapshot());
}

bool draw_action_button(HWND hwnd, const DRAWITEMSTRUCT *item) noexcept {
  if (item == nullptr || item->CtlType != ODT_BUTTON) {
    return false;
  }

  const bool disabled = (item->itemState & ODS_DISABLED) != 0;
  const bool pressed = (item->itemState & ODS_SELECTED) != 0;
  COLORREF background = RGB(255, 255, 255);
  COLORREF border = RGB(203, 213, 225);
  COLORREF text_color = RGB(51, 65, 85);
  if (disabled) {
    background = RGB(238, 242, 247);
    border = RGB(226, 232, 240);
    text_color = RGB(148, 163, 184);
  } else if (item->CtlID == kAdd) {
    background = pressed ? RGB(29, 78, 216) : RGB(37, 99, 235);
    border = background;
    text_color = RGB(255, 255, 255);
  } else if (item->CtlID == kClose) {
    background = pressed ? RGB(15, 23, 42) : RGB(30, 41, 59);
    border = background;
    text_color = RGB(255, 255, 255);
  } else if (item->CtlID == kClear) {
    background = pressed ? RGB(255, 228, 230) : RGB(255, 241, 242);
    border = RGB(254, 205, 211);
    text_color = RGB(190, 18, 60);
  } else if (pressed) {
    background = RGB(241, 245, 249);
  }

  const auto *state = get_window_state(hwnd);
  if (state != nullptr && state->background_brush != nullptr) {
    FillRect(item->hDC, &item->rcItem, state->background_brush);
  }
  RECT button_rect = item->rcItem;
  InflateRect(&button_rect, -1, -1);
  HBRUSH button_brush = CreateSolidBrush(background);
  HPEN button_pen = CreatePen(PS_SOLID, 1, border);
  if (button_brush != nullptr && button_pen != nullptr) {
    HGDIOBJ old_brush = SelectObject(item->hDC, button_brush);
    HGDIOBJ old_pen = SelectObject(item->hDC, button_pen);
    const int radius = scale_for_window(hwnd, 7);
    RoundRect(item->hDC, button_rect.left, button_rect.top, button_rect.right,
              button_rect.bottom, radius, radius);
    SelectObject(item->hDC, old_pen);
    SelectObject(item->hDC, old_brush);
  }
  if (button_pen != nullptr) {
    DeleteObject(button_pen);
  }
  if (button_brush != nullptr) {
    DeleteObject(button_brush);
  }

  char label[64]{};
  GetWindowTextA(item->hwndItem, label, static_cast<int>(sizeof(label)));
  SetBkMode(item->hDC, TRANSPARENT);
  SetTextColor(item->hDC, text_color);
  DrawTextA(item->hDC, label, -1, &button_rect,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  if ((item->itemState & ODS_FOCUS) != 0) {
    RECT focus_rect = button_rect;
    InflateRect(&focus_rect, -scale_for_window(hwnd, 4),
                -scale_for_window(hwnd, 4));
    DrawFocusRect(item->hDC, &focus_rect);
  }
  return true;
}

void create_child_controls(HWND hwnd) {
  CreateWindowExA(0, "STATIC", "EasyDeNoise Settings",
                  WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kTitle)), nullptr,
                  nullptr);
  CreateWindowExA(0, "STATIC",
                  "Control microphone and playback denoising, then choose "
                  "which remote users playback filtering applies to.",
                  WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kDescription)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "Denoising", WS_CHILD | WS_VISIBLE, 0, 0, 0,
                  0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kProcessingLabel)),
                  nullptr, nullptr);
  CreateWindowExA(
      0, "BUTTON", "Microphone",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE |
          WS_GROUP,
      0, 0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kCaptureEnabled)), nullptr,
      nullptr);
  CreateWindowExA(
      0, "BUTTON", "Playback",
      WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_AUTOCHECKBOX | BS_PUSHLIKE, 0, 0,
      0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kPlaybackEnabled)), nullptr,
      nullptr);
  CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kProcessingHint)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "Playback policy", WS_CHILD | WS_VISIBLE, 0, 0,
                  0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kModeLabel)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Blacklist",
                  WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_PUSHLIKE |
                      WS_GROUP | WS_TABSTOP,
                  0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kModeBlacklist)),
                  nullptr, nullptr);
  CreateWindowExA(
      0, "BUTTON", "Whitelist",
      WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_PUSHLIKE | WS_TABSTOP, 0,
      0, 0, 0, hwnd,
      reinterpret_cast<HMENU>(static_cast<INT_PTR>(kModeWhitelist)), nullptr,
      nullptr);
  CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kModeHint)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "Suppression", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                  hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStrengthLabel)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Natural",
                  WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_PUSHLIKE |
                      WS_GROUP | WS_TABSTOP,
                  0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStrengthNatural)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Standard",
                  WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_PUSHLIKE |
                      WS_TABSTOP,
                  0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(
                      static_cast<INT_PTR>(kStrengthStandard)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Strong",
                  WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | BS_PUSHLIKE |
                      WS_TABSTOP,
                  0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStrengthStrong)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStrengthHint)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "Available clients", WS_CHILD | WS_VISIBLE, 0, 0,
                  0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAvailableGroup)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "Search", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                  hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSearchLabel)),
                  nullptr, nullptr);
  CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 0,
                  0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSearch)), nullptr,
                  nullptr);
  CreateWindowExA(0, "STATIC", "Active list", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0,
                  hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActiveGroup)),
                  nullptr, nullptr);
  CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", "",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY |
                      LBS_NOINTEGRALHEIGHT,
                  0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kVisibleClients)),
                  nullptr, nullptr);
  CreateWindowExA(WS_EX_CLIENTEDGE, "LISTBOX", "",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY |
                      LBS_NOINTEGRALHEIGHT,
                  0, 0, 0, 0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kActiveList)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Add  >",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0,
                  hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kAdd)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "<  Remove",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0,
                  hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRemove)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Clear list",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0,
                  hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kClear)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Refresh",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0,
                  hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kRefresh)),
                  nullptr, nullptr);
  CreateWindowExA(0, "BUTTON", "Close",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, 0, 0, 0, 0,
                  hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kClose)),
                  nullptr, nullptr);
  CreateWindowExA(0, "STATIC", "", WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 0, 0,
                  hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kStatus)),
                  nullptr, nullptr);
}

LRESULT window_proc_impl(HWND hwnd, UINT message, WPARAM w_param,
                         LPARAM l_param) {
  switch (message) {
  case WM_CREATE: {
    const auto *create = reinterpret_cast<CREATESTRUCTA *>(l_param);
    auto *state =
        reinterpret_cast<DenoiseListWindowState *>(create->lpCreateParams);
    SetWindowLongPtrA(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
    state->runtime->window.store(hwnd, std::memory_order_release);
    state->dpi = query_window_dpi(hwnd);
    state->background_brush = CreateSolidBrush(RGB(246, 248, 251));
    state->field_brush = CreateSolidBrush(RGB(255, 255, 255));
    create_child_controls(hwnd);
    recreate_window_fonts(hwnd, state);
    layout_denoise_list_window(hwnd);
    refresh_denoise_list_window(hwnd);
    return 0;
  }
  case WM_COMMAND: {
    auto *state = get_window_state(hwnd);
    if (state == nullptr || state->runtime == nullptr) {
      break;
    }
    auto &services = state->runtime->services;
    switch (LOWORD(w_param)) {
    case kCaptureEnabled:
      if (HIWORD(w_param) == BN_CLICKED) {
        const bool enabled =
            SendMessageA(GetDlgItem(hwnd, kCaptureEnabled), BM_GETCHECK, 0, 0) ==
            BST_CHECKED;
        set_channel_processing_enabled(hwnd, true, enabled);
      }
      return 0;
    case kPlaybackEnabled:
      if (HIWORD(w_param) == BN_CLICKED) {
        const bool enabled = SendMessageA(GetDlgItem(hwnd, kPlaybackEnabled),
                                          BM_GETCHECK, 0, 0) == BST_CHECKED;
        set_channel_processing_enabled(hwnd, false, enabled);
      }
      return 0;
    case kSearch:
      if (HIWORD(w_param) == EN_CHANGE) {
        populate_denoise_list_window(hwnd, *state, services.router->snapshot());
      }
      return 0;
    case kVisibleClients:
      if (HIWORD(w_param) == LBN_SELCHANGE) {
        EnableWindow(GetDlgItem(hwnd, kAdd), TRUE);
      } else if (HIWORD(w_param) == LBN_DBLCLK) {
        add_selected_client_to_active_list(hwnd);
      }
      return 0;
    case kActiveList:
      if (HIWORD(w_param) == LBN_SELCHANGE) {
        EnableWindow(GetDlgItem(hwnd, kRemove), TRUE);
      } else if (HIWORD(w_param) == LBN_DBLCLK) {
        remove_selected_uid_entry(hwnd);
      }
      return 0;
    case kModeBlacklist:
      if (services.router->set_mode(PlaybackListMode::Blacklist)) {
        routing_changed(services);
      }
      refresh_denoise_list_window(hwnd);
      return 0;
    case kModeWhitelist:
      if (services.router->set_mode(PlaybackListMode::Whitelist)) {
        routing_changed(services);
      }
      refresh_denoise_list_window(hwnd);
      return 0;
    case kStrengthNatural:
      set_suppression_mode(hwnd, SuppressionMode::Natural);
      return 0;
    case kStrengthStandard:
      set_suppression_mode(hwnd, SuppressionMode::Standard);
      return 0;
    case kStrengthStrong:
      set_suppression_mode(hwnd, SuppressionMode::Strong);
      return 0;
    case kAdd:
      add_selected_client_to_active_list(hwnd);
      return 0;
    case kRemove:
      remove_selected_uid_entry(hwnd);
      return 0;
    case kClear:
      clear_active_uid_set(hwnd);
      return 0;
    case kRefresh:
      refresh_denoise_list_window(hwnd);
      return 0;
    case kClose:
      DestroyWindow(hwnd);
      return 0;
    default:
      break;
    }
    break;
  }
  case WM_SIZE:
    if (w_param != SIZE_MINIMIZED) {
      layout_denoise_list_window(hwnd);
    }
    return 0;
  case WM_DPICHANGED: {
    auto *state = get_window_state(hwnd);
    if (state != nullptr) {
      state->dpi = HIWORD(w_param) != 0 ? HIWORD(w_param) : 96;
      recreate_window_fonts(hwnd, state);
      const auto *suggested = reinterpret_cast<const RECT *>(l_param);
      SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                   suggested->right - suggested->left,
                   suggested->bottom - suggested->top,
                   SWP_NOACTIVATE | SWP_NOZORDER);
      layout_denoise_list_window(hwnd);
    }
    return 0;
  }
  case WM_DRAWITEM:
    if (draw_action_button(hwnd,
                           reinterpret_cast<const DRAWITEMSTRUCT *>(l_param))) {
      return TRUE;
    }
    break;
  case WM_GETMINMAXINFO: {
    auto *minimum = reinterpret_cast<MINMAXINFO *>(l_param);
    minimum->ptMinTrackSize.x = scale_for_window(hwnd, 860);
    minimum->ptMinTrackSize.y = scale_for_window(hwnd, 600);
    return 0;
  }
  case WM_ERASEBKGND: {
    const auto *state = get_window_state(hwnd);
    if (state != nullptr && state->background_brush != nullptr) {
      RECT client_rect{};
      GetClientRect(hwnd, &client_rect);
      FillRect(reinterpret_cast<HDC>(w_param), &client_rect,
               state->background_brush);
      return 1;
    }
    break;
  }
  case WM_CTLCOLORSTATIC:
  case WM_CTLCOLORBTN: {
    const auto *state = get_window_state(hwnd);
    auto device_context = reinterpret_cast<HDC>(w_param);
    SetTextColor(device_context, RGB(31, 41, 55));
    SetBkMode(device_context, TRANSPARENT);
    if (state != nullptr && state->background_brush != nullptr) {
      return reinterpret_cast<LRESULT>(state->background_brush);
    }
    break;
  }
  case WM_CTLCOLOREDIT:
  case WM_CTLCOLORLISTBOX: {
    const auto *state = get_window_state(hwnd);
    auto device_context = reinterpret_cast<HDC>(w_param);
    SetTextColor(device_context, RGB(17, 24, 39));
    SetBkColor(device_context, RGB(255, 255, 255));
    if (state != nullptr && state->field_brush != nullptr) {
      return reinterpret_cast<LRESULT>(state->field_brush);
    }
    break;
  }
  case kUiBringToFront: {
    auto *state = get_window_state(hwnd);
    if (state != nullptr && state->runtime != nullptr) {
      state->server_connection_handler_id =
          state->runtime->pending_server.load(std::memory_order_acquire);
    }
    ShowWindow(hwnd, IsIconic(hwnd) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(hwnd);
    refresh_denoise_list_window(hwnd);
    return 0;
  }
  case WM_CLOSE:
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    free_listbox_uid_items(GetDlgItem(hwnd, kActiveList));
    return 0;
  case WM_NCDESTROY: {
    auto *state = get_window_state(hwnd);
    SetWindowLongPtrA(hwnd, GWLP_USERDATA, 0);
    if (state != nullptr) {
      delete_window_fonts(state);
      if (state->background_brush != nullptr) {
        DeleteObject(state->background_brush);
      }
      if (state->field_brush != nullptr) {
        DeleteObject(state->field_brush);
      }
      if (state->runtime != nullptr) {
        HWND expected = hwnd;
        (void)state->runtime->window.compare_exchange_strong(
            expected, nullptr, std::memory_order_acq_rel);
      }
      delete state;
    }
    return DefWindowProcA(hwnd, message, w_param, l_param);
  }
  default:
    break;
  }
  return DefWindowProcA(hwnd, message, w_param, l_param);
}

LRESULT CALLBACK denoise_list_window_proc(HWND hwnd, UINT message,
                                          WPARAM w_param,
                                          LPARAM l_param) noexcept {
  try {
    return window_proc_impl(hwnd, message, w_param, l_param);
  } catch (...) {
    return DefWindowProcA(hwnd, message, w_param, l_param);
  }
}

HINSTANCE plugin_module_instance() noexcept {
  HMODULE module = nullptr;
  (void)GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&denoise_list_window_proc),
                           &module);
  return module;
}

HWND create_denoise_list_window(detail::PlaybackListWindowRuntime *runtime,
                                uint64 server_connection_handler_id) {
  if (runtime == nullptr) {
    return nullptr;
  }

  HINSTANCE instance = plugin_module_instance();
  WNDCLASSEXA window_class{};
  window_class.cbSize = sizeof(window_class);
  window_class.lpfnWndProc = denoise_list_window_proc;
  window_class.hInstance = instance;
  window_class.hCursor = LoadCursor(nullptr, IDC_ARROW);
  window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
  window_class.lpszClassName = kWindowClassName;
  if (RegisterClassExA(&window_class) == 0 &&
      GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
    return nullptr;
  }

  auto *state = new (std::nothrow) DenoiseListWindowState{};
  if (state == nullptr) {
    return nullptr;
  }
  state->runtime = runtime;
  state->server_connection_handler_id = server_connection_handler_id;
  const UINT dpi = query_window_dpi(GetDesktopWindow());
  HWND window = CreateWindowExA(
      WS_EX_CONTROLPARENT, kWindowClassName, kWindowTitle, WS_OVERLAPPEDWINDOW,
      CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(980, static_cast<int>(dpi), 96),
      MulDiv(680, static_cast<int>(dpi), 96), nullptr, nullptr, instance,
      state);
  if (window == nullptr) {
    delete state;
    return nullptr;
  }
  ShowWindow(window, SW_SHOW);
  UpdateWindow(window);
  SetFocus(GetDlgItem(window, kSearch));
  return window;
}

} // namespace

void detail::PlaybackListWindowRuntime::show(
    uint64 server_connection_handler_id) noexcept {
  try {
    DWORD destination_thread = 0;
    {
      std::unique_lock<std::mutex> lock(mutex);
      if (stopping) {
        return;
      }
      pending_server.store(server_connection_handler_id,
                           std::memory_order_release);
      if (!worker.joinable()) {
        ready = false;
        worker = std::thread(&PlaybackListWindowRuntime::thread_main, this);
        ready_condition.wait(lock, [this] { return ready; });
      }
      destination_thread = thread_id;
    }
    if (destination_thread != 0) {
      (void)PostThreadMessageA(destination_thread, kThreadShowWindow, 0, 0);
    }
  } catch (...) {
    // UI failures never affect audio processing.
  }
}

void detail::PlaybackListWindowRuntime::shutdown() noexcept {
  DWORD destination_thread = 0;
  {
    std::lock_guard<std::mutex> lock(mutex);
    if (!worker.joinable()) {
      return;
    }
    stopping = true;
    destination_thread = thread_id;
  }

  if (destination_thread != 0) {
    (void)PostThreadMessageA(destination_thread, WM_QUIT, 0, 0);
  }
  if (worker.get_id() != std::this_thread::get_id()) {
    worker.join();
  } else {
    worker.detach();
  }

  std::lock_guard<std::mutex> lock(mutex);
  thread_id = 0;
  ready = false;
  stopping = false;
  window.store(nullptr, std::memory_order_release);
}

void detail::PlaybackListWindowRuntime::thread_main() noexcept {
  MSG message{};
  (void)PeekMessageA(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
  {
    std::lock_guard<std::mutex> lock(mutex);
    thread_id = GetCurrentThreadId();
    ready = true;
  }
  ready_condition.notify_all();

  while (GetMessageA(&message, nullptr, 0, 0) > 0) {
    if (message.hwnd == nullptr && message.message == kThreadShowWindow) {
      HWND current_window = window.load(std::memory_order_acquire);
      if (current_window != nullptr && IsWindow(current_window)) {
        (void)PostMessageA(current_window, kUiBringToFront, 0, 0);
      } else {
        (void)create_denoise_list_window(
            this, pending_server.load(std::memory_order_acquire));
      }
      continue;
    }
    TranslateMessage(&message);
    DispatchMessageA(&message);
  }

  HWND current_window = window.load(std::memory_order_acquire);
  if (current_window != nullptr && IsWindow(current_window)) {
    DestroyWindow(current_window);
  }
  (void)UnregisterClassA(kWindowClassName, plugin_module_instance());
}

#else

namespace detail {
struct PlaybackListWindowRuntime {
  explicit PlaybackListWindowRuntime(PlaybackListWindowServices) {}
};
} // namespace detail

#endif

PlaybackListWindowController::PlaybackListWindowController(
    PlaybackListWindowServices services)
    : runtime_(std::make_unique<detail::PlaybackListWindowRuntime>(services)) {}

PlaybackListWindowController::~PlaybackListWindowController() { shutdown(); }

void PlaybackListWindowController::show(
    uint64 server_connection_handler_id) noexcept {
#if defined(_WIN32)
  if (runtime_ != nullptr) {
    runtime_->show(server_connection_handler_id);
  }
#else
  (void)server_connection_handler_id;
#endif
}

void PlaybackListWindowController::shutdown() noexcept {
#if defined(_WIN32)
  if (runtime_ != nullptr) {
    runtime_->shutdown();
  }
#endif
}

} // namespace teamspeak_rnoise
