#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

#include "audio_processor.h"
#include "command_parser.h"
#include "config_store.h"
#include "playback_list_window.h"
#include "playback_router.h"
#include "plugin_definitions.h"
#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "ts3_functions.h"

#if defined(WIN32) || defined(__WIN32__) || defined(_WIN32)
#define PLUGINS_EXPORTDLL __declspec(dllexport)
#else
#define PLUGINS_EXPORTDLL __attribute__((visibility("default")))
#endif

#ifndef TEAMSRN_VERSION
#define TEAMSRN_VERSION "0.10.0"
#endif

namespace {

constexpr int kPluginApiVersion = 26;
constexpr int kMenuToggleAll = 1;
constexpr int kMenuToggleCapture = 2;
constexpr int kMenuTogglePlayback = 3;
constexpr int kMenuToggleClientPlaybackList = 4;
constexpr int kMenuOpenPlaybackLists = 5;

TS3Functions g_ts3_functions{};
char *g_plugin_id = nullptr;
teamspeak_rnoise::AudioProcessor g_audio_processor;
teamspeak_rnoise::PlaybackRouter g_playback_router;
teamspeak_rnoise::ConfigStore g_config_store;

using teamspeak_rnoise::PlaybackListMode;

void persist_plugin_config() noexcept;

teamspeak_rnoise::PlaybackListWindowController
    g_playback_list_window({&g_ts3_functions, &g_playback_router,
                            &g_audio_processor, persist_plugin_config});

void copy_string(char *destination, std::size_t size,
                 const char *source) noexcept {
  if (destination == nullptr || size == 0 || source == nullptr) {
    return;
  }
#if defined(_WIN32)
  strcpy_s(destination, size, source);
#else
  std::strncpy(destination, source, size - 1U);
  destination[size - 1U] = '\0';
#endif
}

char *duplicate_string(const char *source) noexcept {
  if (source == nullptr) {
    return nullptr;
  }
  const std::size_t size = std::strlen(source) + 1U;
  auto *result = static_cast<char *>(std::malloc(size));
  if (result != nullptr) {
    copy_string(result, size, source);
  }
  return result;
}

void log_message(const char *message, LogLevel level = LogLevel_INFO,
                 uint64 server_id = 0) noexcept {
  if (g_ts3_functions.logMessage != nullptr) {
    (void)g_ts3_functions.logMessage(message, level, "TS3 EasyDeNoise",
                                     server_id);
  }
}

void print_to_current_tab(const char *message) noexcept {
  if (g_ts3_functions.printMessageToCurrentTab != nullptr) {
    g_ts3_functions.printMessageToCurrentTab(message);
  }
}

void print_current_settings() noexcept {
  const auto settings = g_audio_processor.settings();
  char message[320]{};
  std::snprintf(
      message, sizeof(message),
      "[TS3 EasyDeNoise] all=%s, capture=%s, playback=%s, "
      "strength=%s",
      settings.enabled ? "on" : "off", settings.capture_enabled ? "on" : "off",
      settings.playback_enabled ? "on" : "off",
      teamspeak_rnoise::suppression_mode_name(settings.suppression_mode));
  print_to_current_tab(message);
}

void print_denoise_list_status() noexcept {
  try {
    const auto routing = g_playback_router.snapshot();
    char message[256]{};
    std::snprintf(
        message, sizeof(message),
        "[TS3 EasyDeNoise] playback mode=%s, blacklist=%zu, whitelist=%zu",
        routing.mode == PlaybackListMode::Blacklist ? "blacklist" : "whitelist",
        routing.blacklist_uids.size(), routing.whitelist_uids.size());
    print_to_current_tab(message);
  } catch (...) {
    print_to_current_tab(
        "[TS3 EasyDeNoise] could not read playback list status");
  }
}

PluginMenuItem *create_menu_item(PluginMenuType type, int id,
                                 const char *text) noexcept {
  auto *item =
      static_cast<PluginMenuItem *>(std::malloc(sizeof(PluginMenuItem)));
  if (item != nullptr) {
    item->type = type;
    item->id = id;
    copy_string(item->text, PLUGIN_MENU_BUFSZ, text);
    item->icon[0] = '\0';
  }
  return item;
}

bool get_client_string(uint64 server_id, anyID client_id, std::size_t flag,
                       std::string *result) noexcept {
  if (result == nullptr ||
      g_ts3_functions.getClientVariableAsString == nullptr) {
    return false;
  }
  char *value = nullptr;
  const unsigned int error = g_ts3_functions.getClientVariableAsString(
      server_id, client_id, flag, &value);
  if (error != ERROR_ok || value == nullptr) {
    if (value != nullptr && g_ts3_functions.freeMemory != nullptr) {
      (void)g_ts3_functions.freeMemory(value);
    }
    return false;
  }
  bool assigned = false;
  try {
    *result = value;
    assigned = !result->empty();
  } catch (...) {
    result->clear();
  }
  if (g_ts3_functions.freeMemory != nullptr) {
    (void)g_ts3_functions.freeMemory(value);
  }
  return assigned;
}

bool get_client_uid(uint64 server_id, anyID client_id,
                    std::string *uid) noexcept {
  return get_client_string(server_id, client_id, CLIENT_UNIQUE_IDENTIFIER, uid);
}

bool get_client_nickname(uint64 server_id, anyID client_id,
                         std::string *nickname) noexcept {
  return get_client_string(server_id, client_id, CLIENT_NICKNAME, nickname);
}

void remember_and_prepare_client(uint64 server_id, anyID client_id,
                                 const std::string &uid) noexcept {
  if (g_playback_router.remember_client(server_id, client_id, uid)) {
    (void)g_audio_processor.prepare_playback(server_id, client_id);
  }
}

void prewarm_visible_clients(uint64 server_id) noexcept {
  if (server_id == 0 || g_ts3_functions.getClientList == nullptr ||
      g_ts3_functions.freeMemory == nullptr) {
    return;
  }
  try {
    anyID *clients = nullptr;
    if (g_ts3_functions.getClientList(server_id, &clients) != ERROR_ok ||
        clients == nullptr) {
      return;
    }
    for (anyID *current = clients; *current != 0; ++current) {
      std::string uid;
      if (get_client_uid(server_id, *current, &uid)) {
        remember_and_prepare_client(server_id, *current, uid);
      }
    }
    (void)g_ts3_functions.freeMemory(clients);
  } catch (...) {
    // Lazy creation in the audio callback remains the safe fallback.
  }
}

void reset_uid_streams(std::string_view uid) noexcept {
  try {
    for (const auto &client : g_playback_router.cached_clients_for_uid(uid)) {
      g_audio_processor.reset_client(client.server_connection_handler_id,
                                     client.client_id);
    }
  } catch (...) {
    g_audio_processor.reset_playback();
  }
}

void persist_plugin_config() noexcept {
  if (!g_config_store.configured()) {
    return;
  }
  try {
    if (!g_config_store.save(
            {g_audio_processor.settings(), g_playback_router.snapshot()})) {
      log_message("Could not save configuration", LogLevel_WARNING);
    }
  } catch (...) {
    log_message("Could not prepare configuration for saving", LogLevel_WARNING);
  }
}

void configure_and_load_plugin_config() noexcept {
  if (g_ts3_functions.getConfigPath == nullptr) {
    return;
  }
  try {
    char directory[1024]{};
    g_ts3_functions.getConfigPath(directory, sizeof(directory));
    g_config_store.set_path(
        teamspeak_rnoise::join_config_path(directory, "teamspeak_rnoise.ini"));
    teamspeak_rnoise::PluginConfig config;
    if (g_config_store.load(&config)) {
      g_audio_processor.set_enabled(config.settings.enabled);
      g_audio_processor.set_capture_enabled(config.settings.capture_enabled);
      g_audio_processor.set_playback_enabled(config.settings.playback_enabled);
      g_audio_processor.set_suppression_mode(config.settings.suppression_mode);
      g_playback_router.replace_routing(std::move(config.routing));
    }
  } catch (...) {
    log_message("Could not load configuration; defaults remain active",
                LogLevel_WARNING);
  }
}

bool should_denoise_playback(uint64 server_id, anyID client_id) {
  const auto cached =
      g_playback_router.should_denoise_cached(server_id, client_id);
  if (cached.has_value()) {
    return *cached;
  }
  std::string uid;
  if (get_client_uid(server_id, client_id, &uid)) {
    (void)g_playback_router.remember_client(server_id, client_id, uid);
    return g_playback_router.should_denoise(uid);
  }
  return g_playback_router.should_denoise_unknown();
}

bool resolve_uid_from_name_or_uid(uint64 server_id, std::string_view value,
                                  std::string *uid) {
  if (value.empty() || uid == nullptr) {
    return false;
  }
  const std::string input(value);
  if (g_playback_router.contains_any(input) ||
      g_ts3_functions.getClientList == nullptr ||
      g_ts3_functions.freeMemory == nullptr) {
    *uid = input;
    return true;
  }

  anyID *clients = nullptr;
  if (g_ts3_functions.getClientList(server_id, &clients) != ERROR_ok ||
      clients == nullptr) {
    *uid = input;
    return true;
  }
  bool found = false;
  for (anyID *current = clients; *current != 0; ++current) {
    std::string candidate_uid;
    std::string candidate_name;
    (void)get_client_uid(server_id, *current, &candidate_uid);
    (void)get_client_nickname(server_id, *current, &candidate_name);
    if (!candidate_uid.empty()) {
      remember_and_prepare_client(server_id, *current, candidate_uid);
    }
    if (candidate_uid == input || candidate_name == input) {
      *uid = candidate_uid.empty() ? input : candidate_uid;
      found = true;
      break;
    }
  }
  (void)g_ts3_functions.freeMemory(clients);
  if (!found) {
    *uid = input;
  }
  return true;
}

int handle_list_command(uint64 server_id, PlaybackListMode mode,
                        std::string_view operation, std::string_view argument) {
  if (operation.empty() || operation == "status" || operation == "list") {
    print_denoise_list_status();
    return 0;
  }
  if (operation == "clear") {
    if (g_playback_router.clear(mode)) {
      g_audio_processor.reset_playback();
      persist_plugin_config();
    }
    print_denoise_list_status();
    return 0;
  }
  if (argument.empty()) {
    return 1;
  }

  std::string uid;
  if (!resolve_uid_from_name_or_uid(server_id, argument, &uid)) {
    return 1;
  }
  bool changed = false;
  if (operation == "add") {
    changed = g_playback_router.add_uid(mode, uid);
  } else if (operation == "remove" || operation == "del") {
    changed = g_playback_router.remove_uid(mode, uid);
  } else {
    return 1;
  }
  if (changed) {
    reset_uid_streams(uid);
    persist_plugin_config();
  }
  print_denoise_list_status();
  return 0;
}

int handle_command(uint64 server_id, const char *command) {
  if (command == nullptr) {
    print_current_settings();
    return 0;
  }
  const auto parsed = teamspeak_rnoise::parse_command(command);
  const std::string_view action = parsed.action;
  const std::string_view value = parsed.value;
  if (action.empty() || action == "status") {
    print_current_settings();
    return 0;
  }
  if (action == "toggle") {
    g_audio_processor.toggle_enabled();
    persist_plugin_config();
  } else if (action == "capture" || action == "playback" ||
             action == "enable") {
    bool enabled = false;
    if (value.empty() || !teamspeak_rnoise::parse_boolean(value, &enabled)) {
      return 1;
    }
    if (action == "capture") {
      g_audio_processor.set_capture_enabled(enabled);
    } else if (action == "playback") {
      g_audio_processor.set_playback_enabled(enabled);
    } else {
      g_audio_processor.set_enabled(enabled);
    }
    persist_plugin_config();
  } else if (action == "strength") {
    teamspeak_rnoise::SuppressionMode mode;
    if (!teamspeak_rnoise::parse_suppression_mode(value, &mode)) {
      return 1;
    }
    g_audio_processor.set_suppression_mode(mode);
    persist_plugin_config();
  } else if (action == "reset") {
    g_audio_processor.reset_all();
  } else if (action == "mode") {
    PlaybackListMode mode;
    if (value == "blacklist") {
      mode = PlaybackListMode::Blacklist;
    } else if (value == "whitelist") {
      mode = PlaybackListMode::Whitelist;
    } else {
      return 1;
    }
    if (g_playback_router.set_mode(mode)) {
      g_audio_processor.reset_playback();
      persist_plugin_config();
    }
    print_denoise_list_status();
    return 0;
  } else if (action == "blacklist" || action == "whitelist") {
    return handle_list_command(server_id,
                               action == "blacklist"
                                   ? PlaybackListMode::Blacklist
                                   : PlaybackListMode::Whitelist,
                               value, parsed.argument);
  } else {
    return 1;
  }
  print_current_settings();
  return 0;
}

void update_client_visibility(uint64 server_id, anyID client_id,
                              int visibility) noexcept {
  if (visibility == LEAVE_VISIBILITY) {
    g_playback_router.forget_client(server_id, client_id);
    g_audio_processor.reset_client(server_id, client_id);
    return;
  }
  std::string uid;
  if (get_client_uid(server_id, client_id, &uid)) {
    remember_and_prepare_client(server_id, client_id, uid);
  }
}

} // namespace

extern "C" {

PLUGINS_EXPORTDLL const char *ts3plugin_name() { return "TS3 EasyDeNoise"; }

PLUGINS_EXPORTDLL const char *ts3plugin_version() { return TEAMSRN_VERSION; }

PLUGINS_EXPORTDLL int ts3plugin_apiVersion() { return kPluginApiVersion; }

PLUGINS_EXPORTDLL const char *ts3plugin_author() { return "yzzz272 and Codex"; }

PLUGINS_EXPORTDLL const char *ts3plugin_description() {
  return "A simple TeamSpeak 3 denoise plugin with blacklist and whitelist "
         "routing plus natural, standard, and strong suppression modes.";
}

PLUGINS_EXPORTDLL void
ts3plugin_setFunctionPointers(const TS3Functions functions) {
  g_ts3_functions = functions;
}

PLUGINS_EXPORTDLL int ts3plugin_init() {
  try {
    configure_and_load_plugin_config();
    if (g_ts3_functions.getCurrentServerConnectionHandlerID != nullptr) {
      prewarm_visible_clients(
          g_ts3_functions.getCurrentServerConnectionHandlerID());
    }
    log_message("TS3 EasyDeNoise initialized");
    return 0;
  } catch (...) {
    return 1;
  }
}

PLUGINS_EXPORTDLL void ts3plugin_shutdown() {
  g_playback_list_window.shutdown();
  persist_plugin_config();
  g_audio_processor.reset_all();
  g_playback_router.clear_cache();
  std::free(g_plugin_id);
  g_plugin_id = nullptr;
}

PLUGINS_EXPORTDLL int ts3plugin_offersConfigure() {
  return PLUGIN_OFFERS_CONFIGURE_NEW_THREAD;
}

PLUGINS_EXPORTDLL void ts3plugin_configure(void *handle,
                                           void *q_parent_widget) {
  (void)handle;
  (void)q_parent_widget;
  uint64 server_id = 0;
  if (g_ts3_functions.getCurrentServerConnectionHandlerID != nullptr) {
    server_id = g_ts3_functions.getCurrentServerConnectionHandlerID();
  }
  g_playback_list_window.show(server_id);
}

PLUGINS_EXPORTDLL void ts3plugin_registerPluginID(const char *id) {
  std::free(g_plugin_id);
  g_plugin_id = duplicate_string(id);
}

PLUGINS_EXPORTDLL const char *ts3plugin_commandKeyword() { return "rnnoise"; }

PLUGINS_EXPORTDLL int ts3plugin_processCommand(uint64 server_id,
                                               const char *command) {
  try {
    return handle_command(server_id, command);
  } catch (...) {
    print_to_current_tab(
        "[TS3 EasyDeNoise] command failed due to an internal error");
    return 1;
  }
}

PLUGINS_EXPORTDLL void ts3plugin_freeMemory(void *data) { std::free(data); }

PLUGINS_EXPORTDLL int ts3plugin_requestAutoload() { return 1; }

PLUGINS_EXPORTDLL void ts3plugin_initMenus(PluginMenuItem ***menu_items,
                                           char **menu_icon) {
  if (menu_items == nullptr) {
    return;
  }
  constexpr std::size_t count = 6;
  *menu_items = static_cast<PluginMenuItem **>(
      std::malloc(sizeof(PluginMenuItem *) * count));
  if (*menu_items == nullptr) {
    return;
  }
  (*menu_items)[0] = create_menu_item(PLUGIN_MENU_TYPE_GLOBAL, kMenuToggleAll,
                                      "Toggle EasyDeNoise");
  (*menu_items)[1] =
      create_menu_item(PLUGIN_MENU_TYPE_GLOBAL, kMenuToggleCapture,
                       "Toggle Microphone EasyDeNoise");
  (*menu_items)[2] =
      create_menu_item(PLUGIN_MENU_TYPE_GLOBAL, kMenuTogglePlayback,
                       "Toggle Playback EasyDeNoise");
  (*menu_items)[3] =
      create_menu_item(PLUGIN_MENU_TYPE_GLOBAL, kMenuOpenPlaybackLists,
                       "EasyDeNoise Playback Lists");
  (*menu_items)[4] =
      create_menu_item(PLUGIN_MENU_TYPE_CLIENT, kMenuToggleClientPlaybackList,
                       "Toggle EasyDeNoise Playback List");
  (*menu_items)[5] = nullptr;
  if (menu_icon != nullptr) {
    *menu_icon = nullptr;
  }
}

PLUGINS_EXPORTDLL void ts3plugin_onMenuItemEvent(uint64 server_id,
                                                 PluginMenuType type,
                                                 int menu_item_id,
                                                 uint64 selected_item_id) try {
  if (type == PLUGIN_MENU_TYPE_GLOBAL &&
      menu_item_id == kMenuOpenPlaybackLists) {
    if (server_id == 0 &&
        g_ts3_functions.getCurrentServerConnectionHandlerID != nullptr) {
      server_id = g_ts3_functions.getCurrentServerConnectionHandlerID();
    }
    g_playback_list_window.show(server_id);
    return;
  }
  if (type == PLUGIN_MENU_TYPE_CLIENT &&
      menu_item_id == kMenuToggleClientPlaybackList) {
    const anyID client_id = static_cast<anyID>(selected_item_id);
    std::string uid;
    if (!get_client_uid(server_id, client_id, &uid)) {
      print_to_current_tab("[TS3 EasyDeNoise] could not resolve the selected "
                           "client's unique ID");
      return;
    }
    remember_and_prepare_client(server_id, client_id, uid);
    const auto result = g_playback_router.toggle_active(uid);
    if (result.changed) {
      reset_uid_streams(uid);
      persist_plugin_config();
    }
    const bool blacklist_mode = result.mode == PlaybackListMode::Blacklist;
    print_to_current_tab(
        result.listed ? (blacklist_mode ? "[TS3 EasyDeNoise] added selected "
                                          "client to playback blacklist"
                                        : "[TS3 EasyDeNoise] added selected "
                                          "client to playback whitelist")
                      : (blacklist_mode ? "[TS3 EasyDeNoise] removed selected "
                                          "client from playback blacklist"
                                        : "[TS3 EasyDeNoise] removed selected "
                                          "client from playback whitelist"));
    print_denoise_list_status();
    return;
  }
  if (type != PLUGIN_MENU_TYPE_GLOBAL) {
    return;
  }
  switch (menu_item_id) {
  case kMenuToggleAll:
    g_audio_processor.toggle_enabled();
    break;
  case kMenuToggleCapture:
    g_audio_processor.toggle_capture_enabled();
    break;
  case kMenuTogglePlayback:
    g_audio_processor.toggle_playback_enabled();
    break;
  default:
    return;
  }
  persist_plugin_config();
  print_current_settings();
} catch (...) {
  print_to_current_tab(
      "[TS3 EasyDeNoise] menu action failed due to an internal error");
}

PLUGINS_EXPORTDLL void
ts3plugin_onConnectStatusChangeEvent(uint64 server_id, int new_status,
                                     unsigned int error_number) {
  (void)error_number;
  if (new_status == STATUS_DISCONNECTED) {
    g_playback_router.forget_server(server_id);
    g_audio_processor.reset_server(server_id);
  } else if (new_status == STATUS_CONNECTION_ESTABLISHED) {
    prewarm_visible_clients(server_id);
  }
}

PLUGINS_EXPORTDLL void
ts3plugin_onClientMoveEvent(uint64 server_id, anyID client_id,
                            uint64 old_channel_id, uint64 new_channel_id,
                            int visibility, const char *move_message) {
  (void)old_channel_id;
  (void)new_channel_id;
  (void)move_message;
  update_client_visibility(server_id, client_id, visibility);
}

PLUGINS_EXPORTDLL void
ts3plugin_onClientMoveSubscriptionEvent(uint64 server_id, anyID client_id,
                                        uint64 old_channel_id,
                                        uint64 new_channel_id, int visibility) {
  (void)old_channel_id;
  (void)new_channel_id;
  update_client_visibility(server_id, client_id, visibility);
}

PLUGINS_EXPORTDLL void ts3plugin_onClientMoveTimeoutEvent(
    uint64 server_id, anyID client_id, uint64 old_channel_id,
    uint64 new_channel_id, int visibility, const char *timeout_message) {
  (void)old_channel_id;
  (void)new_channel_id;
  (void)timeout_message;
  update_client_visibility(server_id, client_id, visibility);
}

void handle_extended_move(uint64 server_id, anyID client_id,
                          int visibility) noexcept {
  update_client_visibility(server_id, client_id, visibility);
}

PLUGINS_EXPORTDLL void ts3plugin_onClientMoveMovedEvent(
    uint64 server_id, anyID client_id, uint64 old_channel_id,
    uint64 new_channel_id, int visibility, anyID mover_id,
    const char *mover_name, const char *mover_uid, const char *move_message) {
  (void)old_channel_id;
  (void)new_channel_id;
  (void)mover_id;
  (void)mover_name;
  (void)mover_uid;
  (void)move_message;
  handle_extended_move(server_id, client_id, visibility);
}

PLUGINS_EXPORTDLL void ts3plugin_onClientKickFromChannelEvent(
    uint64 server_id, anyID client_id, uint64 old_channel_id,
    uint64 new_channel_id, int visibility, anyID kicker_id,
    const char *kicker_name, const char *kicker_uid, const char *kick_message) {
  (void)old_channel_id;
  (void)new_channel_id;
  (void)kicker_id;
  (void)kicker_name;
  (void)kicker_uid;
  (void)kick_message;
  handle_extended_move(server_id, client_id, visibility);
}

PLUGINS_EXPORTDLL void ts3plugin_onClientKickFromServerEvent(
    uint64 server_id, anyID client_id, uint64 old_channel_id,
    uint64 new_channel_id, int visibility, anyID kicker_id,
    const char *kicker_name, const char *kicker_uid, const char *kick_message) {
  (void)old_channel_id;
  (void)new_channel_id;
  (void)kicker_id;
  (void)kicker_name;
  (void)kicker_uid;
  (void)kick_message;
  handle_extended_move(server_id, client_id, visibility);
}

PLUGINS_EXPORTDLL void ts3plugin_onEditCapturedVoiceDataEvent(uint64 server_id,
                                                              short *samples,
                                                              int sample_count,
                                                              int channels,
                                                              int *edited) {
  if (g_audio_processor.process_capture(samples, sample_count, channels) &&
      edited != nullptr) {
    *edited |= 1;
  }
  (void)server_id;
}

PLUGINS_EXPORTDLL void ts3plugin_onEditPlaybackVoiceDataEvent(uint64 server_id,
                                                              anyID client_id,
                                                              short *samples,
                                                              int sample_count,
                                                              int channels) {
  try {
    if (should_denoise_playback(server_id, client_id)) {
      (void)g_audio_processor.process_playback(server_id, client_id, samples,
                                               sample_count, channels);
    }
  } catch (...) {
    // Keep the original buffer as a safe bypass on failure.
  }
}

} // extern "C"
