# Dara raids

## Unreal usage

The existing GroupWidget uses native C++ rows. Open its ... menu or enter
`/raidcreate` while solo or leading a group. Use `/raidinvite Name` or
`/raidgroup LeaderName`. In a raid, `/invite Name` uses the individual raid
invite path. Use `/g text` for the subgroup, `/raid text` for all four groups,
`/rw text` for warnings, and `/r text` for reply. `/disband` leaves individually.
Full disband is a separate leader action.

Right-click a member for management or tells. Drag onto an empty slot to move,
or an occupied slot to swap. The client waits for a new snapshot. Click selects
a locally resolved actor as the group's target candidate. Combat abilities
must independently validate targets. Compact mode shows your group and the
average known health percentage for each group. Unknown readings are omitted.
Normal and raid positions use separate settings keys. The two raid layouts
are fixed sizes and the expanded layout is saved with the raid window settings.

The display uses UDaraGroupComponent and its local display snapshot. Use
UDaraRosterSubsystem::FindVerified on the server with a server-established
character name, then GroupFor with the returned member ID. IsSameGroup and
IsSameRaid on the subsystem accept canonical names. The subsystem caches a
shared immutable snapshot for up to five seconds. Re-query before each decision.
A cache miss means unverified. Never fall back to MyGroupId, a client request,
the legacy RPC or the UI. Do not rely on cached data for decisions requiring an
atomic current revision. Normal player pets do not occupy slots. A simulation
companion is a reserved data type only. No spawning or reward rules are included.

## Linux handoff

Reviewed sikhor/uDaraChat main at a6f1df05dca946818a9343337a14cdc625efc322.
Give the Linux developer the following prompts in order, keeping this file
available as the shared contract. No Linux changes have been deployed by Unreal.

### Prompt 1. Extend the in-memory group model

> In sikhor/uDaraChat read INTERFACE.md, GroupContainer.h/.cpp, ChatLibrary.h/.cpp,
> uDaraChatServer.cpp, docs/GROUP_TEST_CONTROLLER.md and the current tests.
> Confirm changes since a6f1df0. Implement v2 in C++ alongside the current
> six-member GroupContainer. Retain the existing source of group membership,
> UUID group topics and invitations. Add a raid aggregate referencing up to
> four groups. Store stable zero-based group and member positions, leader and
> assistant IDs, online state and a monotonic revision. Never use JWT sub as
> the character identifier. It is currently 0 for everyone. Use the existing
> authenticated characterName as a lookup key and assign an opaque stable
> string ID per canonical character across moves, exits and reconnects. Prefer
> the authoritative character ID if available. Document lifetime if using an
> in-memory ID registry. Reserve SimulationCompanion for trusted future use.
> No fake logins or client-supplied identity. Keep current restart semantics.
>
> Process each change atomically on the owner event loop. One group per member,
> one raid per group. Include offline slots in capacity. Preserve the existing
> group ID and positions when converting to raid, or create a solo raid.
> Accept whole groups only into empty subgroups with their original leader
> and membership. Bind single-use expiring 30-second tickets to inviter,
> invitee, invitation kind, originating raid and invited group composition.
> Revalidate authority, current membership and capacity on acceptance.
> Reject stale requests with a fresh snapshot and error. The leader manages
> all groups and assigns assistants or transfers leadership. Assistants can
> invite, move, promote subgroup leaders and remove ordinary members. Protect
> the leader and other assistants on both sides of swaps. Group leaders can
> invite into their own subgroup. Fill the first available slot for general
> invites. Allow moving to an empty group, swapping across groups and moving
> within a group. Keep exactly one leader per occupied group. Handle leader
> departure deterministically. Remove empty groups. Detach preserves a group.
> Raid disband preserves all subgroups, conversion requires one occupied group.
> Leaving is individual. In ordinary groups support leader transfer, removal
> and explicit dissolution. For raid disconnects retain the slot through a
> configurable grace period, then reassign leadership and free expired slots.
> Protect reconnects from a late close of the old socket. Add unit tests for
> every transition and invalid operation before routing messages.

### Prompt 2. Wire up authenticated WebSockets

> Implement the following exact v2 contract in ChatLibrary and uDaraChatServer.
> Keep connect/JWT unchanged. Use the existing Type:Sender:Recipient:Message
> envelope, split only the first three colons, and replace sender with the
> authenticated socket identity. RosterSync after connect opts a socket into v2.
> Immediately send a complete RosterInfo, including Solo when ungrouped.
> Send new snapshots to all affected v2 sockets after every change, including
> legacy group operations, reconnect, kick, departure and disband. A leaving
> player needs an explicit new state. Preserve v1 GroupInfo for legacy groups.
> Reject unsupported mixed-version raid membership explicitly. A legacy client
> must never bypass raid permissions via GroupInvite, GroupJoin or GroupDisband.
> Reserve raid_ topics like group_ topics in all subscribe, publish and Channel
> handlers. Migrate subscriptions and per-socket groupId atomically on moves,
> kicks, swaps and detach. Reject spoofed server notifications. Route Group
> only within the sender's subgroup, Raid to the raid and RaidWarning only
> from leaders/assistants to the raid, echoing once. Send text AliveInfo to
> raid members for remote vitals, deduplicating within the subgroup. Keep
> existing binary semantics. Do not bump roster revisions on each health tick.
> Update INTERFACE.md with examples and compatibility behavior.

#### Exact protocol for prompts 1 and 2

All management requests carry compact JSON with numeric Version 2 and
Revision equal to the last snapshot for that player. RosterSync omits Revision.
Use a globally increasing sequence for affected snapshots, including Solo,
to prevent a lower revision after changing raids. Accept the first snapshot
on a fresh authenticated socket as the new baseline. Subsequent revisions
must increase. Safe integer range is 1 through 9007199254740991.

| Type | Recipient | Additional JSON fields or body |
|---|---|---|
| RosterSync | empty | Version only |
| RaidCreate | empty | none |
| RaidInvite, RaidInviteGroup | target name | none. Deliver to target with inviter as sender and string InvitationId in JSON |
| RaidAccept, RaidDecline | empty | InvitationId |
| RaidMove | empty | CharacterId, Index 0..3, Slot 0..5. Swap if occupied |
| RaidKick | empty | CharacterId |
| RaidPromote | empty | CharacterId, Role of GroupLeader, Assistant, Member or RaidLeader |
| RaidDetachGroup | empty | Index |
| RaidLeave, RaidDisband, RaidConvert | empty | none |
| Raid, RaidWarning | empty | plain text |
| RosterError | empty | plain text from GroupAdmin sent only to requester |
| RosterInfo | empty | full snapshot from GroupAdmin |

```text
RosterSync:Alice::{"Version":2}
RosterInfo:GroupAdmin::{"Version":2,"Revision":11,"Mode":"Solo","RaidId":"","LeaderId":"","Groups":[]}
RaidCreate:Alice::{"Version":2,"Revision":11}
RosterInfo:GroupAdmin::{"Version":2,"Revision":12,"Mode":"Raid","RaidId":"raid_1","LeaderId":"p1","Groups":[{"Index":0,"GroupId":"g1","LeaderId":"p1","Members":[{"CharacterId":"p1","Name":"Alice","Zone":"Forest","Type":"Player","Slot":0,"Online":true,"Assistant":false}]}]}
RaidInvite:Alice:Bob:{"Version":2,"Revision":12}
RaidInvite:Alice:Bob:{"InvitationId":"invite_1"}
RaidAccept:Bob::{"Version":2,"Revision":10,"InvitationId":"invite_1"}
RaidMove:Alice::{"Version":2,"Revision":13,"CharacterId":"p2","Index":1,"Slot":0}
Raid:Alice::Ready?
RaidWarning:Alice::Pull in five
```

All snapshot fields shown are required. Strings are trimmed, colon-free and
at most 128 characters each. Use string IDs, integer positions, JSON booleans
and at most 32768 characters per snapshot. Only include occupied groups.
Group mode has exactly one group at Index 0 with its own LeaderId and empty
top-level RaidId and LeaderId. Solo has no groups. No assistants outside raids.

### Prompt 3. Add a private server membership endpoint

> Add an authenticated, read-only HTTPS POST endpoint /v2/rosters with a
> short-lived HS256 roster JWT as specified in INTERFACE.md.
> Restrict network access to trusted game servers and require TLS validation.
> Never distribute the token in clients, logs or builds. Do not reuse the JWT
> secret, bot tokens or admin credentials. Keep this route separate from the
> public socket. Read a coherent snapshot on the owning event loop. Accept
> {"Names":["Alice","Bob"]} from trusted servers, look up canonical names,
> return HTTP 200 and a top-level JSON array of unique full v2 snapshots.
> Include each relevant group or raid exactly once even when several requested
> names belong to it. Omit solo and missing names. Return [] when empty.
> Never duplicate a member across snapshots. Return 401 for invalid authentication,
> 403 for insufficient role and 400 for malformed requests. Avoid redirects and caching.
> Cap request sizes, bound response size to 4 MiB and fail explicitly rather
> than truncating. Add endpoint tests including empty results, mixed groups,
> concurrent transfers and authorization failures.

On a trusted dedicated or developer-run listen server only, provision
DARA_ROSTER_URL with the full HTTPS endpoint URL and configure the dedicated
roster JWT signer as described in RAID_STAGING.md. The Unreal world makes one
batch request every two seconds with a three-second timeout. No credentials
are required for the display. Public player-hosted listen servers must never
receive service credentials. Failed requests clear the cache.

### Prompt 4. Validate and stage

> Extend the existing tests and tools/group_test_controller.py for the v2
> protocol. Run make test, make test-controller and make test-bot-transport.
> Exercise real authenticated sockets locally with 24 players plus one
> overflow attempt, simultaneous acceptances for one free slot, stale or
> replayed invitations, spoofed senders, forbidden subscriptions, leader
> disconnect and rejoin, cross-zone transfer, ordered revisions and two
> independent raids. Verify old group and guild chat behavior, current
> subgroup isolation after swaps, warning permissions, complete snapshots
> for departed players and endpoint parity. Report commands, actual results,
> changed files, configuration, migration requirements and rollback steps.
> Provide a staging build for Unreal integration. Do not deploy to production.

## Unreal acceptance

Run the Dara.Raid, Dara.HUD.Group and Dara.Chat.Protocol automation filters.
Against the updated Linux staging build run two dedicated zones and repeat on
a trusted listen server. Verify leader and assistant UI, rejection messages,
four groups of six, whole-group invites, compact and grid layouts, cross-zone
health, late login, reconnect after a server restart, swaps and detach. Confirm
server cache misses with no credentials, service downtime and unknown names.
Verify that making up a legacy group ID never grants membership. Confirm no
second group window appears when switching modes. Keep both services on
compatible versions when rolling back. In-memory sessions may need regrouping.
