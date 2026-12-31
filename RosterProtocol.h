#pragma once
#include "GroupContainer.h"
#ifndef PICOJSON_USE_INT64
#define PICOJSON_USE_INT64
#endif
#include <picojson/picojson.h>
#include <algorithm>
#include <optional>

namespace dara {
inline bool RosterString(const std::string& s) {
    if (s.empty() || s.front() == ' ' || s.back() == ' ') return false;
    int length = 0;
    for (char c : s) {
        auto byte = static_cast<unsigned char>(c);
        if (byte < 32 || byte == 127 || c == ':') return false;
        if ((byte & 0xc0) != 0x80 && ++length > 128) return false;
    }
    return true;
}

inline bool ParseObject(const std::string& body, picojson::value& v) try {
    // These schemas have one flat object and at most one array. Count keys
    // before picojson folds duplicates and reject nested objects before recursion.
    size_t fields = 0, objects = 0, arrays = 0;
    bool quoted = false, escaped = false;
    for (char c : body) {
        if (escaped) { escaped = false; continue; }
        if (quoted && c == '\\') { escaped = true; continue; }
        if (c == '"') quoted = !quoted;
        if (quoted) continue;
        if (c == '{' && ++objects > 1) return false;
        if (c == '[' && ++arrays > 1) return false;
        if (c == ':') ++fields;
    }
    std::string error;
    auto end = picojson::parse(v, body.begin(), body.end(), &error);
    return error.empty() && v.is<picojson::object>() && fields == v.get<picojson::object>().size() &&
        std::all_of(end, body.end(), [](char c) { return c==' ' || c=='\n' || c=='\t' || c=='\r'; });
} catch (const std::overflow_error&) {
    return false;
}

inline std::optional<RosterCommand> ParseRoster(const FDaraChatMsg& msg) {
    using C = EChatCmdType;
    picojson::value v;
    if (msg.Message.size() > 4096 || !ParseObject(msg.Message, v)) return {};
    auto number = [&](const char* key) -> int64_t {
        auto& field = v.get(key);
        return field.is<int64_t>() ? field.get<int64_t>() : -1;
    };
    auto str = [&](const char* key) {
        auto& field = v.get(key);
        return field.is<std::string>() ? field.get<std::string>() : std::string{};
    };
    RosterCommand q;
    q.type = msg.Type;
    if (number("Version") != 2) return {};
    size_t fields = 1;
    if (q.type != C::RosterSync) {
        q.revision = number("Revision");
        if (q.revision < 1 || q.revision > 9007199254740991LL) return {};
        ++fields;
    }
    if (q.type == C::RaidInvite || q.type == C::RaidInviteGroup) {
        if (!RosterString(msg.Recipient)) return {};
        q.recipient = msg.Recipient;
    } else if (!msg.Recipient.empty()) return {};
    if (q.type == C::RaidAccept || q.type == C::RaidDecline) {
        if (!RosterString(q.invitationId = str("InvitationId"))) return {};
        ++fields;
    }
    if (q.type == C::RaidMove || q.type == C::RaidKick || q.type == C::RaidPromote) {
        if (!RosterString(q.characterId = str("CharacterId"))) return {};
        ++fields;
    }
    if (q.type == C::RaidMove || q.type == C::RaidDetachGroup) {
        if (number("Index") < 0 || number("Index") > 3) return {};
        q.index = int(number("Index"));
        ++fields;
    }
    if (q.type == C::RaidMove) {
        if (number("Slot") < 0 || number("Slot") > 5) return {};
        q.slot = int(number("Slot"));
        ++fields;
    }
    if (q.type == C::RaidPromote) {
        if (!RosterString(q.role = str("Role"))) return {};
        ++fields;
    }
    if (v.get<picojson::object>().size() != fields) return {};
    return q;
}

constexpr size_t MaxRosterRequest = 64 * 1024;
constexpr size_t MaxRosterResponse = 4 * 1024 * 1024;

// Serialize synchronously from one loop turn. Never return a partial array.
inline int RosterBatch(GroupContainer& groups, const std::string& body, std::string& out,
                       size_t limit = MaxRosterResponse) {
    picojson::value v;
    if (body.size() > MaxRosterRequest || !ParseObject(body, v) ||
        v.get<picojson::object>().size() != 1 || !v.get("Names").is<picojson::array>()) return 400;
    const auto& names = v.get("Names").get<picojson::array>();
    if (names.size() > 2048) return 400;
    std::set<std::string> seen;
    std::string result = "[";
    for (const auto& value : names) {
        if (!value.is<std::string>() || !RosterString(value.get<std::string>())) return 400;
        const auto& name = value.get<std::string>();
        auto group = groups.GetGroupInfo(name).groupId;
        if (group.empty()) continue;
        auto raid = groups.RaidId(name);
        if (!seen.insert(raid.empty() ? group : raid).second) continue;
        auto snapshot = groups.Snapshot(name);
        if (result.size() > 1) result += ',';
        if (snapshot.size() > 32768 || result.size() + snapshot.size() + 1 > limit) return 413;
        result += snapshot;
    }
    out = result + "]";
    return 200;
}
}
