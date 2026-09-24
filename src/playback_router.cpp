#include "playback_router.h"

#include <functional>
#include <mutex>

namespace teamspeak_rnoise {

std::size_t
PlaybackRouter::ClientKeyHash::operator()(const ClientKey &key) const noexcept {
  const auto server_hash =
      std::hash<uint64>{}(key.server_connection_handler_id);
  const auto client_hash =
      std::hash<unsigned int>{}(static_cast<unsigned int>(key.client_id));
  return server_hash ^ (client_hash + 0x9e3779b9U + (server_hash << 6U) +
                        (server_hash >> 2U));
}

PlaybackRouter::UidSet &
PlaybackRouter::list_for_mode(PlaybackListMode mode) noexcept {
  return mode == PlaybackListMode::Blacklist ? blacklist_uids_
                                             : whitelist_uids_;
}

const PlaybackRouter::UidSet &
PlaybackRouter::list_for_mode(PlaybackListMode mode) const noexcept {
  return mode == PlaybackListMode::Blacklist ? blacklist_uids_
                                             : whitelist_uids_;
}

PlaybackListMode PlaybackRouter::mode() const noexcept {
  std::shared_lock<std::shared_mutex> lock(mutex_);
  return mode_;
}

bool PlaybackRouter::set_mode(PlaybackListMode mode) noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  if (mode_ == mode) {
    return false;
  }
  mode_ = mode;
  return true;
}

void PlaybackRouter::replace_routing(PlaybackRoutingSnapshot routing) noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  mode_ = routing.mode;
  blacklist_uids_.swap(routing.blacklist_uids);
  whitelist_uids_.swap(routing.whitelist_uids);
}

bool PlaybackRouter::add_uid(PlaybackListMode mode, const std::string &uid) {
  if (uid.empty()) {
    return false;
  }
  std::unique_lock<std::shared_mutex> lock(mutex_);
  return list_for_mode(mode).insert(uid).second;
}

bool PlaybackRouter::remove_uid(PlaybackListMode mode, std::string_view uid) {
  if (uid.empty()) {
    return false;
  }
  std::unique_lock<std::shared_mutex> lock(mutex_);
  auto &values = list_for_mode(mode);
  const auto found = values.find(std::string(uid));
  if (found == values.end()) {
    return false;
  }
  values.erase(found);
  return true;
}

bool PlaybackRouter::clear(PlaybackListMode mode) noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  auto &values = list_for_mode(mode);
  if (values.empty()) {
    return false;
  }
  values.clear();
  return true;
}

bool PlaybackRouter::add_to_active(const std::string &uid) {
  if (uid.empty()) {
    return false;
  }
  std::unique_lock<std::shared_mutex> lock(mutex_);
  return list_for_mode(mode_).insert(uid).second;
}

bool PlaybackRouter::remove_from_active(std::string_view uid) {
  if (uid.empty()) {
    return false;
  }
  std::unique_lock<std::shared_mutex> lock(mutex_);
  auto &values = list_for_mode(mode_);
  const auto found = values.find(std::string(uid));
  if (found == values.end()) {
    return false;
  }
  values.erase(found);
  return true;
}

bool PlaybackRouter::clear_active() noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  auto &values = list_for_mode(mode_);
  if (values.empty()) {
    return false;
  }
  values.clear();
  return true;
}

PlaybackToggleResult PlaybackRouter::toggle_active(const std::string &uid) {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  PlaybackToggleResult result{mode_, false, false};
  if (uid.empty()) {
    return result;
  }

  auto &values = list_for_mode(mode_);
  const auto found = values.find(uid);
  if (found == values.end()) {
    values.insert(uid);
    result.listed = true;
  } else {
    values.erase(found);
    result.listed = false;
  }
  result.changed = true;
  return result;
}

bool PlaybackRouter::contains(PlaybackListMode mode,
                              std::string_view uid) const {
  if (uid.empty()) {
    return false;
  }
  std::shared_lock<std::shared_mutex> lock(mutex_);
  const auto &values = list_for_mode(mode);
  return values.find(std::string(uid)) != values.end();
}

bool PlaybackRouter::contains_any(std::string_view uid) const {
  if (uid.empty()) {
    return false;
  }
  const std::string value(uid);
  std::shared_lock<std::shared_mutex> lock(mutex_);
  return blacklist_uids_.find(value) != blacklist_uids_.end() ||
         whitelist_uids_.find(value) != whitelist_uids_.end();
}

bool PlaybackRouter::should_denoise_locked(const std::string &uid) const {
  if (mode_ == PlaybackListMode::Blacklist) {
    return blacklist_uids_.find(uid) != blacklist_uids_.end();
  }
  return whitelist_uids_.find(uid) == whitelist_uids_.end();
}

bool PlaybackRouter::should_denoise_unknown_locked() const noexcept {
  return mode_ == PlaybackListMode::Whitelist;
}

bool PlaybackRouter::should_denoise(const std::string &uid) const {
  std::shared_lock<std::shared_mutex> lock(mutex_);
  return should_denoise_locked(uid);
}

bool PlaybackRouter::should_denoise_unknown() const noexcept {
  std::shared_lock<std::shared_mutex> lock(mutex_);
  return should_denoise_unknown_locked();
}

bool PlaybackRouter::remember_client(uint64 server_connection_handler_id,
                                     anyID client_id,
                                     const std::string &uid) noexcept {
  if (uid.empty()) {
    return false;
  }
  try {
    std::unique_lock<std::shared_mutex> lock(mutex_);
    client_uids_[ClientKey{server_connection_handler_id, client_id}] = uid;
    return true;
  } catch (...) {
    return false;
  }
}

std::optional<bool>
PlaybackRouter::should_denoise_cached(uint64 server_connection_handler_id,
                                      anyID client_id) const {
  std::shared_lock<std::shared_mutex> lock(mutex_);
  const auto found =
      client_uids_.find(ClientKey{server_connection_handler_id, client_id});
  if (found == client_uids_.end()) {
    return std::nullopt;
  }
  return should_denoise_locked(found->second);
}

void PlaybackRouter::forget_client(uint64 server_connection_handler_id,
                                   anyID client_id) noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  client_uids_.erase(ClientKey{server_connection_handler_id, client_id});
}

void PlaybackRouter::forget_server(
    uint64 server_connection_handler_id) noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  for (auto it = client_uids_.begin(); it != client_uids_.end();) {
    if (it->first.server_connection_handler_id ==
        server_connection_handler_id) {
      it = client_uids_.erase(it);
    } else {
      ++it;
    }
  }
}

void PlaybackRouter::clear_cache() noexcept {
  std::unique_lock<std::shared_mutex> lock(mutex_);
  client_uids_.clear();
}

std::vector<CachedPlaybackClient>
PlaybackRouter::cached_clients_for_uid(std::string_view uid) const {
  std::vector<CachedPlaybackClient> clients;
  if (uid.empty()) {
    return clients;
  }

  std::shared_lock<std::shared_mutex> lock(mutex_);
  for (const auto &entry : client_uids_) {
    if (entry.second == uid) {
      clients.push_back(CachedPlaybackClient{
          entry.first.server_connection_handler_id, entry.first.client_id});
    }
  }
  return clients;
}

PlaybackRoutingSnapshot PlaybackRouter::snapshot() const {
  std::shared_lock<std::shared_mutex> lock(mutex_);
  return PlaybackRoutingSnapshot{mode_, blacklist_uids_, whitelist_uids_};
}

} // namespace teamspeak_rnoise
