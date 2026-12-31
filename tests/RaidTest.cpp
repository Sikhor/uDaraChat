#include "RosterProtocol.h"
#include <cassert>
#include <algorithm>
using namespace std::chrono_literals;
using C = EChatCmdType;
using S = std::string;

struct Fixture : GroupContainer {
    RaidClock::time_point now = RaidClock::now();
    void login(S n) { Login(n, "Forest"); Sync(n); }
    S id(S n) {
        picojson::value v;
        assert(picojson::parse(v, Snapshot(n)).empty());
        for (auto& g : v.get("Groups").get<picojson::array>())
            for (auto& m : g.get("Members").get<picojson::array>())
                if (m.get("Name").get<S>() == n) return m.get("CharacterId").get<S>();
        return "";
    }
    RosterResult run(S n, C type, S arg = "", int index = -1, int slot = -1, S role = "") {
        RosterCommand q;
        q.type = type;
        q.revision = Revision(n);
        q.index = index;
        q.slot = slot;
        q.role = role;
        if (type == C::RaidInvite || type == C::RaidInviteGroup) q.recipient = arg;
        else if (type == C::RaidAccept || type == C::RaidDecline) q.invitationId = arg;
        else if (!arg.empty()) q.characterId = id(arg);
        return Apply(n, q, now);
    }
    S invite(S n, S who, bool whole = false) {
        auto result = run(n, whole ? C::RaidInviteGroup : C::RaidInvite, who);
        assert(result.error.empty() && !result.invitationId.empty());
        return result.invitationId;
    }
    void add(S n, S who) {
        login(who);
        assert(run(who, C::RaidAccept, invite(n, who)).error.empty());
    }
};

#define OK(...) assert(f.run(__VA_ARGS__).error.empty())
#define DENY(...) assert(!f.run(__VA_ARGS__).error.empty())

int main() {
    Fixture f;
    for (auto n : {"A","B","C","D","E","F"}) f.login(n);
    auto first = f.GroupStartGroup("A").groupId;
    f.GroupJoin("B","A");
    auto second = f.GroupStartGroup("C").groupId;
    f.GroupJoin("D","C");
    auto a = f.id("A");
    RosterCommand stale;
    stale.type = C::RaidLeave;
    stale.revision = f.Revision("A");
    DENY("B", C::RaidCreate);
    OK("A", C::RaidCreate);
    assert(!f.Apply("A", stale).error.empty());
    assert(f.GetGroupInfo("A").groupId == first && f.id("A") == a);
    assert(f.GroupDisband("A").errorCode < 0 && f.GroupJoin("E","A").errorCode < 0);
    auto ticket = f.invite("A","C",true);
    f.GroupJoin("E","C");
    DENY("C", C::RaidAccept, ticket);
    f.GroupDisband("E");
    ticket = f.invite("A","C",true);
    f.SetMemberOnline("D",false);
    OK("C", C::RaidAccept, ticket);
    f.login("D");
    assert(f.GetGroupInfo("C").groupId == second && f.GetGroupInfo("C").isLeader);
    DENY("A", C::RaidConvert);
    DENY("B", C::RaidMove,"D",0,3);
    DENY("B", C::RaidInvite,"E");
    DENY("B", C::RaidKick,"A");
    DENY("C", C::RaidDisband);
    OK("E", C::RaidAccept, f.invite("C","E"));
    assert(f.GetGroupInfo("E").groupId == second);
    OK("A", C::RaidPromote,"B",-1,-1,"Assistant");
    OK("A", C::RaidPromote,"D",-1,-1,"Assistant");
    DENY("B", C::RaidMove,"E",0,0);
    DENY("B", C::RaidMove,"E",1,1);
    DENY("B", C::RaidMove,"D",1,5);
    DENY("B", C::RaidPromote,"E",-1,-1,"Assistant");
    DENY("B", C::RaidKick,"D");
    ticket = f.invite("B","F");
    OK("A", C::RaidPromote,"B",-1,-1,"Member");
    DENY("F", C::RaidAccept,ticket);
    OK("A", C::RaidPromote,"B",-1,-1,"Assistant");
    DENY("B", C::RaidMove,"C",4,0);
    DENY("B", C::RaidMove,"C",0,6);
    OK("B", C::RaidPromote,"E",-1,-1,"GroupLeader");
    OK("B", C::RaidMove,"C",1,5);
    OK("B", C::RaidMove,"C",3,5);
    OK("B", C::RaidMove,"C",1,2);
    assert(f.GetGroupInfo("C").groupId == second && f.GetGroupInfo("C").isLeader);
    OK("B", C::RaidKick,"E");
    assert(f.GetGroupInfo("E").groupId.empty());
    OK("A", C::RaidDetachGroup,"",1);
    assert(f.GetGroupInfo("D").groupId == second && !f.CanWarn("D"));
    OK("A", C::RaidConvert);
    assert(f.GetGroupInfo("A").groupId == first && f.RaidId("A").empty());
    OK("A", C::RaidPromote,"B",-1,-1,"GroupLeader");
    DENY("A", C::RaidDisband);
    OK("B", C::RaidKick,"A");
    OK("B", C::RaidDisband);
    OK("A", C::RaidCreate);
    assert(f.id("A") == a);
    ticket = f.invite("A","B");
    DENY("F", C::RaidAccept,ticket);
    OK("B", C::RaidDecline,ticket);
    DENY("B", C::RaidAccept,ticket);
    ticket = f.invite("A","B");
    f.now += 30s;
    DENY("B", C::RaidAccept,ticket);
    ticket = f.invite("A","B");
    OK("B", C::RaidAccept,ticket);
    DENY("B", C::RaidAccept,ticket);
    OK("A", C::RaidPromote,"B",-1,-1,"RaidLeader");
    f.SetMemberOnline("B",false);
    f.Expire(RaidClock::now()+10s);
    assert(f.CanWarn("B"));
    f.login("B");
    f.Expire(RaidClock::now()+200s);
    assert(f.CanWarn("B"));
    f.SetMemberOnline("B",false);
    f.Expire(RaidClock::now()+200s);
    assert(f.CanWarn("A") && f.RaidId("B").empty());
    OK("A", C::RaidLeave);
    assert(f.RaidId("A").empty());

    OK("A", C::RaidCreate);
    for (int i=1; i<=22; ++i) f.add("A","p"+std::to_string(i));
    f.SetMemberOnline("p1",false);
    DENY("A", C::RaidInvite,"B");
    f.login("B");
    auto t1 = f.invite("A","B"), t2 = f.invite("A","F");
    OK("B", C::RaidAccept,t1);
    DENY("F", C::RaidAccept,t2);
    DENY("A", C::RaidInvite,"F");
    assert(f.Snapshot("B") == f.Snapshot("A"));
    OK("A", C::RaidLeave);
    assert(f.CanWarn("p2"));
    OK("p2", C::RaidDisband);
    assert(f.GetGroupInfo("B").memberCount == 6 && f.RaidId("B").empty());
    f.Expire(RaidClock::now()+200s);
    assert(f.GetGroupInfo("p1").memberCount == 5);
    std::string out;
    auto request = R"({"Names":["p1","p2","B","A","unknown","B"]})";
    auto batch = "[" + f.Snapshot("p1") + "," + f.Snapshot("B") + "]";
    assert(dara::RosterBatch(f, request, out) == 200 && out == batch);
    out.clear();
    assert(dara::RosterBatch(f, request, out, batch.size()-1) == 413 && out.empty());
    assert(dara::RosterBatch(f, request, out, batch.size()) == 200 && out == batch);
    assert(dara::RosterBatch(f, R"({"Names":[],"Names":[]})", out) == 400);
    assert(dara::RosterBatch(f, R"({"Names":[1e999]})", out) == 400);
    assert(dara::RosterBatch(f, R"({"Names":[" missing"]})", out) == 400);
    FDaraChatMsg msg{C::RaidCreate, "spoof", "", ""};
    for (auto bad : {R"({"Version":2})", R"({"Version":2,"Revision":0})",
        R"({"Version":2,"Revision":9007199254740992})", R"({"Version":2,"Revision":"10"})",
        R"({"Version":2,"Revision":1.5})", R"({"Version":2,"Revision":1,"Name":"A"})",
        R"({"Version":2,"Revision":1,"Revision":2})"}) {
        msg.Message = bad;
        assert(!dara::ParseRoster(msg));
    }
    msg.Message = R"({"Version":2,"Revision":9007199254740991})";
    assert(dara::ParseRoster(msg)->revision == 9007199254740991LL);
    std::cout << "Raid transitions passed\n";
}
