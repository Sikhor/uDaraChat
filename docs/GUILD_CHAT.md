# Guild chat: game server and Unreal client integration

Guild membership is supplied by the trusted JWT issuer. The chat server does not
look up guild membership in the game database. Only the signed `guildId` claim
selects the character's guild; a guild field in the connect message or a recipient
in a chat message cannot select another guild.

## 1. Update the game server's token creation

Add an optional **string** claim named `guildId` when issuing the existing HS256
chat JWT. Get the ID from your authoritative guild membership data, not from an
unverified client request. Example payload:

```json
{
  "iss": "dara-game-server",
  "aud": "dara-chat",
  "characterName": "Alice",
  "guildId": "42",
  "iat": 1795000000,
  "exp": 1795003600
}
```

The timestamps above are illustrative; generate current Unix seconds at issuance.
Existing `roles` and other game claims can remain. Do not change the issuer,
audience, signing algorithm or signing secret.

For Unreal C++ JSON payload construction, the added field would be:

```cpp
// GuildId must come from the server's authoritative character data.
Payload->SetStringField(TEXT("guildId"), GuildId);
```

Use your existing createToken code to sign that payload. If the database stores a
numeric guild ID, convert it to a decimal string. IDs are case-sensitive, up to
128 characters, using ASCII letters, digits, `_` or `-`; UUIDs are supported.
Use a stable ID, not the guild display name. Do not prepend the internal topic
prefix `guild_`. Missing or empty `guildId` means no guild. Null, numeric, boolean,
invalid or oversized values cause login rejection. Older tokens without the claim
continue to work for existing chat features.

## 2. Keep the existing WebSocket login

Connect to `wss://gameinfo.daraempire.com:9020/` and send the usual login:

```text
connect:name=Alice;zone=Dungeon;group=;pass=<JWT>
```

No new connect parameter or manual subscription is required. After verifying the
JWT, the server stores the guild ID on the connection and subscribes it to the
private topic `guild_42`. Multiple online characters with the same signed guild ID
receive the guild's messages. Characters with no guild are not subscribed.

## 3. Add the Guild message type to the client

The current wire protocol is **Type:Sender:Recipient:Message**, with three header
colons. Add `Guild` to the Unreal client's string-to-enum and enum-to-string maps,
message dispatch and chat UI channel selector.

Send:

```text
Guild:Alice::Hello guild!
```

With a shared message structure, set Type to Guild, Sender to the character name,
Recipient to empty, and Message to the text. The server replaces Sender with the
authenticated character name and ignores the supplied Recipient when selecting
the guild. Characters without a verified guild ID cannot send guild messages.

Members of guild 42 receive:

```text
Guild:Alice:42:Hello guild!
```

Display the sender and text in the Guild tab. Recipient contains the canonical
guild ID. Split only the first three colons so message text can contain colons.
Messages are live broadcasts with no history or offline delivery. The sender also
receives the broadcast if subscribed, so avoid rendering both an optimistic local
echo and the server message without deduplication.

This protocol uses the string `Guild`, not a numeric enum value. Existing enum
values were preserved; the new enum member was appended before None.

## 4. Guild membership changes

Guild membership is fixed for the lifetime of this WebSocket connection. After
joining, leaving, or switching guilds, obtain a freshly issued JWT and open a new
WebSocket with it. Reauthentication on an existing socket is rejected. The server
replaces the previous connection for the same character name.

There is no trusted backend notification or token revocation mechanism in this
change. Old signed tokens remain usable until their login expiry, and established
connections retain their original membership after token expiry. An authoritative
kick therefore needs a later backend-driven disconnect/subscription update and,
for immediate prevention of reconnection, a revocation or membership-version check.
Do not treat client-requested reconnects alone as immediate guild revocation.

## Routing protection

Clients cannot manually subscribe or unsubscribe to `guild_` topics. Generic
`Channel` messages and legacy `publish:` messages cannot publish to `guild_`,
`group_`, `tell_` or `zone_` topics. Use the dedicated message types for those
routes. Public World and custom channel messaging continue to work.

## Local token generation and checks

The standalone TokenGenerator accepts the optional guild flag:

```sh
../TokenGenerator/token_generator.py 'your-signing-secret' Alice 1 --guild-id 42
```

Its Python function also accepts `guild_id="42"` as an optional keyword argument.
Existing calls without this argument still work. The bot controller continues to
generate guildless tokens by default.

Build and run the tests:

```sh
make all test
make -C ../TokenGenerator test
```

For a live integration test, issue tokens to Alice and Bob for guild 42, Carol for
guild 99, and Dave without a guild. Alice's Guild message should reach Alice and
Bob only. Verify that Channel/publish attempts targeting `guild_99` and direct
`subscribe:guild_99` requests do not grant access. Then reconnect Alice with a fresh
guild-99 token and verify she receives guild 99 rather than guild 42 messages.
