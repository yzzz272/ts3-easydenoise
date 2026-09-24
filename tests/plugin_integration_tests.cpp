#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "plugin_definitions.h"
#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "ts3_functions.h"

#define CHECK(expression)                                                      \
  do {                                                                         \
    if (!(expression)) {                                                       \
      std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__, __LINE__,  \
                   #expression);                                               \
      std::abort();                                                            \
    }                                                                          \
  } while (false)

namespace {

constexpr uint64 kServerId = 42;
constexpr anyID kOwnClientId = 1;
constexpr anyID kRemoteClientId = 2;
std::atomic<int> g_remote_uid_queries{0};
std::vector<std::string> g_messages;

char *allocate_string(const char *value) {
  const std::size_t size = std::strlen(value) + 1U;
  auto *result = static_cast<char *>(std::malloc(size));
  CHECK(result != nullptr);
  std::memcpy(result, value, size);
  return result;
}

unsigned int mock_free_memory(void *pointer) {
  std::free(pointer);
  return ERROR_ok;
}

unsigned int mock_get_client_list(uint64 server_id, anyID **result) {
  CHECK(server_id == kServerId);
  CHECK(result != nullptr);
  auto *clients = static_cast<anyID *>(std::malloc(sizeof(anyID) * 3U));
  CHECK(clients != nullptr);
  clients[0] = kOwnClientId;
  clients[1] = kRemoteClientId;
  clients[2] = 0;
  *result = clients;
  return ERROR_ok;
}

unsigned int mock_get_client_id(uint64 server_id, anyID *result) {
  CHECK(server_id == kServerId);
  CHECK(result != nullptr);
  *result = kOwnClientId;
  return ERROR_ok;
}

unsigned int mock_get_client_string(uint64 server_id, anyID client_id,
                                    size_t flag, char **result) {
  CHECK(server_id == kServerId);
  CHECK(result != nullptr);
  if (client_id != kOwnClientId && client_id != kRemoteClientId) {
    *result = nullptr;
    return ERROR_client_invalid_id;
  }
  if (flag == CLIENT_UNIQUE_IDENTIFIER) {
    if (client_id == kRemoteClientId) {
      g_remote_uid_queries.fetch_add(1, std::memory_order_relaxed);
      *result = allocate_string("alice-uid");
    } else {
      *result = allocate_string("own-uid");
    }
    return ERROR_ok;
  }
  if (flag == CLIENT_NICKNAME) {
    *result = allocate_string(client_id == kRemoteClientId ? "Alice The Second"
                                                           : "Self");
    return ERROR_ok;
  }
  *result = nullptr;
  return ERROR_not_implemented;
}

uint64 mock_current_server() { return kServerId; }

void mock_get_config_path(char *path, size_t maximum_length) {
  CHECK(path != nullptr);
  CHECK(maximum_length >= 2U);
  path[0] = '.';
  path[1] = '\0';
}

void mock_print_message(const char *message) {
  g_messages.emplace_back(message != nullptr ? message : "");
}

unsigned int mock_log_message(const char *, LogLevel, const char *, uint64) {
  return ERROR_ok;
}

TS3Functions mock_functions() {
  TS3Functions functions{};
  functions.freeMemory = mock_free_memory;
  functions.logMessage = mock_log_message;
  functions.getClientID = mock_get_client_id;
  functions.getClientVariableAsString = mock_get_client_string;
  functions.getClientList = mock_get_client_list;
  functions.getConfigPath = mock_get_config_path;
  functions.getCurrentServerConnectionHandlerID = mock_current_server;
  functions.printMessageToCurrentTab = mock_print_message;
  return functions;
}

template <typename Function>
Function load_function(HMODULE module, const char *name) {
  const auto function =
      reinterpret_cast<Function>(GetProcAddress(module, name));
  CHECK(function != nullptr);
  return function;
}

struct PluginApi {
  using SetFunctions = void (*)(TS3Functions);
  using Init = int (*)();
  using Shutdown = void (*)();
  using Version = const char *(*)();
  using ProcessCommand = int (*)(uint64, const char *);
  using Capture = void (*)(uint64, short *, int, int, int *);
  using Playback = void (*)(uint64, anyID, short *, int, int);
  using ConnectStatus = void (*)(uint64, int, unsigned int);
  using ClientMove = void (*)(uint64, anyID, uint64, uint64, int, const char *);
  using InitMenus = void (*)(PluginMenuItem ***, char **);
  using MenuEvent = void (*)(uint64, PluginMenuType, int, uint64);
  using FreeMemory = void (*)(void *);

  explicit PluginApi(HMODULE module)
      : set_functions(load_function<SetFunctions>(
            module, "ts3plugin_setFunctionPointers")),
        init(load_function<Init>(module, "ts3plugin_init")),
        shutdown(load_function<Shutdown>(module, "ts3plugin_shutdown")),
        version(load_function<Version>(module, "ts3plugin_version")),
        process_command(
            load_function<ProcessCommand>(module, "ts3plugin_processCommand")),
        capture(load_function<Capture>(
            module, "ts3plugin_onEditCapturedVoiceDataEvent")),
        playback(load_function<Playback>(
            module, "ts3plugin_onEditPlaybackVoiceDataEvent")),
        connect_status(load_function<ConnectStatus>(
            module, "ts3plugin_onConnectStatusChangeEvent")),
        client_move(
            load_function<ClientMove>(module, "ts3plugin_onClientMoveEvent")),
        init_menus(load_function<InitMenus>(module, "ts3plugin_initMenus")),
        menu_event(
            load_function<MenuEvent>(module, "ts3plugin_onMenuItemEvent")),
        free_memory(load_function<FreeMemory>(module, "ts3plugin_freeMemory")) {
  }

  SetFunctions set_functions;
  Init init;
  Shutdown shutdown;
  Version version;
  ProcessCommand process_command;
  Capture capture;
  Playback playback;
  ConnectStatus connect_status;
  ClientMove client_move;
  InitMenus init_menus;
  MenuEvent menu_event;
  FreeMemory free_memory;
};

void check_initial_callbacks_and_cache(const PluginApi &plugin) {
  CHECK(std::strcmp(plugin.version(), "0.11.0") == 0);

  std::vector<short> capture_samples(480U, 1200);
  int edited = 4;
  plugin.capture(kServerId, capture_samples.data(), 480, 1, &edited);
  CHECK(edited == 5);
  for (const short sample : capture_samples) {
    CHECK(sample == 0);
  }

  CHECK(plugin.process_command(kServerId, "blacklist add Alice The Second") ==
        0);
  const int queries_before_playback =
      g_remote_uid_queries.load(std::memory_order_relaxed);
  std::vector<short> playback_samples(480U, 900);
  plugin.playback(kServerId, kRemoteClientId, playback_samples.data(), 480, 1);
  for (const short sample : playback_samples) {
    CHECK(sample == 0);
  }
  CHECK(g_remote_uid_queries.load(std::memory_order_relaxed) ==
        queries_before_playback);

  plugin.client_move(kServerId, kRemoteClientId, 1, 0, LEAVE_VISIBILITY, "");
  playback_samples.assign(480U, 700);
  plugin.playback(kServerId, kRemoteClientId, playback_samples.data(), 480, 1);
  CHECK(g_remote_uid_queries.load(std::memory_order_relaxed) ==
        queries_before_playback + 1);

  plugin.connect_status(kServerId, STATUS_DISCONNECTED, ERROR_ok);
  plugin.connect_status(kServerId, STATUS_CONNECTION_ESTABLISHED, ERROR_ok);
  const int queries_after_reconnect =
      g_remote_uid_queries.load(std::memory_order_relaxed);
  playback_samples.assign(480U, 600);
  plugin.playback(kServerId, kRemoteClientId, playback_samples.data(), 480, 1);
  CHECK(g_remote_uid_queries.load(std::memory_order_relaxed) ==
        queries_after_reconnect);
}

void check_menus(const PluginApi &plugin) {
  PluginMenuItem **items = nullptr;
  char *icon = reinterpret_cast<char *>(1);
  plugin.init_menus(&items, &icon);
  CHECK(items != nullptr);
  CHECK(icon == nullptr);
  CHECK(items[0] != nullptr);
  CHECK(items[0]->type == PLUGIN_MENU_TYPE_GLOBAL);
  CHECK(items[0]->id == 5);
  CHECK(std::strcmp(items[0]->text, "EasyDeNoise Settings") == 0);
  CHECK(items[1] != nullptr);
  CHECK(items[1]->type == PLUGIN_MENU_TYPE_CLIENT);
  CHECK(items[1]->id == 4);
  CHECK(std::strcmp(items[1]->text, "Toggle EasyDeNoise Playback List") == 0);
  plugin.free_memory(items[0]);
  plugin.free_memory(items[1]);
  CHECK(items[2] == nullptr);
  plugin.free_memory(items);

  // Channel controls remain independently configurable and persisted.
  CHECK(plugin.process_command(kServerId, "capture off") == 0);
  std::vector<short> samples(480U, 333);
  int edited = 0;
  plugin.capture(kServerId, samples.data(), 480, 1, &edited);
  CHECK(edited == 0);
  for (const short sample : samples) {
    CHECK(sample == 333);
  }

  CHECK(plugin.process_command(kServerId, "strength strong") == 0);
  CHECK(plugin.process_command(kServerId, "strength extreme") == 1);
}

void check_persisted_reload(const char *plugin_path) {
  HMODULE module = LoadLibraryA(plugin_path);
  CHECK(module != nullptr);
  PluginApi plugin(module);
  plugin.set_functions(mock_functions());
  CHECK(plugin.init() == 0);

  std::vector<short> capture_samples(480U, 222);
  int edited = 0;
  plugin.capture(kServerId, capture_samples.data(), 480, 1, &edited);
  CHECK(edited == 0);
  CHECK(capture_samples.front() == 222);

  std::vector<short> playback_samples(480U, 555);
  plugin.playback(kServerId, kRemoteClientId, playback_samples.data(), 480, 1);
  CHECK(playback_samples.front() == 0);
  const std::size_t previous_message_count = g_messages.size();
  CHECK(plugin.process_command(kServerId, "status") == 0);
  CHECK(g_messages.size() == previous_message_count + 1U);
  CHECK(g_messages.back().find("strength=strong") != std::string::npos);
  plugin.shutdown();
  CHECK(FreeLibrary(module));
}

} // namespace

int main(int argc, char **argv) {
  CHECK(argc == 2);
  const char *config_path = "teamspeak_rnoise.ini";
  std::remove(config_path);
  std::remove("teamspeak_rnoise.ini.tmp");

  HMODULE module = LoadLibraryA(argv[1]);
  CHECK(module != nullptr);
  PluginApi plugin(module);
  plugin.set_functions(mock_functions());
  CHECK(plugin.init() == 0);
  CHECK(g_remote_uid_queries.load(std::memory_order_relaxed) > 0);

  check_initial_callbacks_and_cache(plugin);
  check_menus(plugin);
  plugin.shutdown();
  CHECK(FreeLibrary(module));

  check_persisted_reload(argv[1]);
  CHECK(std::remove(config_path) == 0);
  return 0;
}
