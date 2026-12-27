#include "playback_list_window.h"

#if defined(_WIN32)
#include <algorithm>
#include <atomic>
#include <cctype>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "teamspeak/public_errors.h"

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
  for (const int id : {kProcessingLabel, kStrengthLabel, kModeLabel,
                       kAvailableGroup, kActiveGroup}) {
    SendMessageA(GetDlgItem(hwnd, id), WM_SETFONT,
                 reinterpret_cast<WPARAM>(state->label_font), TRUE);
  }
}

void recreate_window_fonts(HWND hwnd, DenoiseListWindowState *state) noexcept {
  if (state == nullptr) {
    return;
  }
  delete_window_fonts(state);
  state->title_font = create_ui_font(state->dpi, 18, FW_SEMIBOLD);
  state->body_font = create_ui_font(state->dpi, 10, FW_NORMAL);
  state->label_font = create_ui_font(state->dpi, 10, FW_SEMIBOLD);
  apply_window_fonts(hwnd, state);
}

void layout_denoise_list_window(HWND hwnd) noexcept {
  RECT client{};
  if (!GetClientRect(hwnd, &client)) {
    return;
  }
  const auto s = [hwnd](int value) { return scale_for_window(hwnd, value); };
  const int margin = s(24);
  const int gap = s(24);
  const int content_width = static_cast<int>(client.right) - margin * 2;
  const int column = (content_width - gap) / 2;
  const int right_x = margin + column + gap;
  const int control_x = margin + s(140);
  const int list_y = s(270);
  const int footer_y = static_cast<int>(client.bottom) - s(52);
  const int actions_y = footer_y - s(65);
  const int list_height = std::max(0, actions_y - s(9) - list_y);
  const int button_height = s(31);
  const auto place = [hwnd](int id, int x, int y, int width, int height) {
    MoveWindow(GetDlgItem(hwnd, id), x, y, std::max(0, width), height, TRUE);
  };

  place(kTitle, margin, s(16), content_width, s(31));
  place(kDescription, margin, s(50), content_width, s(21));
  place(kProcessingLabel, margin, s(88), s(132), s(22));
  place(kCaptureEnabled, control_x, s(81), s(135), s(32));
  place(kPlaybackEnabled, control_x + s(140), s(81), s(131), s(32));
  place(kProcessingHint, control_x + s(276), s(88),
        content_width - s(416), s(36));

  place(kStrengthLabel, margin, s(130), s(132), s(22));
  place(kStrengthNatural, control_x, s(123), s(78), s(32));
  place(kStrengthStandard, control_x + s(83), s(123), s(86), s(32));
  place(kStrengthStrong, control_x + s(174), s(123), s(68), s(32));
  place(kStrengthHint, control_x + s(249), s(127),
        content_width - s(389), s(36));

  place(kModeLabel, margin, s(172), s(132), s(22));
  place(kModeBlacklist, control_x, s(165), s(150), s(32));
  place(kModeWhitelist, control_x + s(158), s(165), s(220), s(32));

  place(kAvailableGroup, margin, s(212), column, s(23));
  place(kActiveGroup, right_x, s(212), column, s(23));
  place(kSearchLabel, margin, s(241), s(54), s(22));
  place(kSearch, margin + s(56), s(237), column - s(56), s(27));
  place(kModeHint, right_x, s(237), column, s(33));
  place(kVisibleClients, margin, list_y, column, list_height);
  place(kActiveList, right_x, list_y, column, list_height);

  place(kAdd, margin, actions_y, s(104), button_height);
  place(kRefresh, margin + s(112), actions_y, s(80), button_height);
  place(kRemove, right_x, actions_y, s(84), button_height);
  place(kClear, right_x + s(92), actions_y, s(86), button_height);
  place(kStatus, margin, actions_y + s(37), column, s(21));
  place(kClose, margin + content_width - s(88), footer_y, s(88), button_height);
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
                        const std::unordered_set<std::string> &active_uids) {
  std::string label =
      client.nickname + "  (ID " + std::to_string(client.client_id) + ")";
  if (is_uid_in_set(active_uids, client.uid)) {
    label += " [in list]";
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
  state.displayed_mode = routing.mode;
  const auto &active_uids =
      blacklist_mode ? routing.blacklist_uids : routing.whitelist_uids;
  std::size_t visible_count = 0;
  for (const auto &client : state.clients) {
    if (!search_text.empty() &&
        client.search_key.find(search_text) == std::string::npos) {
      continue;
    }
    listbox_add_client(clients_list, client, active_uids);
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
  char heading[96]{};
  if (search_text.empty()) {
    std::snprintf(heading, sizeof(heading), "Connected speakers (%zu)",
                  state.clients.size());
  } else {
    std::snprintf(heading, sizeof(heading), "Connected speakers (%zu of %zu)",
                  visible_count, state.clients.size());
  }
  SetWindowTextA(GetDlgItem(hwnd, kAvailableGroup), heading);
  std::snprintf(heading, sizeof(heading), "%s (%zu)",
                blacklist_mode ? "Speakers to denoise" : "Speakers to bypass",
                active_uids.size());
  SetWindowTextA(GetDlgItem(hwnd, kActiveGroup), heading);
  const char *search_hint = "";
  if (visible_count == 0) {
    search_hint = state.clients.empty() ? "No connected speakers."
                                        : "No matches. Try a different search.";
  }
  SetWindowTextA(GetDlgItem(hwnd, kStatus), search_hint);
  const char *rule_hint = "Playback denoising is off.";
  if (playback_active) {
    if (blacklist_mode) {
      rule_hint = active_uids.empty() ? "Add speakers to denoise their audio."
                                      : "Everyone else is left unchanged.";
    } else {
      rule_hint = active_uids.empty() ? "All speakers are denoised."
                                      : "Everyone else is denoised.";
    }
  }
  SetWindowTextA(GetDlgItem(hwnd, kModeHint), rule_hint);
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
          ? "Changes apply immediately."
          : "Paused. Check either option to resume.");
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
  const HWND focus = GetFocus();
  const HWND add = GetDlgItem(hwnd, kAdd);
  const HWND remove = GetDlgItem(hwnd, kRemove);
  const HWND clear = GetDlgItem(hwnd, kClear);
  if (focus == add) {
    SetFocus(clients_list);
  } else if (focus == remove || (focus == clear && active_uids.empty())) {
    SetFocus(active_list);
  }
  EnableWindow(add, FALSE);
  EnableWindow(remove, FALSE);
  EnableWindow(clear, !active_uids.empty());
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
                            ? "With an empty list, no speakers are denoised."
                            : "With an empty list, all speakers are denoised "
                              "when playback denoising is on.";
  if (MessageBoxA(hwnd, message, "Clear playback list?",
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

void create_child_controls(HWND hwnd) {
  const auto create = [hwnd](int id, const char *kind, const char *text,
                             DWORD style, DWORD extended = 0) {
    CreateWindowExA(extended, kind, text, WS_CHILD | WS_VISIBLE | style, 0, 0,
                    0, 0, hwnd,
                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr,
                    nullptr);
  };

  create(kTitle, "STATIC", "Noise reduction", SS_LEFT);
  create(kDescription, "STATIC",
         "Choose what to denoise in your TeamSpeak calls.", SS_LEFT);
  create(kProcessingLabel, "STATIC", "Denoise", SS_LEFT | WS_GROUP);
  create(kCaptureEnabled, "BUTTON", "My &microphone",
         WS_TABSTOP | BS_AUTOCHECKBOX);
  create(kPlaybackEnabled, "BUTTON", "Other s&peakers",
         WS_TABSTOP | BS_AUTOCHECKBOX);
  create(kProcessingHint, "STATIC", "", SS_LEFT);

  create(kStrengthLabel, "STATIC", "Strength", SS_LEFT | WS_GROUP);
  create(kStrengthNatural, "BUTTON", "Natural", BS_AUTORADIOBUTTON);
  create(kStrengthStandard, "BUTTON", "Standard",
         WS_TABSTOP | BS_AUTORADIOBUTTON);
  create(kStrengthStrong, "BUTTON", "Strong", BS_AUTORADIOBUTTON);
  create(kStrengthHint, "STATIC", "", SS_LEFT);

  create(kModeLabel, "STATIC", "Playback applies to", SS_LEFT | WS_GROUP);
  create(kModeBlacklist, "BUTTON", "Listed speakers only",
         WS_TABSTOP | BS_AUTORADIOBUTTON);
  create(kModeWhitelist, "BUTTON", "Everyone except listed speakers",
         BS_AUTORADIOBUTTON);

  create(kSearchLabel, "STATIC", "&Search", SS_LEFT | WS_GROUP);
  CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                  WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, 0, 0, 0,
                  0, hwnd,
                  reinterpret_cast<HMENU>(static_cast<INT_PTR>(kSearch)), nullptr,
                  nullptr);
  constexpr DWORD list_style =
      WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT;
  create(kAvailableGroup, "STATIC", "Connected speakers", SS_LEFT);
  create(kVisibleClients, "LISTBOX", "", list_style, WS_EX_CLIENTEDGE);
  create(kAdd, "BUTTON", "&Add to list", WS_TABSTOP | BS_PUSHBUTTON);
  create(kRefresh, "BUTTON", "Re&fresh", WS_TABSTOP | BS_PUSHBUTTON);
  create(kStatus, "STATIC", "", SS_LEFT);

  create(kModeHint, "STATIC", "", SS_LEFT | WS_GROUP);
  create(kActiveGroup, "STATIC", "Playback list", SS_LEFT);
  create(kActiveList, "LISTBOX", "", list_style, WS_EX_CLIENTEDGE);
  create(kRemove, "BUTTON", "&Remove", WS_TABSTOP | BS_PUSHBUTTON);
  create(kClear, "BUTTON", "C&lear list", WS_TABSTOP | BS_PUSHBUTTON);
  create(kClose, "BUTTON", "Close", WS_TABSTOP | BS_PUSHBUTTON);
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
  case WM_GETMINMAXINFO: {
    auto *minimum = reinterpret_cast<MINMAXINFO *>(l_param);
    minimum->ptMinTrackSize.x = scale_for_window(hwnd, 720);
    minimum->ptMinTrackSize.y = scale_for_window(hwnd, 560);
    return 0;
  }
  case WM_SYSCOLORCHANGE:
    EnumChildWindows(
        hwnd,
        [](HWND child, LPARAM) -> BOOL {
          SendMessageA(child, WM_SYSCOLORCHANGE, 0, 0);
          return TRUE;
        },
        0);
    RedrawWindow(hwnd, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    return 0;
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
  window_class.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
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
      CW_USEDEFAULT, CW_USEDEFAULT, MulDiv(860, static_cast<int>(dpi), 96),
      MulDiv(620, static_cast<int>(dpi), 96), nullptr, nullptr, instance,
      state);
  if (window == nullptr) {
    delete state;
    return nullptr;
  }
  ShowWindow(window, SW_SHOW);
  UpdateWindow(window);
  SetFocus(GetDlgItem(window, kCaptureEnabled));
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
    const HWND current_window = window.load(std::memory_order_acquire);
    if (current_window != nullptr &&
        (message.hwnd == current_window || IsChild(current_window, message.hwnd))) {
      if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
        SendMessageA(current_window, WM_CLOSE, 0, 0);
        continue;
      }
      if (IsDialogMessageA(current_window, &message)) {
        continue;
      }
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
