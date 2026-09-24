#pragma once

#include <cstddef>
#include <optional>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "teamspeak/public_definitions.h"

namespace teamspeak_rnoise {

enum class PlaybackListMode {
  Blacklist,
  Whitelist,
};

struct PlaybackRoutingSnapshot {
  PlaybackListMode mode = PlaybackListMode::Blacklist;
  std::unordered_set<std::string> blacklist_uids;
  std::unordered_set<std::string> whitelist_uids;
};

struct PlaybackToggleResult {
  PlaybackListMode mode = PlaybackListMode::Blacklist;
  bool listed = false;
  bool changed = false;
};

struct CachedPlaybackClient {
  uint64 server_connection_handler_id = 0;
  anyID client_id = 0;
};

// Thread-safe playback policy and client UID cache. Unknown clients retain the
// original fail-safe rules: bypass in blacklist mode, denoise in whitelist
// mode.
class PlaybackRouter {
public:
  PlaybackListMode mode() const noexcept;
  bool set_mode(PlaybackListMode mode) noexcept;
  void replace_routing(PlaybackRoutingSnapshot routing) noexcept;

  bool add_uid(PlaybackListMode mode, const std::string &uid);
  bool remove_uid(PlaybackListMode mode, std::string_view uid);
  bool clear(PlaybackListMode mode) noexcept;
  bool add_to_active(const std::string &uid);
  bool remove_from_active(std::string_view uid);
  bool clear_active() noexcept;
  PlaybackToggleResult toggle_active(const std::string &uid);

  bool contains(PlaybackListMode mode, std::string_view uid) const;
  bool contains_any(std::string_view uid) const;
  bool should_denoise(const std::string &uid) const;
  bool should_denoise_unknown() const noexcept;

  bool remember_client(uint64 server_connection_handler_id, anyID client_id,
                       const std::string &uid) noexcept;
  std::optional<bool> should_denoise_cached(uint64 server_connection_handler_id,
                                            anyID client_id) const;
  void forget_client(uint64 server_connection_handler_id,
                     anyID client_id) noexcept;
  void forget_server(uint64 server_connection_handler_id) noexcept;
  void clear_cache() noexcept;
  std::vector<CachedPlaybackClient>
  cached_clients_for_uid(std::string_view uid) const;

  PlaybackRoutingSnapshot snapshot() const;

private:
  struct ClientKey {
    uint64 server_connection_handler_id = 0;
    anyID client_id = 0;

    bool operator==(const ClientKey &other) const noexcept {
      return server_connection_handler_id ==
                 other.server_connection_handler_id &&
             client_id == other.client_id;
    }
  };

  struct ClientKeyHash {
    std::size_t operator()(const ClientKey &key) const noexcept;
  };

  using UidSet = std::unordered_set<std::string>;

  UidSet &list_for_mode(PlaybackListMode mode) noexcept;
  const UidSet &list_for_mode(PlaybackListMode mode) const noexcept;
  bool should_denoise_locked(const std::string &uid) const;
  bool should_denoise_unknown_locked() const noexcept;

  mutable std::shared_mutex mutex_;
  PlaybackListMode mode_ = PlaybackListMode::Blacklist;
  UidSet blacklist_uids_;
  UidSet whitelist_uids_;
  std::unordered_map<ClientKey, std::string, ClientKeyHash> client_uids_;
};

} // namespace teamspeak_rnoise
