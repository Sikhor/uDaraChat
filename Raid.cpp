#include "GroupContainer.h"
#define PICOJSON_USE_INT64
#include <picojson/picojson.h>
#include <algorithm>
#include <stdexcept>

using namespace std::chrono_literals;
using Cmd = EChatCmdType;

GroupContainer::Character& GroupContainer::Identify(const std::string& name) {
    auto& c = characters[name];
    if (c.id.empty()) c.id = GetNewGroupId().substr(MyGroupPrefix.size());
    return c;
}

GroupMember* GroupContainer::Member(const std::string& name) {
    for (auto& m : MyGroups) if (m.name == name) return &m;
    return nullptr;
}

GroupContainer::Raid* GroupContainer::FindRaid(const std::string& group) {
    if (!group.empty())
        for (auto& [id, r] : raids)
            if (std::ranges::find(r.groups, group) != r.groups.end()) return &r;
    return nullptr;
}

std::string GroupContainer::RaidId(const std::string& name) {
    auto m = Member(name);
    auto r = m ? FindRaid(m->groupId) : nullptr;
    return r ? r->id : "";
}

bool GroupContainer::CanWarn(const std::string& name) {
    auto m = Member(name);
    auto r = m ? FindRaid(m->groupId) : nullptr;
    return r && (r->leader == name || m->assistant);
}

int GroupContainer::FreeSlot(const std::string& group) {
    for (int i = 0; i < 6; ++i)
        if (std::ranges::none_of(MyGroups, [&](const auto& m) {
            return m.groupId == group && m.slot == i;
        })) return i;
    return -1;
}

int64_t GroupContainer::Revision(const std::string& name) const {
    return characters.at(name).revision;
}

// Call on the old aggregate before splitting it, or the new one after merging.
// The event loop drains changes only once the entire command has completed.
void GroupContainer::Changed(const std::string& group, const std::string& extra, bool membership) {
    if (sequence >= 9007199254740991LL) throw std::overflow_error("Roster sequence exhausted");
    ++sequence;
    auto mark = [&](const std::string& name) {
        auto& c = Identify(name);
        c.revision = sequence;
        if (membership) c.composition = sequence;
        changes.insert(name);
    };
    if (!extra.empty()) mark(extra);
    if (group.empty()) return;
    auto r = FindRaid(group);
    for (const auto& m : MyGroups)
        if (m.groupId == group || (r && std::ranges::find(r->groups, m.groupId) != r->groups.end()))
            mark(m.name);
}

void GroupContainer::Login(const std::string& name, const std::string& zone) {
    auto& c = Identify(name);
    c.zone = zone;
    c.connected = true;
    c.v2 = false;
    auto m = Member(name);
    if (!m) return Changed("", name, false);
    if (FindRaid(m->groupId)) {
        // A replacement connection must opt in before it can receive raid traffic.
        SetMemberOnline(name, false);
        c.connected = true; // Transport is live while roster presence awaits sync.
    } else {
        m->zone = zone;
        m->isOnline = true;
        Changed(m->groupId, {}, false);
    }
}

void GroupContainer::Sync(const std::string& name) {
    auto& c = characters.at(name);
    if (!c.connected) return;
    c.v2 = true;
    if (auto m = Member(name)) m->zone = c.zone;
    SetMemberOnline(name, true);
}

bool GroupContainer::Compatible(const GroupInfo& info) {
    return std::ranges::all_of(info.groupMembers, [&](const auto& m) {
        return characters.at(m.name).v2;
    });
}

void GroupContainer::CancelInvites(const std::string& name) {
    std::erase_if(MyInvites, [&](const auto& i) { return i.leaderName == name; });
    std::erase_if(tickets, [&](const auto& entry) { return entry.second.inviter == name; });
}

void GroupContainer::Repair(Raid& r) {
    GroupMember* successor = nullptr;
    bool present = false;
    for (auto& group : r.groups) {
        if (group.empty()) continue;
        GroupMember* first = nullptr;
        bool led = false;
        for (auto& m : MyGroups) {
            if (m.groupId != group) continue;
            present |= m.name == r.leader;
            led |= m.isLeader;
            if (!first || m.slot < first->slot) first = &m;
            if (!successor || (!successor->isOnline && m.isOnline)) successor = &m;
        }
        if (!first) group.clear();
        else if (!led) first->isLeader = true;
    }
    if (!successor) {
        auto id = r.id;
        raids.erase(id);
    } else if (!present) {
        r.leader = successor->name;
        successor->assistant = false;
    }
}

void GroupContainer::Leave(const std::string& name) {
    auto m = Member(name);
    if (!m) return;
    auto group = m->groupId;
    bool leader = m->isLeader;
    auto r = FindRaid(group);
    Changed(group);
    CancelInvites(name);
    characters.at(name).deadline = {};
    std::erase_if(MyGroups, [&](const auto& row) { return row.name == name; });
    if (r) Repair(*r);
    else if (leader) AssignLeader(group);
}

void GroupContainer::Expire(RaidClock::time_point now) {
    std::erase_if(tickets, [&](const auto& entry) { return entry.second.expires <= now; });
    std::vector<std::string> expired;
    for (const auto& m : MyGroups) {
        auto deadline = characters.at(m.name).deadline;
        if (!m.isOnline && deadline != RaidClock::time_point{} && deadline <= now)
            expired.push_back(m.name);
    }
    for (const auto& name : expired) Leave(name);
}

RosterResult GroupContainer::Invite(const std::string& name, const RosterCommand& q,
                                     RaidClock::time_point now) {
    const bool answer = q.type == Cmd::RaidAccept || q.type == Cmd::RaidDecline;
    Ticket t{};
    if (answer) {
        auto it = tickets.find(q.invitationId);
        if (it == tickets.end() || it->second.invitee != name) return {"Invalid invitation"};
        t = it->second;
        tickets.erase(it);
        if (now >= t.expires) return {"Invitation expired"};
        if (q.type == Cmd::RaidDecline) return {};
    } else {
        if (!characters.contains(q.recipient) || !characters.at(q.recipient).connected ||
            !characters.at(q.recipient).v2)
            return {"Invitee requires RosterSync"};
        t = {name, q.recipient, RaidId(name), GetGroupInfo(q.recipient).groupId, "",
             q.type == Cmd::RaidInviteGroup, characters.at(q.recipient).composition, now + 30s};
    }
    auto inviter = Member(t.inviter);
    if (!inviter || t.raid.empty() || RaidId(t.inviter) != t.raid || !inviter->isOnline)
        return {"Inviter unavailable"};
    auto& r = raids.at(t.raid);
    const bool manager = CanWarn(t.inviter);
    if (!manager && (!inviter->isLeader || t.whole)) return {"Permission denied"};
    if (!answer && !manager) t.restriction = inviter->groupId;
    if ((!manager && t.restriction.empty()) ||
        (!t.restriction.empty() && t.restriction != inviter->groupId)) return {"Authority changed"};

    auto info = GetGroupInfo(t.invitee);
    if (FindRaid(info.groupId) || info.groupId != t.group || !Compatible(info) ||
        (t.whole ? !info.isLeader : !info.groupId.empty()) || characters.at(t.invitee).composition != t.composition)
        return {"Incompatible or changed membership"};
    auto destination = std::ranges::find_if(r.groups, [&](const auto& g) {
        if (t.whole) return g.empty();
        return (t.restriction.empty() || g == t.restriction) && FreeSlot(g) >= 0;
    });
    if (destination == r.groups.end()) return {"No room"};
    if (!answer) {
        auto id = "invite_" + GetNewGroupId().substr(MyGroupPrefix.size());
        tickets.emplace(id, t);
        return {"", id};
    }
    if (t.whole) {
        *destination = info.groupId;
        CancelInvites(name);
        for (const auto& m : info.groupMembers)
            if (!m.isOnline) characters.at(m.name).deadline = now + grace;
    } else {
        if (destination->empty()) *destination = GetNewGroupId();
        GroupMember row;
        row.name = name;
        row.zone = characters.at(name).zone;
        row.isOnline = true;
        row.groupId = *destination;
        row.slot = FreeSlot(*destination);
        row.isLeader = GetGroupInfoByGroupId(*destination).memberCount == 0;
        MyGroups.push_back(row);
    }
    Changed(*destination);
    return {};
}

RosterResult GroupContainer::Apply(const std::string& name, const RosterCommand& q,
                                    RaidClock::time_point now) {
    if (!characters.contains(name) || !characters.at(name).connected || !characters.at(name).v2)
        return {"RosterSync required"};
    if (q.revision != Revision(name)) return {"Stale revision"};
    auto info = GetGroupInfo(name);
    auto r = FindRaid(info.groupId);
    if (q.type == Cmd::RaidCreate) {
        if (r || (!info.groupId.empty() && !info.isLeader)) return {"Group leader required"};
        if (!Compatible(info)) return {"All members require RosterSync"};
        if (info.groupId.empty()) info = GroupStartGroup(name);
        auto id = "raid_" + GetNewGroupId().substr(MyGroupPrefix.size());
        raids.emplace(id, Raid{id, name, {info.groupId}});
        CancelInvites(name);
        for (const auto& m : info.groupMembers)
            if (!m.isOnline) characters.at(m.name).deadline = now + grace;
        Changed(info.groupId);
        return {};
    }
    if (q.type == Cmd::RaidInvite || q.type == Cmd::RaidInviteGroup ||
        q.type == Cmd::RaidAccept || q.type == Cmd::RaidDecline)
        return Invite(name, q, now);
    if (info.groupId.empty()) return {"No group"};
    if (q.type == Cmd::RaidLeave) {
        Leave(name);
        return {};
    }
    const bool leader = r ? r->leader == name : info.isLeader;
    if (!leader && !CanWarn(name)) return {"Permission denied"};
    if (q.type == Cmd::RaidDisband || q.type == Cmd::RaidConvert || q.type == Cmd::RaidDetachGroup) {
        if (!leader) return {"Leader required"};
        if (!r) {
            if (q.type != Cmd::RaidDisband) return {"No raid"};
            Changed(info.groupId);
            CancelInvites(name);
            std::erase_if(MyGroups, [&](const auto& m) { return m.groupId == info.groupId; });
            return {};
        }
        if (q.type == Cmd::RaidConvert && std::ranges::count(r->groups, "") != 3)
            return {"Conversion requires one subgroup"};
        std::string detach;
        if (q.type == Cmd::RaidDetachGroup) {
            if (q.index < 0 || q.index >= 4 || (detach = r->groups.at(size_t(q.index))).empty())
                return {"Invalid subgroup"};
        }
        Changed(info.groupId);
        for (auto& m : MyGroups) {
            if (FindRaid(m.groupId) != r || (!detach.empty() && m.groupId != detach)) continue;
            m.assistant = false;
            auto& c = characters.at(m.name);
            c.deadline = {};
            if (c.connected) {
                m.isOnline = true;
                m.zone = c.zone;
            }
            CancelInvites(m.name);
        }
        for (auto& g : r->groups) if (detach.empty() || g == detach) g.clear();
        Repair(*r);
        return {};
    }

    GroupMember* target = nullptr;
    for (auto& m : MyGroups)
        if ((r ? FindRaid(m.groupId) == r : m.groupId == info.groupId) &&
            characters.at(m.name).id == q.characterId) target = &m;
    if (!target) return {"Invalid target"};
    const bool movingSelf = q.type == Cmd::RaidMove && target->name == name;
    if (!leader && !movingSelf && CanWarn(target->name)) return {"Protected target"};
    if (q.type == Cmd::RaidKick) {
        if (target->name == name) return {"Use RaidLeave"};
        auto leaving = target->name;
        Leave(leaving);
        return {};
    }
    if (q.type == Cmd::RaidPromote) {
        if (q.role == "GroupLeader") {
            for (auto& m : MyGroups) if (m.groupId == target->groupId) {
                if (m.isLeader && !r) CancelInvites(m.name);
                m.isLeader = &m == target;
            }
        } else if (r && leader && target->name != name) {
            if (q.role == "RaidLeader") {
                r->leader = target->name;
                target->assistant = false;
            } else if (q.role == "Assistant" || q.role == "Member") {
                target->assistant = q.role == "Assistant";
            } else return {"Invalid role"};
        } else return {"Permission denied"};
    } else if (r && q.type == Cmd::RaidMove) {
        if (q.index < 0 || q.index >= 4 || q.slot < 0 || q.slot >= 6) return {"Invalid position"};
        auto& dest = r->groups.at(size_t(q.index));
        GroupMember* other = nullptr;
        for (auto& m : MyGroups) if (m.groupId == dest && m.slot == q.slot) other = &m;
        if (other && !leader && other->name != name && CanWarn(other->name)) return {"Protected destination"};
        if (dest.empty()) dest = GetNewGroupId();
        if (other) {
            if (target->groupId != dest) std::swap(target->isLeader, other->isLeader);
            std::swap(target->groupId, other->groupId);
            std::swap(target->slot, other->slot);
        } else {
            if (target->groupId != dest) target->isLeader = false;
            target->groupId = dest;
            target->slot = q.slot;
        }
        Repair(*r);
    } else return {"Invalid command"};
    Changed(target->groupId);
    return {};
}

std::string GroupContainer::Snapshot(const std::string& name) {
    using V = picojson::value;
    using O = picojson::object;
    using A = picojson::array;
    auto info = GetGroupInfo(name);
    auto r = FindRaid(info.groupId);
    A groups;
    for (size_t i = 0; i < (r ? 4u : 1u); ++i) {
        auto group = r ? r->groups[i] : info.groupId;
        if (group.empty()) continue;
        auto g = GetGroupInfoByGroupId(group);
        A rows;
        std::ranges::sort(g.groupMembers, {}, &GroupMember::slot);
        for (const auto& m : g.groupMembers)
            rows.emplace_back(O{{"CharacterId", V(characters.at(m.name).id)}, {"Name", V(m.name)},
                {"Zone", V(m.zone)}, {"Slot", V(int64_t(m.slot))}, {"Type", V(m.type == RosterType::Player ? "Player" : "SimulationCompanion")},
                {"Online", V(m.isOnline)}, {"Assistant", V(m.assistant)}});
        groups.emplace_back(O{{"Index", V(int64_t(i))}, {"GroupId", V(group)},
            {"LeaderId", V(characters.at(g.leaderName).id)}, {"Members", V(rows)}});
    }
    return V(O{{"Version", V(int64_t(2))}, {"Revision", V(Revision(name))},
        {"Mode", V(r ? "Raid" : groups.empty() ? "Solo" : "Group")},
        {"RaidId", V(r ? r->id : "")}, {"LeaderId", V(r ? characters.at(r->leader).id : "")},
        {"Groups", V(groups)}}).serialize();
}
