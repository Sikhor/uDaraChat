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
3. Provision a separate high-entropy `DARA_ROSTER_TOKEN` to chat and trusted
   game servers only. Never reuse JWT, admin or bot credentials. Omission
   disables the private listener. Run `./uDaraChatServer` under the staging
   service account. HTTPS uses the same certificate on 127.0.0.1 and
   `DARA_ROSTER_PORT` (default 9021). Keep this route off the public WSS proxy.
4. For remote zones, use a private TLS tunnel or restricted reverse proxy
   allowing only trusted game servers. Validate the certificate chain and
   hostname on every TLS hop, including the loopback upstream using its
   certificate DNS name. Disable caching, redirects and credential logging.
   Set `DARA_ROSTER_URL` to the full matching HTTPS URL ending in
   `/v2/rosters` on trusted dedicated or developer-run listen servers only.
   Never package credentials with clients or public listen servers.
5. On Unreal, run the Dara.Raid, Dara.HUD.Group and Dara.Chat.Protocol
   automation filters. Follow [RaidSystem.md](RaidSystem.md#unreal-acceptance)
   across two zones and a trusted listen server. Check cache clearing on
   failure, cross-zone health, mixed versions, reconnects and UI transitions.
   Treat membership as unverified on a cache miss. The zone in a snapshot is
   display data supplied at login.

There is no database migration. Restarting clears groups, raids, tickets,
revisions and character ID mappings. Reconnect, sync and regroup. For rollback,
stop the staging process, disable the private route, withdraw the service token
and restore the matched prior chat and Unreal versions. Start a fresh session
and repeat legacy group and guild checks.
