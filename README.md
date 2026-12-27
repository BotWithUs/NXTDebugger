# NXTDebugger

A standalone Win32 observer for the BotWithUs agent wire surface.

NXTDebugger attaches to a running game client that has the BotWithUs agent
loaded, reads the shared-memory snapshot and event ring the agent publishes,
and renders them live — entities, interfaces, inventory, variables, script
context, and the raw event tail. It is an **observer**: it decodes what the
agent publishes, issues query RPCs, and never acts in the game on its own.

Three parts of the window can do more than read, and only when you turn them on
or use them:

- the **Layers** and **Debug Draw** panels draw on the agent's in-game overlay.
  Layers touches only its own draws, but the layers you enable are saved and
  draw again on the next attach. Debug Draw drives every `debug_draw_*` and
  `highlight_*` method by hand, including clearing the whole store and turning
  drawing off for everyone;
- the **Session** panel has a button that calls `trigger_token_refresh`;
- the **RPC console** panel sends whatever method you pick, `queue_action`
  included. It is the one place that can act in the game.

The control pipe reaches none of these except Layers.

## The `wire/` directory is the contract

`wire/` is the published schema — the normative description of the protocol.
The code files are vendored byte-for-byte from the agent that produces them;
`PROTOCOL.md` is maintained here and checked against them:

| path | what it is |
|---|---|
| `wire/PROTOCOL.md` | normative prose + the absolute offsets a consumer binds against |
| `wire/ipc/SharedLayout.h` | the snapshot struct |
| `wire/ipc/Events.h` | event discriminators and body structs |
| `wire/ipc/WireCategory.h` | category enum |
| `wire/rpc/Methods.inc` | the RPC method names the agent registers |
| `wire/rpc/MsgPack.{h,cpp}` | the RPC codec |

**You do not need the agent's source to build this repo, or to write your own
consumer.** `wire/PROTOCOL.md` is written to be sufficient on its own, and its
names, offsets and sizes are machine-checked (see below); its prose is not.
The current protocol is **v25**; the pin lives in `src/attach/Session.h` and a
mismatched agent is refused at attach time rather than mis-decoded.

## Two gates keep the documentation honest

A document that drifts from the code is worse than no document, because green
reads as verified. Two checks run automatically:

1. **`tools/check_protocol_doc.ps1`** (configure time) compares RPC method
   names, event discriminators and event body structs between `PROTOCOL.md`
   and `wire/` (`rpc/Methods.inc`, `ipc/Events.h`) as **bidirectional set equality** — documented-but-absent
   fails just as loudly as present-but-undocumented. Every comparison refuses
   to pass on a suspiciously small parse, so a regex that silently matches
   nothing fails instead of vacuously passing.
2. **`src/wire/ProtocolDocPins.h`** (compile time) pins every absolute
   offset and size `PROTOCOL.md` prints to a real `offsetof`/`sizeof` — 205
   compile-time assertions in all.
   Change a layout without changing the document and the build stops.

Both work in a plain clone with no agent checkout, because both sides of every
comparison live in this repository.

If a checkout of the agent happens to sit next to this one, configure runs two
more: it diffs the vendored `wire/` files against the agent's and fails on
drift, and `tools/check_draw_caps.ps1` compares the drawing limits the Debug
Draw panel shows with the agent's own. An in-house forgotten sync is then a
build error rather than a wrong decode at runtime. Publicly there is no
sibling, both are skipped, and `wire/` is simply the schema.

## Build

Requirements: Windows 10/11 x64, Visual Studio 2022 (v143 toolset),
CMake 3.26+, Git, PowerShell.

```powershell
cmake -P cmkr.cmake
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release
```

The binary lands in `build/Release/nxt_debugger.exe`, with `resources/` copied
beside it. Dear ImGui and FreeType are fetched at configure time; there are no
other third-party dependencies.

The build is warning-clean under `/W4 /WX`. Run the tests with:

```powershell
ctest --test-dir build -C Release --output-on-failure
```

[cmkr](https://github.com/build-cpp/cmkr) generates `CMakeLists.txt` from
`cmake.toml` — edit `cmake.toml`, never `CMakeLists.txt`. The file is gitignored, so
a fresh checkout needs the `cmake -P cmkr.cmake` line above to create it.

### Name tables

`resources/gameval/*.json` map game ids to the game's own symbolic names, such
as component 1477:409 to `TOPLEVEL_V2__EMOTES_WINDOW`. They come from the live
RS3 cache (index 67; the bundled copy is version 1797009521). Ids can move when
the game updates an interface, and an old table then gives a **wrong** name, not
a missing one, so regenerate them after a game update:

1. Copy `js5-2.jcache` and `js5-67.jcache` out of the game's cache folder. Work
   on the copy, never on the live folder.
2. Dump the copy with `nxtcache-dumper` from NXTCacheLibrary, then convert the
   dump (Python 3, no packages needed):

   ```powershell
   nxtcache-dumper --type gameval --cache <copy> --out-dir <dump>
   nxtcache-dumper --type varbit --cache <copy> --out <varbits.json>
   python tools/update_gameval.py <dump> <varbits.json>
   ```

3. Build and run `ctest`. The `gameval` test loads every table the debugger
   uses and checks a few known names; if the game moved one of those, update
   the test.

The conversion step is needed: the cache stores player varbits inside the varp
table, and the debugger reads them as two files. `varbit.json` therefore names
player varbits only, not those of npcs, objects or clans.

## Usage

Start the debugger, pick the client process in the **Attach** panel, and the
session binds once the magic and protocol version verify. The Attach panel then
shows the attached pid and the agent's protocol version.

Every panel is in the **View** menu:

| panel | shows |
|---|---|
| Attach | candidate client processes, the current session |
| Player, Entities, Inventory | the local player and skills; NPCs, players, locations, ground items and projectiles; containers and per-item variables |
| Snapshot, Events, Log | frame counters, entity counts and the action history; the event ring; the debugger's own log |
| Interfaces | open interfaces, their component trees, and a cursor pick mode |
| Var Watcher | polled varps and varcs, and varbits from their change events |
| Cache lookup, Cache Browser, CS2 script | cache definitions, and the script disassembly corpus |
| RPC console, RPC tap, Script ctx | send a method by hand; the agent's stream of processed RPCs; script state, trace and annotations |
| Session | login token expiry and refresh history |
| Debug Draw | the agent's retained draw store, every connection's commands included |
| Layers | the in-game overlay layers, below |

### Layers (in-game overlay)

The **Layers** panel (View > Layers, or Overlay > Layers panel) draws game state
in the game itself, one toggle per layer: NPCs, Players, Self, Scene objects
(locs), Ground items, Projectiles, Spot anims (tiles), and Interfaces.

- **World layers** are entity highlights in the agent's own draw store, so the
  agent re-projects them in-process every tick and they track the camera
  exactly. Each layer has a colour, label fields, a max distance in tiles, a
  max count (nearest first, "showing N of M" when capped) and a filter (name
  substring, or an exact id).
- **Label fields** are ticked per layer: name, id, distance, coords, and for
  npcs / players / self also animation id, spot anim id (the first graphic
  playing on them), hp (npcs only: the snapshot has no player hp), combat
  level and target (who they face / follow: a name when the index names one
  entity, `#index` otherwise). Fields with no value this tick are left out.
  NPCs and players can be limited to those playing an animation. The old
  single `labels=` tokens (none / name / name_id / name_id_dist) still parse.
- **Projectiles** draw a box on the tile they land on and a line from where
  they were thrown, labelled `gfx <id> #<source> -> #<target>` by default
  (`tile` for a fixed endpoint). **Spot anims (tiles)** draw a box on each tile a world
  graphic plays on, labelled `spot <id>`; the snapshot carries none, so they
  come off the event feed (`kEventSpotAnim` start events, no end event) and
  each is shown for 2 s. Both are world-space rect / line / text commands on
  their own fast timer (150 ms by default, TTL five fast intervals and at
  least 750 ms), one batch per layer per refresh. Every layer is off by default.
- **Store budget.** Every layer together stays within 448 of the agent's 512
  retained commands (64 left for the host and scripts); past it the farthest
  draws are dropped first.
- **Traffic.** While a world layer is on, the debugger refreshes on a timer
  (600 ms by default) and sends only what changed: at most one
  `debug_draw_set_batch` and one `debug_draw_clear` per layer per refresh
  (per-entity mode, below, is the exception). Draws carry a TTL of five refresh
  intervals, held between 2 s and 60 s, so a debugger that dies leaves nothing
  behind for long.
- **Keys** are `dbg:<layer>:<identity>`. Unticking a layer clears exactly its
  keys; detach and exit clear all of them. The layers never use
  `debug_draw_clear_all`: the host and scripts share the overlay.
- **Labels** each take one of the agent's 64 text slots, shared with every
  connection, so labels are budgeted across all layers (40 by default, nearest
  first). Boxes need no slot. Everything on one tile (a loc at its footprint
  origin) shares one caption across layers - "Zezima | Goblin x3 | Bank booth",
  self, player, npc, ground, loc order, cut at 48 chars (configurable,
  24..120) with "... +N more" - and spends one label of the budget.
  Projectiles and spot anims merge among themselves and get what the other
  layers leave of the budget.
- **Multi-row labels** (off by default) put one row per thing on the tile
  instead, wrapped at field boundaries at the row width. They need an agent
  that draws `\n` as a line break, which `wire/PROTOCOL.md` does not promise;
  any other agent draws it as a glyph. Toggle with the panel checkbox or `label_rows=on|off`.
- **Locs** draw their real footprint: the debugger reads `sizeX`/`sizeY` from
  the cache loc definition (swapped for rotation 1 and 3) and sends it as
  `w`/`h`. With the cache closed, locs draw one tile.
- **Per-entity mode.** The debugger first tries entity entries in
  `debug_draw_set_batch`. `wire/PROTOCOL.md` section 4.4 does not allow them, so
  an agent that follows it refuses them as an unknown kind. The first such
  refusal switches the session to per-entity mode: NPCs, players and self go
  out as one `highlight_entity` call each, still only for adds and changes, at
  most 64 calls per refresh (the rest go out on the next one). The panel shows
  the mode ("agent: batch entities" / "agent: legacy, per-entity"); it is
  detected again after a reconnect or a Retry.
- **Locs and ground items need more than the documented protocol.** Its
  `highlight_entity` takes only an npc, a player or self. With such an agent
  these two layers draw nothing: each is tried once and latched off with "needs
  the newer agent DLL".
- An agent that refuses a layer's entries otherwise gets the layer latched off
  with the agent's own error, and no retries, until you re-tick it, press
  Retry, or reconnect.
- **Interfaces** is the existing transparent overlay window that paints the
  Interfaces panel's selected interface. It sits just above the game in
  z-order (never topmost), and shows only while there are boxes to paint and the
  game - or the debugger over a non-minimised game - is in front (untick "Only
  while the game is focused" to drop the second condition). The selected
  component's box is labelled; "Label every component" labels the rest where
  they are big enough. The Layers panel, not the overlay, says when there is
  nothing to draw.

Settings persist in `%LOCALAPPDATA%\NXTDebugger\imgui.ini` under
`[NXTDebugger][Layers]`, including which layers are on: an enabled layer draws
again on the next attach, even with the panel closed. A `--hidden` instance does
not load them and starts with every layer off.

### Command line

```
nxt_debugger.exe [--attach auto|<pid>] [--ctl] [--minimized | --hidden] [--cs2-dir <path>]
```

| flag | effect |
|---|---|
| `--attach auto` | attach to the single `rs2client` that publishes an agent snapshot (what the Attach panel does). With none or several it keeps retrying every 3 s, and `status` says why (`attach_status`). |
| `--attach <pid>` | attach to that client pid, retrying every 3 s until its agent appears. |
| `--ctl` | open the control pipe (below). Off by default. |
| `--minimized` | start minimized without taking focus. |
| `--hidden` (or `--no-window`) | no window at all; also neither loads nor saves the shared `imgui.ini`, so it cannot clobber an interactive instance's layout. Stop it with `nxtdbgctl quit`. |
| `--cs2-dir <path>` | the `cs2_asm` corpus the CS2 panel, `cs2` and `xref` read. Default: `GameVal Information\cs2_asm` next to this checkout. |

A bad flag exits with code 2 and prints to the parent console, not a message box.

## Control pipe

`--ctl` exposes everything the debugger sees to an automation client, with no
GUI involved. No command queues a game action, and `rpc` forwards only an
allowlist of query methods. The one thing it writes to the agent is the overlay
layers (`layers`), which only draw.

- **Pipes.** `\\.\pipe\nxtdebugger-ctl-<debugger pid>`, plus the alias
  `\\.\pipe\nxtdebugger-ctl`, which the first `--ctl` instance on the box owns.
  Both are local-only and ACL'd to the current user.
- **Wire.** Line-delimited JSON. The request is
  `{"cmd": "<name>", "req_id"?: any, ...args}` (or the args nested under
  `"args"`). The reply is one line: `{"ok": true, "req_id"?, "cmd", ...result}`
  or `{"ok": false, "req_id"?, "error": "..."}`.
- **Threading.** Requests are queued and answered on the UI thread, once per
  frame, because that thread owns the single synchronous `App::rpc`. A request
  therefore never races a panel's RPC. A minimized or hidden window still
  services the pipe at about 60 Hz.
- **Agent pipe slots.** The agent accepts a limited number of pipe connections.
  An attached debugger holds two of them, `App::rpc` and `App::tap`, exactly as
  the GUI does. Opening the RPC console panel takes a third. The control pipe
  adds none.

### nxtdbgctl.exe

`build/Release/nxtdbgctl.exe` is the client. It sends one request, prints the
reply line to stdout, and exits with 0 (ok), 1 (the debugger answered
`ok:false`), 2 (no debugger / pipe error) or 3 (usage).

```
nxtdbgctl [--pipe NAME | --pid DEBUGGER_PID] [--pretty] [--timeout MS] <cmd> [json | key=value ...]
nxtdbgctl changes|events --follow [--interval MS] [since=N] ['types=[...]']
nxtdbgctl --list                  # every nxtdebugger-ctl pipe on the box
```

Arguments are either one JSON object (`'{"iface": 1477}'`) or `key=value`
pairs. The value is parsed as JSON when it parses, else taken as a string, so
`varp=[1,2]` is a list and `name=COINS` is a string. The default pipe is
`$NXTDBGCTL_PIPE`, else the alias. Quote brackets and braces in Git Bash.

### Commands

The commands that read the agent (`scene`, `tree`, `comp`, `vars`, `rpc`) answer
`{"ok": false, "error": "not attached"}` when no session is bound. `vars` is not
a reliable test for a session: it asks the agent only when it has something to
read there. With no ids, or only varbits whose definition the cache cannot give
(for example because it is not open), it answers `ok: true` either way. Use
`attached` in `status` instead. The remaining commands, `gameval`, `cache`, `cs2`
and `xref` among them, work without a client.

| command | arguments | returns |
|---|---|---|
| `status` | none | `attached`, `pid`, `debugger_pid`, `protocol_version` (the agent's) and `debugger_protocol`, `attach_pending` / `attach_status` / `attach_error`. When attached it adds `game_state`, `server_tick`, `game_cycle`, `publish_seq`, `root_iface`, `player` (`tile_x`, `tile_y`, `plane`, `animation`, ...; `null` unless the frame has a local player: game state 30 and own index >= 0) and `open_ifaces` (`[{id, name}]`). Also `rpc` connection state, `logs` heads and drops, `cache_open`, and the `ctl` pipe names. |
| `scene` | none | one snapshot frame for fight logging: `server_tick`, `game_cycle`, `self` (position, `anim`, `spot_anim`, `target`, boosted `constitution` and `prayer`), `npcs[]` and `projectiles[]`. Without a local player `self` is `null` and the lists are left out. |
| `tree` | `iface`, `comp?` (root, default 0) | `get_interface_tree`, decoded: `nodes[]` with `index`, `hash` (`iface<<16 \| comp`), every field the agent sends (such as `iface comp sub type category x y w h text hidden sprite_id item_id item_amount triggers`, and the visibility and scroll keys of `PROTOCOL.md` section 5.1), plus `category_name`, `gameval` and `item_name` (the last only when the cache is open). |
| `comp` | `iface`, `comp`, `sub?` | one component, in the same shape. Without `sub` it has no `index`. With `sub` it is picked from the tree, because `get_component` cannot address a dynamic child, and keeps its `index` there. |
| `vars` | any of `varp`, `varbit`, `varc`, `varcstr` (an int or a list) | `{id, value, found, name}` rows per kind. Varbits are decoded from the backing varp with the cache definition (`source: "varp"`), else they fall back to the last ring event (`"event"`), else `null` (`"none"`); they carry `source` instead of `found`. The agent has no varbit read. `varcstr` rows have no `name`. |
| `watch` | any of `varp`, `varbit`, `varc`, `varcstr`, `iface`; `var_interval_ms?` (100), `iface_interval_ms?` (300), `geometry?` (also diff x/y/w/h), `replace?` | `watching`, the watch set with baseline values, plus `cursor` (the change-log head, to pass as `since`). Watches are polled from the frame loop; 0 ms means every frame, 60000 is the longest interval. |
| `unwatch` | the same lists, or `all: true` | the remaining watch set |
| `changes` | `since?` (0), `max?` (500, cap 5000), `types?` (list of kinds) | `{head, oldest, truncated, next, changes[]}`. Pass `next` back as `since`. `truncated: true` means your cursor fell behind the 8192-entry ring. |
| `events` | `since?`, `max?`, `types?` (type names such as `var`, `chat`) | the same envelope over the decoded event ring: `ring_seq`, `type`, `type_id`, `text` (the exact Events-panel line), plus structured fields for var / varbit / varc / obj-var / chat / action / radio / login / tick / key events. Also `drops`, `paused`. |
| `rpc` | `method`, `params?` | `{method, result}`, with the reply msgpack converted to JSON field for field. Allowlist: `rpc.ping rpc.list_methods rpc.client_count get_game_cycle get_login_state get_action_queue_size get_action_history get_last_action_time are_actions_blocked get_auto_login get_token_refresher get_account_info get_current_world click_stats move_stats get_component get_components get_static_children get_dynamic_children get_interface_tree find_component_at get_varp get_varps get_varc_int get_varcs_int get_varc_string get_varcs_string get_obj_vars query_spot_anims query_world_map_elements _debug.entity_facing query_entities get_local_player query_inventories debug_draw_list debug_draw_stats debug_draw_probe_pixels`. Anything else is refused. `query_entities`, `get_local_player` and `query_inventories` are forwarded but are not in the `PROTOCOL.md` catalog, so an agent that follows it answers them with an error. |
| `cs2` | `id`, `decompiled?`, `dir?` | `{id, path, source, text}`: the `.asm` disassembly, or with `decompiled` the sibling `cs2_decompiled/<id>.cs2` (ids padded to six digits). `dir` repoints the corpus, and is refused while an xref index is building. |
| `xref` | `kind` (`varbit`\|`varp`\|`const`), `id`, `dir?` | `{status: "building", files_done, files_total}` until the index is ready (the first call starts it), then `{status: "ready", total, scripts[]}` with at most 2000 scripts. A failed build answers `status: "error"`. |
| `gameval` | `kind`, then `id`, `name` (exact) or `search` (substring), both ignoring case; `max?` (200, also the cap) | an id gives `{id, name}`, with `name: null` when the table has none; a name or search gives `{total, matches[]}`. Kinds: `item obj npc loc if interface component varp varbit varc struct enum param inv seq sprite graphic model dbrow quest`. `component` takes `id` (the hash) or `iface` + `comp`. |
| `cache` | `type` (`npc item loc seq varbit enum struct inv param quest`), `id` | `{found, gameval, definition}`, decoded by NXTCache. The local cache opens on first use, and `NXTCache.dll` must sit beside the exe or on PATH. |
| `layers` | optional action `get` \| `set` \| `retry`; `<layer>=on\|off` and `<layer>.color` / `.labels` (comma list or a legacy token) / `.<field>=on\|off` (`name` `id` `dist` `coords` `anim` `spot` `hp` `combat` `target`) / `.animating_only` / `.max_distance` / `.max_count` / `.filter`, plus `refresh_ms`, `fast_refresh_ms`, `label_budget`, `label_chars`, `label_rows`, `iface`, `iface_all_labels` (layers: `npc` `player` `self` `loc` `ground` `proj` `spot`) | every layer's settings and state (`shown`, `matched`, `sent`, `rejected`, `message`), `labels_shown` / `labels_wanted`, `fast_labels_shown` / `fast_labels_wanted`, `spot_anims_held`, `rpcs_last_refresh` / `rpcs_last_fast_refresh`, `agent_mode` (`unknown` \| `batch` \| `per_entity`). A request with one bad argument applies none of them. |
| `attach` | `pid` or `auto: true` | binds the observer session (the Attach panel's button); nothing is sent to the game |
| `detach` | none | drops the session |
| `quit` | none | closes this debugger instance after the reply |
| `help` | none | the command list |

The change log also records these always, whether or not anything is watched:
`attach` / `detach`, `game_state`, and `iface_open` / `iface_close` (taken from
the snapshot's open-interface list). Watched items add:

- `varp`, `varbit`, `varc`, `varcstr`: `{id, old, new, source: "event" | "poll"}`.
  The ring event is preferred, so a value that flips and reverts between polls
  is still caught. The ring has no `varcstr` event, so those are always `poll`.
- `comp_changed`: `{iface, comp, sub, gameval, field, old, new}`, over `text`,
  `hidden`, `type`, `category`, `sprite_id`, `item_id`, `item_amount`,
  `triggers`, and also `x y w h` with `geometry`.
- `comp_added` / `comp_removed`.
- `iface_tree`: `{state: "empty" | "populated"}` when a watched interface
  closes or reopens.

The component map carries no right-click op strings; `triggers` (the script
triggers) is the closest thing the wire has, and it is what gets diffed.

Examples (Git Bash):

```sh
nxt_debugger.exe --attach auto --ctl --minimized &
nxtdbgctl status --pretty
nxtdbgctl tree iface=1477
nxtdbgctl comp iface=1477 comp=12 sub=3
nxtdbgctl vars 'varp=[1,2]' varbit=5000 varc=180 varcstr=2
nxtdbgctl watch 'varp=[3,4]' iface=1477 geometry=true
nxtdbgctl changes since=0 max=100
nxtdbgctl changes --follow                    # streams new changes, one per line
nxtdbgctl events --follow 'types=["chat"]'
nxtdbgctl rpc method=get_varps '{"params": {"ids": [1, 2]}}'
nxtdbgctl cs2 id=1 'dir=C:\path\to\cs2_asm'
nxtdbgctl xref kind=varbit id=5000
nxtdbgctl gameval kind=item name=COINS
nxtdbgctl gameval kind=component iface=1477 comp=409
nxtdbgctl cache type=item id=995
nxtdbgctl layers set npc=on loc=off npc.filter=Banker npc.labels=name_id
nxtdbgctl layers
nxtdbgctl quit
```

## Licence

MIT — see [LICENSE](LICENSE).
