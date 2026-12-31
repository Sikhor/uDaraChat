#pragma once
#include <jwt-cpp/jwt.h>
#include <openssl/crypto.h>
#include <filesystem>
#include <fstream>
#include <string_view>
#include <ctime>
#include "App.h"

namespace dara {
// The Linux build places the executable at the repository root.
inline std::string LoadRosterKey(const std::string& chatKey) {
    namespace fs = std::filesystem;
    std::error_code error;
    auto executable = fs::canonical("/proc/self/exe", error);
    if (error) return {};
    auto file = executable.parent_path().parent_path() / "secrets" / "DARA_ROSTER_JWT_SECRET";
    if (!fs::is_regular_file(file, error)) return {};
    std::ifstream input(file, std::ios::binary);
    std::string key;
    // Read through EOF, rejecting NULs and any additional lines.
    std::getline(input, key, '\0');
    if (!input.eof() || input.bad()) return {};
    if (key.ends_with('\n')) {
        key.pop_back();
        if (key.ends_with('\r')) key.pop_back();
    }
    if (key.size() < 32 || key == chatKey || key.find_first_of("\r\n") != std::string::npos ||
        !uWS::protocol::isValidUtf8(reinterpret_cast<unsigned char*>(key.data()), key.size()))
        return {};
    return key;
}

// Require a complete UTF-8 JSON document in each signed segment. The default
// picojson string overload accepts trailing data after the first object.
struct RosterJson : jwt::traits::kazuho_picojson {
    static bool parse(picojson::value& value, std::string text) {
        if (!uWS::protocol::isValidUtf8(reinterpret_cast<unsigned char*>(text.data()), text.size())) return false;
        std::string error;
        auto end = picojson::parse(value, text.begin(), text.end(), &error);
        return error.empty() && value.is<picojson::object>() &&
               text.find_first_not_of(" \t\r\n", static_cast<size_t>(end - text.begin())) == text.npos;
    }
};

enum class RosterAuth { Invalid, Forbidden, Allowed };

inline RosterAuth VerifyRoster(std::string_view auth, const std::string& key,
                               std::time_t now = std::time(nullptr)) try {
    constexpr auto invalid = RosterAuth::Invalid;
    if (key.size() < 32 || !auth.starts_with("Bearer ")) return invalid;
    auth.remove_prefix(7);
    auto split = auth.rfind('.');
    if (split == auth.npos || auth.find('.') == split || auth.find('.', auth.find('.') + 1) != split ||
        auth.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.") != auth.npos)
        return invalid;

    // Authenticate the compact bytes before parsing untrusted JSON.
    std::error_code error;
    auto mac = jwt::algorithm::hs256{key}.sign(std::string(auth.substr(0, split)), error);
    if (error) return invalid;
    using url = jwt::alphabet::base64url;
    auto signature = jwt::base::trim<url>(jwt::base::encode<url>(mac));
    auto supplied = auth.substr(split + 1);
    if (signature.size() != supplied.size() ||
        CRYPTO_memcmp(signature.data(), supplied.data(), signature.size())) return invalid;

    auto token = jwt::decode<RosterJson>(std::string(auth));
    if (token.get_algorithm() != "HS256" || token.has_header_claim("crit") ||
        token.get_issuer() != "dara-server-auth" || !token.get_audience().count("dara-chat-roster") ||
        token.get_subject().find_first_not_of(" \t\r\n\v\f") == std::string::npos ||
        token.get_payload_claim("tokenType").as_string() != "game_server") return invalid;

    auto iat = token.get_payload_claim("iat").as_integer();
    auto exp = token.get_payload_claim("exp").as_integer();
    if (iat < 0 || exp <= iat || exp - iat > 300 || exp <= now || iat > now + 30 ||
        (token.has_payload_claim("nbf") && token.get_payload_claim("nbf").as_integer() > now))
        return invalid;

    if (!token.has_payload_claim("roles")) return RosterAuth::Forbidden;
    bool allowed = false;
    for (const auto& role : token.get_payload_claim("roles").as_array()) {
        if (!role.is<std::string>()) return invalid;
        if (role.get<std::string>() == "roster_game_server") allowed = true;
    }
    return allowed ? RosterAuth::Allowed : RosterAuth::Forbidden;
} catch (const std::exception&) {
    return RosterAuth::Invalid;
}
} // namespace dara
