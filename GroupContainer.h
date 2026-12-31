#pragma once
#include "ChatLibrary.h"
#include <array>
#include <utility>
#include <chrono>
#include <set>
#include <vector>
#include <ctime>
#include <unordered_set>

using RaidClock = std::chrono::steady_clock;
enum class RosterType { Player, SimulationCompanion };
struct RosterCommand {
    EChatCmdType type = EChatCmdType::None;
    int64_t revision = 0;
    std::string recipient, characterId, role, invitationId;
    int index = -1, slot = -1;
};
struct RosterResult {
    std::string error;
    std::string invitationId{};
};

class GroupMember
{
    public:
        std::string name;
        RosterType type = RosterType::Player;
        int slot = 0;
        bool assistant = false;
        bool isLeader=false;
        bool isOnline=false;
        std::string groupId;
        std::string zone;
        std::string health;
        std::time_t storeTime; 
    GroupMember();
};

struct GroupInviteData
{
    std::string leaderName;
    std::string memberName;
    std::time_t storeTime; 
};


struct GroupInfo  
{
    std::string groupId;
    std::string leaderName;
    bool isLeader=false;
    int memberCount=0;
    int errorCode=0;
    std::vector<GroupMember> groupMembers;
    std::string SerializeToSend();
    GroupInfo Deserialize(const std::string msg);
};

class GroupContainer
{
    public:
        GroupContainer();
        ~GroupContainer();

        std::string MyGroupPrefix="group_";
        int MyMaxGroupMembers=6;
        int MyDebugLevel=0;

        GroupInfo GroupStartGroup(const std::string& leaderName); 
        GroupInfo GroupJoin(const std::string& memberName, const std::string& leaderName); 
        GroupInfo GroupInvite(const std::string& memberName, const std::string& leaderName); 
        GroupInfo GroupKickMember(const std::string& memberName, const std::string& leaderName);
        GroupInfo GroupDisband(const std::string& memberName);
        void Login(const std::string& name, const std::string& zone);
        void Sync(const std::string& name);
        void Expire(RaidClock::time_point now = RaidClock::now());
        std::chrono::seconds grace{120};
        std::string RaidId(const std::string& name);
        bool CanWarn(const std::string& name);
        int64_t Revision(const std::string& name) const;
        std::string Snapshot(const std::string& name);
        RosterResult Apply(const std::string& name, const RosterCommand& command,
                           RaidClock::time_point now = RaidClock::now());
        std::set<std::string> TakeChanges() { return std::exchange(changes, {}); }
        void AliveMsg(const GroupMember &member);
        bool SetMemberOnline(const std::string& memberName, bool online);
        void RemoveLDGroupMembers();

        GroupInfo GetCurrentGroupId(const std::string& memberName);
        GroupInfo GetGroupInfo(const std::string& memberName);
        GroupInfo GetGroupInfoByGroupId(const std::string& groupId);

        std::string GetNewGroupId();

        void RunTests();
        void RunGroupTests();
        void RunGroupKickTests();
        void SetDebugLevel(int level);
        void DebugMsg(std::string msg);
        std::vector<std::string> GetUniqueGroupIds();
        void DumpGroups();
        void DumpInvites();
        int TestMsg(int msgId, std::string msg);
        void ErrorMsg(int msgId, std::string msg);

        std::string GetGroupTopic(std::string groupId);

        void RemoveOldInvites();
        void AddInvite(std::string leaderName, std::string memberName);
        void RemoveInvite(std::string leaderName, std::string memberName);
        bool CheckHasInvited(std::string leaderName, std::string memberName);

private:
    struct Character {
        std::string id, zone;
        int64_t revision = 0, composition = 0;
        bool connected = false, v2 = false;
        RaidClock::time_point deadline{};
    };
    struct Raid {
        std::string id, leader;
        std::array<std::string, 4> groups{};
    };
    struct Ticket {
        std::string inviter, invitee, raid, group, restriction;
        bool whole;
        int64_t composition;
        RaidClock::time_point expires;
    };
    std::map<std::string, Character> characters;
    std::map<std::string, Raid> raids;
    std::map<std::string, Ticket> tickets;
    std::set<std::string> changes;
    int64_t sequence = 0;
    Character& Identify(const std::string& name);
    GroupMember* Member(const std::string& name);
    Raid* FindRaid(const std::string& group);
    int FreeSlot(const std::string& group);
    void Changed(const std::string& group, const std::string& extra = {}, bool membership = true);
    void AssignLeader(const std::string& group);
    void Repair(Raid& raid);
    void Leave(const std::string& name);
    bool Compatible(const GroupInfo& info);
    RosterResult Invite(const std::string& name, const RosterCommand& command, RaidClock::time_point now);
    void CancelInvites(const std::string& name);
    std::vector<GroupMember> MyGroups;
    std::vector<GroupInviteData> MyInvites;
};