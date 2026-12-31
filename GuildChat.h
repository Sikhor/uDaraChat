#pragma once
#include <string>

namespace dara {
// Stable database IDs, UUIDs, or slugs; never display names or topic paths.
inline bool IsValidGuildId(const std::string& id) {
    return id.size() <= 128 &&
        id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string::npos;
}
inline bool IsProtectedTopic(const std::string& topic) {
    return topic.rfind("raid_", 0) == 0 || topic.rfind("guild_", 0) == 0 || topic.rfind("group_", 0) == 0 ||
        topic.rfind("tell_", 0) == 0 || topic.rfind("zone_", 0) == 0;
}
inline std::string GuildTopic(const std::string& guildId) {
    return guildId.empty() || !IsValidGuildId(guildId) ? "" : "guild_" + guildId;
}
}
