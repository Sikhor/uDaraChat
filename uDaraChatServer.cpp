#include "RosterProtocol.h"
#include "AdminQueries.h"
#include "App.h"
#include "ChatLibrary.h"
#include "GroupContainer.h"


#include "JwtAuth.h"
#include "RosterAuth.h"
#include <cstdlib>
#include <cstdio>
#include <cerrno>
#include <openssl/err.h>


#ifdef LIBUS_NO_SSL
#error "JWT bearer authentication requires TLS support"
#endif
#include <sstream>
#include <iomanip>

#include <arpa/inet.h>      // For inet_ntop
#include <netinet/in.h>     // For sockaddr_in and sockaddr_in6
#include <cstring>          // For memset if needed
#include <unordered_map>


#define DEBUGLEVEL 1

uDaraChatLibrary *chatLibrary;
GroupContainer *groupContainer;



struct us_listen_socket_t *global_listen_socket;

struct TopicSlot{
    std::string topic;
    bool used=false;
};

/* ws->getUserData returns one of these */
struct PerSocketData {
    /* Fill with user data */
    std::string name;
    std::string zone;
    std::string groupId, raidId;
    bool v2 = false;
    int64_t revision = 0;
    std::string guildId;
    std::vector<TopicSlot> topics;
    int nr = 0;

    bool isAdmin = false;
    jwt::date adminExpiresAt{};
    bool connected = false;
};
using DaraSocket = uWS::WebSocket<true, true, PerSocketData>;
std::unordered_map<std::string, DaraSocket*> activeSessions;

const auto serverStarted = std::chrono::steady_clock::now();

dara::AdminSnapshot CollectAdminSnapshot() {
    dara::AdminSnapshot state;
    state.uptimeSeconds = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - serverStarted).count();
    state.connectedClients = activeSessions.size();
    for (const auto& id : groupContainer->GetUniqueGroupIds())
        state.groups.push_back(groupContainer->GetGroupInfoByGroupId(id));
    for (const auto& session : activeSessions) {
        const auto* data = session.second->getUserData();
        ++state.zones[data->zone];
        std::unordered_set<std::string> channels;
        for (const auto& slot : data->topics)
            if (slot.used && slot.topic.rfind("tell_", 0) != 0 &&
                    slot.topic.rfind("group_", 0) != 0 && slot.topic.rfind("zone_", 0) != 0 &&
                    slot.topic.rfind("guild_", 0) != 0)
                channels.insert(slot.topic);
        for (const auto& channel : channels) ++state.channels[channel];
    }
    return state;
}


std::string TimeStamp()
{
    auto now = std::chrono::system_clock::now();
    std::time_t time = std::chrono::system_clock::to_time_t(now);

    std::tm tm{};
    localtime_r(&time, &tm);  // Linux, thread-safe

    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y%m%d-%H:%M:%S ");

    return oss.str();
}



std::string ConvertMappedIPv6ToIPv4(const std::string& ipv6)
{
    // Assume the format is always "0000:...:ffff:xxxx:yyyy"
    size_t lastColon = ipv6.rfind(':');
    size_t secondLastColon = ipv6.rfind(':', lastColon - 1);

    if (lastColon == std::string::npos || secondLastColon == std::string::npos)
        return "";

    std::string hex1 = ipv6.substr(secondLastColon + 1, lastColon - secondLastColon - 1);
    std::string hex2 = ipv6.substr(lastColon + 1);

    int h1 = std::stoi(hex1, nullptr, 16);
    int h2 = std::stoi(hex2, nullptr, 16);

    // Extract 2 bytes from each part
    int a = (h1 >> 8) & 0xFF;
    int b = h1 & 0xFF;
    int c = (h2 >> 8) & 0xFF;
    int d = h2 & 0xFF;

    std::ostringstream oss;
    oss << a << "." << b << "." << c << "." << d;
    return oss.str();
}

bool HandleConnect(PerSocketData *data, const std::string& message,
                   const std::string& secret, std::string& failureReason) {
    auto login = dara::VerifyLogin(message, secret, std::chrono::system_clock::now(), &failureReason);
    if (!login) return false;
    data->name = login->characterName;
    data->zone = login->zone;
    data->guildId = login->guildId;
    data->isAdmin = login->isAdmin;
    data->adminExpiresAt = login->expiresAt;
    data->connected = true;
    return true;
}

bool DumpTopicSubscription(PerSocketData *data)
{
    std::cout << TimeStamp() << "Dumping topic subscriptions for: " << data->name << std::endl;
    for (size_t i = 0; i < data->topics.size(); ++i) {
        TopicSlot& slot = data->topics[i];
        if (slot.used) {
            std::cout << TimeStamp()  << "Topic slot " << i << ":" << slot.topic << std::endl;
        }
    }
    return true;
}



bool RemoveTopicSubscription(uWS::WebSocket<true, true, PerSocketData>* ws,PerSocketData *data, const std::string& oldTopic)
{
    for (size_t i = 0; i < data->topics.size(); ++i) {
        TopicSlot& slot = data->topics[i];

        if (slot.used && slot.topic == oldTopic) {
            data->topics[i].topic= "none";
            data->topics[i].used= false;
            std::cout << TimeStamp() << data->name << " Removed topic in slot " << i << ":" << oldTopic << std::endl;
            ws->unsubscribe(oldTopic);
            return true;
        }
    }
    std::cout << TimeStamp() << "Old topic slot not found so no need to unsusbcribe: " << oldTopic << std::endl;
    return false;
}


bool StoreTopicSubscription(PerSocketData *data, const std::string& newTopic)
{
    for (size_t i = 0; i < data->topics.size(); ++i) {
        TopicSlot& slot = data->topics[i];

        if (!slot.used) {
            slot.topic = newTopic;
            slot.used = true;

            data->topics[i].topic= newTopic;
            data->topics[i].used= true;
            std::cout << TimeStamp() << data->name << " Subscribed to new topic in slot " << i << ":" << newTopic << std::endl;
            return true;
        }
        if(slot.topic == newTopic && slot.used==true) {
            std::cout << TimeStamp() << data->name << " Already Subscribed to topic in slot " << i << ":" << newTopic << std::endl;
            return true;
        }
    }
    std::cout << TimeStamp() << "No available topic slots to subscribe to: " << newTopic << std::endl;
    return false;
}

bool CheckValidTopicName(const std::string& topicName) {
    // tell channels are only for direct tells. Therefore they are forbidden
    if (topicName.rfind("tell_", 0) == 0 || topicName == "World") {
        std::cout << TimeStamp() << "Invalid topic reserved for a private tell channel: " << topicName << std::endl;
        return false;
    }
    // zone channels are only for the zone server. Therefore they are forbidden
    if (dara::IsProtectedTopic(topicName)) {
        std::cout << TimeStamp() << "Invalid topic reserved for a zone channel: " << topicName << std::endl;
        return false;
    }
    // Check if the topic name is valid (e.g., not empty, no special characters)
    if (topicName.empty() || topicName.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_") != std::string::npos) {
        return false;
    }
    return true;
}

void HandleSubscribeMessage(uWS::WebSocket<true, true, PerSocketData>* ws, std::string msg) {
    PerSocketData *perSocketData = (PerSocketData *) ws->getUserData();

    const std::string prefix = "subscribe:";
    if (msg.rfind(prefix, 0) != 0) return;
    std::string newTopic = msg.substr(prefix.length());
    if(!CheckValidTopicName(newTopic)){
        std::cout << TimeStamp() << "Invalid topic name: " << newTopic << std::endl;
        return;
    }

    if(StoreTopicSubscription(perSocketData, newTopic) == false){
        std::cout << TimeStamp() <<"CharName: "<< perSocketData->name<< " No available topic slots to subscribe to: " << newTopic << std::endl;
        return;
    }
    ws->subscribe(newTopic);
}


void SubscribeStandardTopics(uWS::WebSocket<true, true, PerSocketData>* ws)
{
    PerSocketData *perSocketData = (PerSocketData *) ws->getUserData();
    std::string topic;

    topic = "World";
    if(StoreTopicSubscription(perSocketData, topic) == true){
        ws->subscribe(topic);
        std::cout << TimeStamp() << "Subscribed to standard topic: " << topic << std::endl;
    }
    topic = "zone_"+perSocketData->zone;
    if(StoreTopicSubscription(perSocketData, topic) == true){
        ws->subscribe(topic);
        std::cout << TimeStamp() << "Subscribed to standard topic: " << topic << std::endl;
    }
    topic = "tell_"+ToLower(perSocketData->name);
    if(StoreTopicSubscription(perSocketData, topic) == true){
        ws->subscribe(topic);
        std::cout << TimeStamp() << "Subscribed to standard topic: " << topic << std::endl;
    }
    const std::string guildTopic = dara::GuildTopic(perSocketData->guildId);
    if (!guildTopic.empty() && StoreTopicSubscription(perSocketData, guildTopic)) {
        ws->subscribe(guildTopic);
    }
}

void SendGroupUpdateInfo(uWS::SSLApp *app, uWS::OpCode opCode, std::string groupId)
{
    std::string topic=groupContainer->GetGroupTopic(groupId);
    FDaraChatMsg msg;

    msg.Type = EChatCmdType::GroupInfo;
    msg.Sender= "GroupAdmin";
    msg.Recipient = "";

    GroupInfo info=groupContainer->GetGroupInfoByGroupId(groupId);
    msg.Message= info.SerializeToSend();

    std::cout << TimeStamp() << "Sending GroupInfo: " << topic << ":" << msg.Serialize() << std::endl;
    app->publish(topic, msg.Serialize(), opCode);

}

void ShowBinaryMessage(const std::vector<uint8_t>& data)
{
    FDaraRawChatMsg msg;
    if(msg.Deserialize(data)){
        std::cout << TimeStamp() << "Linux Server Message:\n";
        std::cout << "Location: (" << msg.Location.X << ", " << msg.Location.Y << ", " << msg.Location.Z << ")\n";
        std::cout << "Health: " << msg.Health << "\n";
        std::cout << "MaxHealth: " << msg.MaxHealth << "\n";
        std::cout << "Mana: " << msg.Mana << "\n";
        std::cout << "MaxMana: " << msg.MaxMana << "\n";
        std::cout << "Energy: " << msg.Energy << "\n";
        std::cout << "MaxEnergy: " << msg.MaxEnergy << "\n";

    }else{
        std::cout << TimeStamp() << "Error: Binary format not ok"<<std::endl;
    };
}

FDaraRawChatMsg GetRawChatMsgFromBinaryAlive(const std::vector<uint8_t>& data)
{
    FDaraRawChatMsg msg;
    if(msg.Deserialize(data)){
        return msg;
    }else{
        std::cout << TimeStamp() << "Error: Binary format not ok"<<std::endl;
        return msg;
    };
}


void RosterError(DaraSocket* ws, const std::string& reason) {
    ws->send("RosterError:GroupAdmin::" + reason, uWS::TEXT);
}

void SendSnapshot(DaraSocket* ws) {
    auto data = ws->getUserData();
    auto body = groupContainer->Snapshot(data->name);
    if (body.size() > 32768) return RosterError(ws, "Snapshot too large");
    ws->send("RosterInfo:GroupAdmin::" + body, uWS::TEXT);
    data->revision = groupContainer->Revision(data->name);
}

// Membership subscriptions are independent of the custom channel slot limit.
void FlushRosters(uWS::SSLApp* app, bool legacy = true, const std::string& departed = "",
                  const std::string& oldGroup = "") {
    auto names = groupContainer->TakeChanges();
    std::set<std::string> ordinary;
    for (const auto& name : names) {
        auto it = activeSessions.find(name);
        if (it == activeSessions.end()) continue;
        auto ws = it->second;
        auto data = ws->getUserData();
        auto raid = groupContainer->RaidId(name);
        auto group = groupContainer->GetGroupInfo(name).groupId;
        if (!raid.empty() && !data->v2) group = raid = "";
        auto migrate = [&](std::string& current, const std::string& next) {
            if (current == next) return;
            if (!current.empty()) ws->unsubscribe(current);
            if (!next.empty()) ws->subscribe(next);
            current = next;
        };
        migrate(data->groupId, group);
        migrate(data->raidId, raid);
        if (!group.empty() && raid.empty()) ordinary.insert(group);
        if (data->v2 && data->revision < groupContainer->Revision(name)) SendSnapshot(ws);
    }
    if (!departed.empty())
        app->publish(oldGroup, "GroupDisbandInfo:" + departed + "::left the group", uWS::TEXT);
    if (legacy)
        for (const auto& id : ordinary) SendGroupUpdateInfo(app, uWS::TEXT, id);
}

bool HandleRoster(uWS::SSLApp* app, DaraSocket* ws, const FDaraChatMsg& msg) {
    using C = EChatCmdType;
    auto data = ws->getUserData();
    auto type = msg.Type;
    if ((type == C::RosterSync || type == C::GroupJoin || type == C::GroupInvite) &&
        !dara::RosterString(data->name)) {
        RosterError(ws, "Character name incompatible with roster");
        return true;
    }
    if (type == C::Raid || type == C::RaidWarning) {
        if (data->raidId.empty() || !msg.Recipient.empty() ||
            (type == C::RaidWarning && !groupContainer->CanWarn(data->name)))
            RosterError(ws, "Raid permission denied");
        else app->publish(data->raidId, msg.Serialize(), uWS::TEXT);
        return true;
    }
    if (type == C::RosterInfo || type == C::RosterError || type == C::GroupInfo ||
        type == C::GroupJoinInfo || type == C::GroupDisbandInfo || type == C::GroupKickInfo ||
        type == C::AliveInfo) {
        RosterError(ws, "Server notification only");
        return true;
    }
    if (type < C::RosterSync || type > C::RaidConvert) {
        if (type == C::GroupInvite || type == C::GroupJoin || type == C::GroupDisband ||
            type == C::GroupKick) {
            if (!groupContainer->RaidId(data->name).empty() ||
                !groupContainer->RaidId(msg.Recipient).empty()) {
                RosterError(ws, "Use v2 raid commands");
                return true;
            }
        }
        return false;
    }
    auto q = dara::ParseRoster(msg);
    if (!q) {
        RosterError(ws, "Invalid roster request");
    } else if (type == C::RosterSync) {
        groupContainer->Expire();
        data->v2 = true;
        groupContainer->Sync(data->name);
        const auto previous = data->revision;
        FlushRosters(app, false);
        if (data->revision == previous) SendSnapshot(ws);
    } else if (!data->v2) {
        RosterError(ws, "RosterSync required");
    } else if (q->revision != groupContainer->Revision(data->name)) {
        RosterError(ws, "Stale revision");
        SendSnapshot(ws);
    } else if (!q->recipient.empty() && !activeSessions.contains(q->recipient)) {
        RosterError(ws, "Invitee offline");
    } else {
        auto result = groupContainer->Apply(data->name, *q);
        if (!result.error.empty()) RosterError(ws, result.error);
        if (!result.invitationId.empty()) {
            auto notification = msg;
            notification.Message = "{\"InvitationId\":\"" + result.invitationId + "\"}";
            activeSessions.at(q->recipient)->send(notification.Serialize(), uWS::TEXT);
        }
        FlushRosters(app);
    }
    return true;
}

const char* Setting(const char* key, const char* fallback) {
    const char* value = std::getenv(key);
    return value && *value ? value : fallback;
}

int SettingNumber(const char* key, const char* fallback, int maximum, bool required = true) {
    const char* value = Setting(key, fallback);
    char* end = nullptr;
    long n = std::strtol(value, &end, 10);
    if (*end || n < 1 || n > maximum) {
        std::cerr << "Invalid " << key << std::endl;
        if (required) std::exit(1);
        return 0;
    }
    return int(n);
}

bool ListenPrivate(uWS::SSLApp& service, const std::string& key, int port) {
    if (service.constructorFailed()) return false;
    bool bound = false;
    service.post("/v2/rosters", [key](auto* res, auto* req) {
        auto auth = dara::VerifyRoster(req->getHeader("authorization"), key);
        if (auth != dara::RosterAuth::Allowed) {
            res->writeStatus(auth == dara::RosterAuth::Forbidden ? "403 Forbidden" : "401 Unauthorized")
                ->writeHeader("Cache-Control", "no-store")->end("", true);
            return;
        }
        res->onAborted([] {});
        res->onData([res, body = std::string{}](std::string_view chunk, bool last) mutable {
            if (chunk.size() > dara::MaxRosterRequest - body.size()) {
                res->writeStatus("413 Payload Too Large")->writeHeader("Cache-Control", "no-store")->end("", true);
                return;
            }
            body.append(chunk);
            if (!last) return;
            std::string out;
            int status = uWS::protocol::isValidUtf8(reinterpret_cast<unsigned char*>(body.data()), body.size())
                ? dara::RosterBatch(*groupContainer, body, out) : 400;
            if (status != 200) res->writeStatus(status == 400 ? "400 Bad Request" : "413 Payload Too Large");
            res->writeHeader("Cache-Control", "no-store")->writeHeader("Content-Type", "application/json")->end(out);
        });
    }).listen("127.0.0.1", port, [&](auto* socket) { bound = socket != nullptr; });
    return bound;
}

int main() {
    const char* configuredSecret = std::getenv("DARA_CHAT_JWT_SECRET");
    if (!configuredSecret || !*configuredSecret) {
        std::cerr << "DARA_CHAT_JWT_SECRET must be set and nonempty" << std::endl;
        return 1;
    }
    const std::string jwtSecret(configuredSecret); // Raw UTF-8 bytes, no decoding.


    const char* tlsKey = Setting("DARA_CHAT_TLS_KEY", "/etc/letsencrypt/live/gameinfo.daraempire.com/privkey.pem");
    const char* tlsChain = Setting("DARA_CHAT_TLS_CHAIN", "/etc/letsencrypt/live/gameinfo.daraempire.com/fullchain.pem");
    int port = SettingNumber("DARA_CHAT_PORT", "9020", 65535);
    bool filesReadable = true;
    for (const char* path : {tlsKey, tlsChain}) {
        FILE* file = std::fopen(path, "rb");
        if (!file) {
            const int error = errno;
            std::cerr << "TLS startup failed: cannot open " << path << ": "
                      << std::strerror(error) << " (errno " << error << "). "
                      << "The service user needs read access to the file and traversal access "
                      << "to all parent directories, including the Let's Encrypt archive symlink target."
                      << std::endl;
            filesReadable = false;
        } else {
            std::fclose(file);
        }
    }
    if (!filesReadable) return 1;
    chatLibrary = new uDaraChatLibrary();
    groupContainer= new GroupContainer();

    chatLibrary->SetDebugLevel(10);
    groupContainer->SetDebugLevel(10);

    //groupContainer->RunTests();
    //return 0;


    std::cout << TimeStamp() << "**********************Starting uDaraChatServer***********"<<std::endl;



    ERR_clear_error();
    uWS::SSLApp *app = new uWS::SSLApp({
        .key_file_name = tlsKey,
        .cert_file_name = tlsChain
    });
    if (app->constructorFailed()) {
        std::cerr << "TLS startup failed: could not load private key " << tlsKey
                  << " and certificate chain " << tlsChain
                  << ". Check PEM format, matching key/certificate and file permissions." << std::endl;
        while (const unsigned long error = ERR_get_error()) {
            char detail[256];
            ERR_error_string_n(error, detail, sizeof(detail));
            std::cerr << "OpenSSL: " << detail << std::endl;
        }
        delete app;
        delete groupContainer;
        delete chatLibrary;
        return 1;
    }
    groupContainer->grace = std::chrono::seconds(SettingNumber("DARA_RAID_GRACE_SECONDS", "120", 86400));
    std::unique_ptr<uWS::SSLApp> service;
    const auto rosterKey = dara::LoadRosterKey(jwtSecret);
    if (rosterKey.empty()) {
        std::cerr << "Private roster listener disabled: DARA_ROSTER_JWT_SECRET file missing, unreadable, "
                     "invalid or shared with chat" << std::endl;
    } else {
        service = std::make_unique<uWS::SSLApp>(uWS::SocketContextOptions{
            .key_file_name = tlsKey, .cert_file_name = tlsChain});
        int rosterPort = SettingNumber("DARA_ROSTER_PORT", "9021", 65535, false);
        if (!rosterPort || !ListenPrivate(*service, rosterKey, rosterPort)) {
            std::cerr << "Private roster listener disabled: invalid port, TLS or bind failure" << std::endl;
            service.reset();
        }
    }
    auto timer = us_create_timer(reinterpret_cast<us_loop_t*>(app->getLoop()), 1, sizeof(uWS::SSLApp*));
    *static_cast<uWS::SSLApp**>(us_timer_ext(timer)) = app;
    us_timer_set(timer, [](us_timer_t* t) {
        groupContainer->Expire();
        FlushRosters(*static_cast<uWS::SSLApp**>(us_timer_ext(t)));
    }, 1000, 1000);
    bool listening = false;

    app->ws<PerSocketData>("/*", {
        /* Settings */
        .compression = uWS::DISABLED,
        .maxPayloadLength = 16 * 1024 * 1024,
        .idleTimeout = 60,
        .maxBackpressure = 16 * 1024 * 1024,
        .closeOnBackpressureLimit = false,
        .resetIdleTimeoutOnSend = true,
        .sendPingsAutomatically = true,
        /* Handlers */
        .upgrade = nullptr,
        .open = [](auto *ws) {
            /* Open event here, you may access ws->getUserData() which points to a PerSocketData struct */

            PerSocketData *perSocketData = (PerSocketData *) ws->getUserData();

            for (int i = 0; i < 32; i++) {
                TopicSlot topic;
                topic.topic= std::to_string((uintptr_t)ws) + "-" + std::to_string(i);
                topic.used=false;
                perSocketData->topics.push_back(topic);

            }
            std::string_view remoteAddress = ws->getRemoteAddressAsText();
            std::string remoteAddressIPV4= ConvertMappedIPv6ToIPv4(std::string(remoteAddress));
            std::cout << TimeStamp() << "[WS OPEN] Awaiting JWT login; ip=" << remoteAddressIPV4 << std::endl;


        },
        .message = [&app, &jwtSecret](auto *ws, std::string_view message, uWS::OpCode opCode) {
            static int messageCount = 0;

            messageCount++;

            PerSocketData *perSocketData = (PerSocketData *) ws->getUserData();
            if(opCode!=1){
                // we are just resending the info in the group channel so everybody can use it
                std::cout << TimeStamp() << "*** Message Received: OpCode: " << static_cast<int>(opCode)<< std::endl;
                std::string topic=perSocketData->groupId;
                std::vector<uint8_t> data(message.begin(), message.end());
                //ShowBinaryMessage(data);
                if (!perSocketData->connected || perSocketData->groupId.empty()) return;
                FDaraRawChatMsg validated;
                if (!validated.Deserialize(data) || validated.MaxHealth <= 0) return;
                app->publish(topic, message, opCode);
                // now we keep our groupmembership alive ... we are not LD yet
                GroupMember member;
                member.name=perSocketData->name;
                member.zone=perSocketData->zone;
                FDaraRawChatMsg msg= validated;
                float HealthPercentage= msg.Health/msg.MaxHealth;
                member.health= std::to_string(HealthPercentage);
                std::cout << TimeStamp() << "Alive: " << member.name << ":" << member.zone << ":" << member.health << std::endl;
                groupContainer->AliveMsg(member);
                return;
            }
            // Do not log raw text frames: login frames contain bearer credentials.
            std::string msg = std::string(message);


            if (msg.rfind("connect:", 0) == 0) {
                if (perSocketData->connected) {
                    std::cout << TimeStamp() << "[AUTH REJECTED] Socket is already authenticated; open a new WebSocket to reauthenticate" << std::endl;
                    ws->end(1008, "Reconnect to reauthenticate");
                    return;
                }
                // get remote address
                std::string_view remoteAddress = ws->getRemoteAddressAsText();
                std::string remoteAddressIPV4= ConvertMappedIPv6ToIPv4(std::string(remoteAddress));
                // handle connect
                std::string failureReason;
                if(HandleConnect(perSocketData, msg, jwtSecret, failureReason)){
                    auto& current = activeSessions[perSocketData->name];
                    auto previous = std::exchange(current, ws);
                    if (previous && previous != ws) previous->end(1000, "Reconnected");
                    groupContainer->Expire();
                    const auto& zone = perSocketData->zone;
                    groupContainer->Login(perSocketData->name, dara::RosterString(zone) ? zone : "");
                    SubscribeStandardTopics(ws);
                    FlushRosters(app);
                    std::cout << TimeStamp() << "Log: " << remoteAddressIPV4
                              << " Client " << perSocketData->name
                              << " connected with groupid:" << perSocketData->groupId
                              << " guildId:" << (perSocketData->guildId.empty() ? "none" : perSocketData->guildId)
                              << std::endl;
                } else {
                    std::cout << TimeStamp() << "[AUTH REJECTED] ip=" << remoteAddressIPV4
                              << " reason=" << failureReason << std::endl;
                    ws->end(1008, "Authentication failed");
                }
                return;
            }
            if(perSocketData->connected==false){
                // get remote address
                std::string_view remoteAddress = ws->getRemoteAddressAsText();
                std::string remoteAddressIPV4= ConvertMappedIPv6ToIPv4(std::string(remoteAddress));
                std::cout << TimeStamp() <<"ERROR: "<< remoteAddressIPV4<< " [AUTH REQUIRED] Message ignored: WebSocket is open but login has not succeeded; send connect:name=<characterName>;zone=<zone>;group=;pass=<JWT> first"<< std::endl;
                return;
            }

            if (msg.rfind("subscribe:", 0) == 0) {
                HandleSubscribeMessage(ws, msg);
                DumpTopicSubscription(perSocketData);
                return;
            }

            if (msg.rfind("unsubscribe:", 0) == 0) {
                if (dara::IsProtectedTopic(msg.substr(12))) return;
                RemoveTopicSubscription(ws, perSocketData, msg.substr(12));
                DumpTopicSubscription(perSocketData);
                return;
            }

            // Optional: handle publishing
            if (msg.rfind("publish:", 0) == 0) {
                auto sep = msg.find(':', 8);
                if (sep != std::string::npos) {
                    std::string topic = msg.substr(8, sep - 8);
                    if (dara::IsProtectedTopic(topic) || ChatCmdTypeFromString(topic) != EChatCmdType::None) return;
                    // old version: std::string payload = msg.substr(sep + 1);
                    std::string payload = msg.substr(8);
                    //payload=topic+":"+perSocketData->name + ":" + msg;
                    app->publish(topic, payload, opCode);
                    if(DEBUGLEVEL>9){
                        std::cout << "Message Publish   : " << topic << " : " << payload << std::endl;
                    }
                }
                return;
            }

            FDaraChatMsg ChatMsg;
            std::string parseError;
            if (!chatLibrary->TryParseMessage(msg, ChatMsg, parseError)) return;
            // Never trust the sender field supplied by the client.
            ChatMsg.Sender = perSocketData->name;
            if (HandleRoster(app, ws, ChatMsg)) return;
            if (dara::IsAdminQuery(ChatMsg.Type) || ChatMsg.Type == EChatCmdType::AdminInfo ||
                    ChatMsg.Type == EChatCmdType::AdminError) {
                const auto reply = dara::AnswerAdminQuery(ChatMsg, perSocketData->isAdmin &&
                    std::chrono::system_clock::now() < perSocketData->adminExpiresAt, CollectAdminSnapshot);
                ws->send(reply.Serialize(), uWS::OpCode::TEXT);
                return;
            }

            if (ChatMsg.Type == EChatCmdType::Guild) {
                const std::string topic = dara::GuildTopic(perSocketData->guildId);
                if (topic.empty()) return;
                // The signed login claim selects the guild, never the recipient.
                ChatMsg.Recipient = perSocketData->guildId;
                app->publish(topic, ChatMsg.Serialize(), opCode);
                return;
            }
            if (ChatMsg.Type == EChatCmdType::Channel) {
                if (dara::IsProtectedTopic(ChatMsg.Recipient)) return;
                app->publish(ChatMsg.Recipient, ChatMsg.Serialize(), opCode);
                std::cout << TimeStamp() << "Sending World: " << "World : " << ChatMsg.Serialize() << std::endl;
                return;
            }
            if (ChatMsg.Type == EChatCmdType::Zone) {
                std::string topic="zone_"+perSocketData->zone;
                app->publish(topic,ChatMsg.Serialize(), opCode);
                std::cout << TimeStamp() << "Sending Zone: " << topic << " : " << ChatMsg.Serialize() << std::endl;
                return;
            }
            if (ChatMsg.Type == EChatCmdType::Group) {
                if(perSocketData->groupId.empty()){
                    std::cout << TimeStamp() << "Trying to send Group message with no group yet: " << ChatMsg.Sender << std::endl;
                    return;
                }
                std::string topic=perSocketData->groupId;
                app->publish(topic, ChatMsg.Serialize(), opCode);
                std::cout << TimeStamp() << "Sending Group: " << topic << " : " << ChatMsg.Serialize() << std::endl;
                return;
            }
            if (ChatMsg.Type == EChatCmdType::Tell) {
                if(ChatMsg.Message.rfind("DEBUG", 0) == 0){
                    if (!perSocketData->isAdmin || std::chrono::system_clock::now() >= perSocketData->adminExpiresAt) {
                        ws->send(dara::AdminError(perSocketData->name, "Forbidden",
                            "Administrator access required").Serialize(), uWS::OpCode::TEXT);
                        return;
                    }
                    std::cout << TimeStamp() << "DEBUG: Messages received: " << std::to_string(messageCount) << std::endl;
                    groupContainer->DumpGroups();
                    groupContainer->DumpInvites();
                    DumpTopicSubscription(perSocketData);
                    return;
                }
                std::string topic="tell_"+ToLower(ChatMsg.Recipient);
                app->publish(topic, ChatMsg.Serialize(), opCode);
                std::cout << "Sending Tell: " << topic << " : " << ChatMsg.Serialize() << std::endl;
                return;
            }


            if (ChatMsg.Type == EChatCmdType::GroupInvite) {
                if (perSocketData->groupId.empty()) {
                    groupContainer->GroupStartGroup(ChatMsg.Sender);
                    FlushRosters(app, false);
                }
                if (groupContainer->GroupInvite(ChatMsg.Recipient, ChatMsg.Sender).errorCode != 1) return;
                groupContainer->RemoveOldInvites();
                groupContainer->AddInvite(ChatMsg.Sender, ChatMsg.Recipient);
                app->publish("tell_" + ToLower(ChatMsg.Recipient), ChatMsg.Serialize(), opCode);
                return;
            }
            if (ChatMsg.Type == EChatCmdType::GroupJoin) {
                const auto& leader = ChatMsg.Recipient;
                const auto& name = ChatMsg.Sender;
                groupContainer->RemoveOldInvites();
                if (!groupContainer->CheckHasInvited(leader, name)) return;
                auto dest = groupContainer->GetGroupInfo(leader);
                auto src = groupContainer->GetGroupInfo(name);
                if (!dest.isLeader || dest.memberCount >= 6 || src.memberCount > 1 ||
                    src.groupId == dest.groupId) return;
                if (src.memberCount == 1) groupContainer->GroupDisband(name);
                groupContainer->GroupJoin(name, leader);
                groupContainer->RemoveInvite(leader, name);
                FlushRosters(app);
                return;
            }
            if (ChatMsg.Type == EChatCmdType::GroupDisband) {
                auto old = perSocketData->groupId;
                if (old.empty()) return;
                groupContainer->GroupDisband(ChatMsg.Sender);
                FlushRosters(app, true, ChatMsg.Sender, old);
                return;
            }
            if(ChatMsg.Type == EChatCmdType::Alive){
                GroupMember member;
                member.name=ChatMsg.Sender;
                member.zone=perSocketData->zone;
                member.health=ChatMsg.Message;
                std::cout << TimeStamp() << "Alive: " << member.name << ":" << member.zone << ":" << member.health << std::endl;
                groupContainer->AliveMsg(member);

                FDaraChatMsg msg;

                msg.Type = EChatCmdType::AliveInfo;
                msg.Sender=ChatMsg.Sender;
                msg.Recipient = "";
                msg.Message= member.zone + ";"+ ChatMsg.Message;
                auto topic = perSocketData->raidId.empty() ? perSocketData->groupId : perSocketData->raidId;
                if (!topic.empty()) app->publish(topic, msg.Serialize(), opCode);
                std::cout << TimeStamp() << "Sending AliveInfo: " << topic << ":" << msg.Serialize() << std::endl;
                return;
            }

            std::cout << TimeStamp() << "ERROR: Why are we here? Should never come to here" << msg << std::endl;
            //ChatMessage chatMsg=chatLibrary->ParseChatMessage(msg);
            //std::cout << TimeStamp() << "GroupInvite: " << chatMsg.sender << " Inviting " << chatMsg.receiver << " to group " << chatMsg.message << std::endl;
        },
        .drain = [](auto */*ws*/) {
            /* Check ws->getBufferedAmount() here */
            //std::cout << "drain" << std::endl;
        },
        .ping = [](auto */*ws*/, std::string_view ) {
            /* Not implemented yet */
        },
        .pong = [](auto */*ws*/, std::string_view ) {
            /* Not implemented yet */
        },
        .close = [&app](auto *ws, int /*code*/, std::string_view /*message*/) {
            auto* data = ws->getUserData();
            if (!data->connected) return;
            auto it = activeSessions.find(data->name);
            if (it == activeSessions.end() || it->second != ws) return;
            activeSessions.erase(it);
            groupContainer->SetMemberOnline(data->name, false);
            FlushRosters(app);
        }
    }).listen(Setting("DARA_CHAT_BIND", ""), port, [&](auto *listen_s) {
        if (listen_s) {
            listening = true;
            std::cout << TimeStamp() << "Listening on WSS port " << port << std::endl;
            //listen_socket = listen_s;
        }
    });

    if (!listening) {
        std::cerr << "TLS startup failed: cannot listen on configured port; check whether another process already owns the port." << std::endl;
        delete app;
        delete groupContainer;
        delete chatLibrary;
        return 1;
    }
    app->run();
    us_timer_close(timer);
    service.reset();

    delete app;

    uWS::Loop::get()->free();
}
