# Linux raid staging

1. Use an isolated staging host. Build TLS-enabled uSockets with
   `make -C uWebSockets/uSockets WITH_OPENSSL=1` if needed. Run
   `make -B uDaraChatServer`, `make test`, `make test-controller`,
   `make test-bot-transport` and `make test-raid-local`.
   [Local test dependencies](GROUP_TEST_CONTROLLER.md#local-v2-raid-acceptance)
   include Python websocket-client. The Makefile uses `-march=native`.
   Rebuild on the target if its CPU or system libraries differ.
2. Keep the prior chat and Unreal builds together for rollback. Configure
   `DARA_CHAT_BIND` to the staging interface, `DARA_CHAT_PORT` (default 9020),
   `DARA_CHAT_TLS_KEY` and `DARA_CHAT_TLS_CHAIN` with paths to the private key
   and full chain. The default certificate paths remain unchanged. Supply
   the existing staging `DARA_CHAT_JWT_SECRET` from the service secret store.
3. Place a dedicated, high-entropy key in
   `../secrets/DARA_ROSTER_JWT_SECRET` beside the repository. Keep the
   executable at the repository root. Chat resolves this file relative to
   the executable and reads it directly at startup. No roster key environment
   variable is required. Restrict file access to the service account. Use one
   raw UTF-8 line of at least 32 bytes. One final LF or CRLF is removed,
   spaces are preserved and no base64 decoding is performed. Provision the
   same bytes to the trusted server signer only. Never reuse chat or other
   service keys. Remove the old static token. Restart after rotation.
   Missing, unreadable, malformed, short or chat-identical keys disable the
   private listener with a diagnostic while WSS stays available.
   Run `./uDaraChatServer` under the staging service account. HTTPS uses
   the same certificate on 127.0.0.1 and `DARA_ROSTER_PORT` (default 9021).
   Keep this route off the public WSS proxy.
4. For remote zones, use a private TLS tunnel or restricted reverse proxy
   allowing only trusted game servers. Validate the certificate chain and
   hostname on every TLS hop, including the loopback upstream using its
   certificate DNS name. Disable caching, redirects and credential logging.
   Set `DARA_ROSTER_URL` to the full matching HTTPS URL ending in
   `/v2/rosters` on trusted dedicated or developer-run listen servers only.
   Never package credentials with clients or public listen servers.
5. Send the [roster JWT](../INTERFACE.md#private-membership-lookup) in
   the Authorization header. Synchronize clocks. Check repeated requests
   with one 300-second JWT and Unreal renewal after 270 seconds. Expect
   401 at expiry and 403 for a valid identity lacking the roster role.
   Never log keys, tokens or authorization headers.
6. On Unreal, run the Dara.Raid, Dara.HUD.Group and Dara.Chat.Protocol
   automation filters. Follow [RaidSystem.md](RaidSystem.md#unreal-acceptance)
   across two zones and a trusted listen server. Check cache clearing on
   failure, cross-zone health, mixed versions, reconnects and UI transitions.
   Treat membership as unverified on a cache miss. The zone in a snapshot is
   display data supplied at login.

There is no database migration. Restarting clears groups, raids, tickets,
revisions and character ID mappings. Reconnect, sync and regroup. For rollback,
stop the staging process, disable the private route, withdraw the roster key
and restore the matched prior chat and Unreal versions. Start a fresh session
and repeat legacy group and guild checks.
