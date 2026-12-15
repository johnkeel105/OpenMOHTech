# Pacific Assault Internet master, buddies/stats, pure `.rez`

No EA/GameSpy account or login is involved in any of this.

## Internet master query (`code/client/cl_pa_master.cpp`)

GameSpy-style master protocol, as used by the Allied Assault browser
(`code/gamespy/gserverlist.c`) but pointed by PA cvars:

| Cvar | Default | Meaning |
|---|---|---|
| `pa_master_enabled` | `1` | `0` = LAN/bookmarks only |
| `pa_master_host` | `master.333networks.com` | master host |
| `pa_master_port` | `28900` | GameSpy list (TCP) port. The old placeholder default `27900` (heartbeat port) is migrated once. |
| `pa_master_gamename` | `mohpa` | gamename asked for |
| `pa_master_engine` | *(gamename)* | validate gamename |
| `pa_master_secret` | *(empty)* | 6-char GameSpy secret for `mohpa`; not registered anywhere yet |
| `pa_master_enctype` | `-1` | `-1` auto (2 with secret, else plain 0), `0`, or `2` |
| `pa_master_timeout` | `8000` | overall budget, ms |

Flow: TCP connect → `\secure\` challenge → `\validate\` +
`\list\cmp\gamename\mohpa\` → server list (enctype-2 encrypted
6-byte ip/port records, or plain `\ip\ip:port` text / bare records)
→ UDP `\status\` query to each server's query port for
hostname/map/players/`hostport` (join address). Results merge into
the Find Game list with source `Internet`, deduplicated against LAN.

Commands: `pa_browser_refresh` (LAN + Internet, unless the filter
hides Internet), `pa_master_refresh`, `pa_master_status`.

Failure is graceful and honest: DNS failure, refused/blocked
connection, rejected validate, unknown gamename, empty list and
timeout all end in a status line (`pa_browser_status` /
`pa_master_status`) with an empty Internet list. Servers that do
not answer the UDP query stay listed as `(no reply)`. No results
are ever invented. Note 333networks does not serve `mohpa` yet, so
the default master is expected to report no servers until a
community master registers it (then set `pa_master_secret`).

## Buddy list / local stats (`code/client/cl_pa_social.cpp`)

Local backend for the Community screen, persisted to
`pa_social.cfg` in the home config dir (whitelist-parsed, never
exec'd):

```
buddy "Call Sign" "host:port"
ignore "Call Sign"
stat kills 12
```

Stats keys: `games wins losses kills deaths shots hits headshots`,
mirrored to `pa_stat_<key>` cvars. Commands: `pa_buddy_add/remove/
list/join`, `pa_ignore_add/remove`, `pa_stat_add`, `pa_stats`, plus
the retail screen commands `findBuddy`, `findBuddyCancel`,
`addBuddyByHighlight`, `removePersonFromListQuery`,
`addPersonToIgnoreListQuery`, `sendMessage`, `joinbuddy` and the
`BuddyList`/`ChatBuffer` widgets. There is no presence or chat
service: buddies are a local address book (Join connects to the
stored address) and `sendMessage` echoes locally, labelled as such.

## Pure server / autodownload knows `.rez`

Loaded/referenced pack names sent to clients now carry their archive
extension (`.rez` Pacific Assault, `.pk3` Allied Assault;
extensionless names from older servers still mean `.pk3`).
`FS_ComparePaks` therefore requests e.g. `main/mymod.rez` instead of
inventing `mymod.pk3`, checksum-renamed local copies keep the
extension, and the server download handler accepts referenced
`.rez` files. Retail packs are never autodownloaded or served:
AA `pak0`–`pak4.pk3` and PA `pak0`–`pak10.rez` are protected in
`FS_idPak` on both sides.
