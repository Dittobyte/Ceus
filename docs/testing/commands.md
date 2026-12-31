---
title: Console commands
parent: Testing
nav_order: 3
---

# Console commands

Start Ceus with `CEUS_DEV=1`, press F1 and open **Console**. Type `help` or `help calc.stats`. Press Enter or select Run. Tab completes a name. Up and Down recall your commands. Filter searches the output. Copy takes the visible lines and Clear empties the display. The menu captures the player's real controls while open.

**Use a disposable save for cheats.** Changes can be saved by the game, including through autosave. Travel and story edits can leave the player stranded. Quit does not roll back a save. Keep logs, names, snapshots and screenshots local.

## Local bridge

Set `CEUS_BRIDGE_PORT=0` to pick an unused port or give a port from 1 to 65535. Leave the variable unset to keep it off. Look for `[bridge] listening on 127.0.0.1:PORT` in the log. There is no authentication. Any process on this computer that can reach the port can issue commands, including cheats and quit. Enable it only on a trusted machine.

Send one UTF-8 JSON object per line over TCP, with an integer ID and a command string. Replies on each connection are in order. For example, a request and two possible replies are

```json
{"id":7,"cmd":"player.pos"}
{"id":7,"ok":true,"tick":490,"result":{"x":417.98,"y":60.6,"z":644.94}}
{"id":7,"ok":false,"tick":10,"error":"Wait for the field to load"}
```

Up to 12 clients can connect. The queue holds 64 requests. A command is at most 4,095 bytes including its name. Separate arguments with spaces. A batch can contain 1,024 command strings and the decoded batch line can use 256 KiB. The wire limit is 1,572,992 bytes before the newline. Keep individual results below 32 KiB and batches below 4 MiB. Each batch entry has its own success or error. Earlier changes remain if a later entry fails. Run `quit`, `lab.step` and `batch` separately.

`help` lists name, arguments, description, flags and minimum level. Flag 1 runs on the guest thread, 2 allows a host reply, 4 marks a cheat, 8 needs a loaded world and 16 needs ticks. Field checks run between game ticks. A paused lab can drain the queue without advancing time. See [Lab](lab.md) for the separate `lab.*` commands and supported platforms.

## Checks and examples

**Proven** means the example was exercised with the real game code on Windows and the result checked. This covers the listed case, not every input or every game state. **Not proven** marks remaining gaps. Numeric IDs refer to the installed game data. Use the cheapest level that supplies what a command needs.

### Common commands

| Example | What to expect | Status |
|---|---|---|
| `help player.pos` | Usage for one command. Omit the name for the whole list. | Proven |
| `ping` | Replies with pong. | Proven |
| `state` | Phase, area and tick. Code and frozen labs report their mode. Full play reports boot, field or unknown. Area can be null. | Proven |
| `log.tail 5` | Last 1–200 lines when the log is a readable file. Pipes are unsupported. | Proven |
| `batch ["ping","calc.exp 100 50 50"]` | Runs the list in order at the same tick. | Proven |
| `quit` | Acknowledges then exits. | Proven |

### Code level

The following use the game's readers or calculations. The catalogue commands also inspect bounded fields of the installed tables. A full game may still be loading these tables.

| Example | What to expect | Status |
|---|---|---|
| `data.species 25` | Base stats, types, catch rate and availability. Species 1–905, optional form 0–27. | Proven |
| `data.move 33` | Move 1–850. Returns power, accuracy, PP, type, class and usability. | Proven |
| `data.item 1710` | Pocket and stack limit for item 1–1828. | Proven |
| `data.shop 1` | One shop catalogue row, starting at 1. Does not check story unlocks. | Proven |
| `data.drop 2` | One field drop row with item weights, starting at 1. Does not roll a drop. | Proven |
| `evolution.check 722` | Listed methods and targets for a species and optional form. Does not evaluate a particular party member. | Proven |
| `text.get species 25` | Localized name by bank and index. Banks are item, move, type, ability, nature and species. | Proven |
| `calc.stats 25 50 10 0 0` | Species, level 1–100, then optional effort 0–10, nature 0–24 and form. Zero individual values. | Proven |
| `calc.exp 100 50 50` | Base yield 1–65535, opposing and own levels. Optional fought 0/1, friendship 0–255 and level cap 1–100. | Proven |
| `calc.damage 80 50 100 100` | Power, level, attack and defence. Optional pair of ranks from −1 to 1. Base damage only. | Proven |
| `calc.catch 25 10 10 30` | Species, level, current and max HP (1–65535). Optional ball 1–37, rank 0–10, status 0–7. Returns chance and threshold. | Proven |
| `pokemon.make 25 50 1` | Create a temporary record and read its traits. Optional seed 0–1000000000 and form. Party stays unchanged. | Proven |
| `script.list 1` | Code lab only. Up to 50 installed names starting at a one-based index. | Proven |
| `script.check 1` | Code lab only. Compile one installed script by index or name without running it. | Proven |
| `lua return PersonalSystem.CheckPokeExist(25,0)` | Cheat. Code lab with CEUS_DEV=1 only. One short scalar result. Uses the game's Lua bindings in a lab VM. Globals persist until lab.reset. No live world. Use trusted snippets only. | Proven |

### Developer commands

Only the code and frozen labs offer these commands with `CEUS_DEV=1`. Addresses for memory commands are absolute guest addresses in hex. Raw calls take a main-relative function offset. Keep this bridge private and use a disposable lab. A raw call can damage the lab or force a restart. The following memory examples use a zero slot in the code lab. Reset before making any further calls.

| Example | What to expect | Status |
|---|---|---|
| `mem.read 70042a7000 1` | Return hex for 1–256 readable bytes, default 8. | Proven |
| `watch 70042a7000 1` | Compare with the previous sample of this range. One range per process. | Proven |
| `mem.write 70042a7000 01` | Cheat. Write 1–256 hex bytes and read back. Use only in the code lab for this example. Follow with `lab.reset`. | Proven |
| `call 2b8dc80 33` | Cheat. Calls the same function as `lab.call` with up to eight integer and eight float arguments. | Proven |

### Field commands

Wait for a loaded field. The game must have a single field process, a ready area, an empty field task queue and a valid player. This check cannot identify every dialogue or scripted event. Avoid making changes during those events. Verification below used a hidden game at 30 FPS on a copy of a field save. The frozen lab also passed the position, party, bag, wallet, clock and weather checks at tick zero. After lab.reset all those changes were gone.

| Example | What to expect | Status |
|---|---|---|
| `player.pos` | Read world coordinates from the movement controller. | Proven |
| `pokemon.near` | Full play with CEUS_DEV=1. Species, level and position of loaded field Pokémon among the last 256 character records. This can miss distant or unloaded Pokémon. | Proven |
| `player.warp 418.47516 60.596287 644.93518` | Cheat. On foot only. Use a known safe point within 100 units on each axis of your own position. No ground or obstacle test. | Proven |
| `area.list` | List outdoor area indices and names. | Proven |
| `area.go 34` | Cheat. Full play only. Requests travel. Wait for state to report the destination and confirm a stable position before continuing. | Proven for 34, 36 and 43 |
| `time.get` | Read hour, minute and second. | Proven |
| `time.set 12 30` | Cheat. Hour 0–23 and minute 0–59. | Proven |
| `weather.get` | Active weather and override. | Proven |
| `weather.set 2` | Cheat. Set an override 1–8 or release with 0. Story locks can prevent changes. | Proven for 2 and 0 |
| `bag.list` | Item IDs and counts by occupied slot. | Proven |
| `bag.give 1710 2` | Cheat. Regular pocket only. Count 1–999, subject to game limits. | Proven |
| `money.get` | Read the wallet. | Proven |
| `money.give 2` | Cheat. Add 1–9999999, capped by the game. | Proven |
| `party.list` | Read species, form, level and HP per occupied slot. | Proven |
| `party.add 25 30` | Cheat. Create one party member in an empty slot. Base form only, level 1–100. No storage overflow. | Proven |
| `box.list 1` | Inspect one box from 1 to 32. | Proven on an empty box only |
| `dex.get 25` | Read catch count and research rate. | Proven with zero catches |
| `flag.get FSYS_AREA_01_OPEN` | Read a named story flag. | Proven |
| `flag.set FSYS_AREA_01_OPEN 1` | Cheat. Set a known flag to 0 or 1. | Proven |
| `work.get WSYS_ADDITIONAL_BAG_SLOT_NUM` | Read a saved story number. | Proven |
| `work.set WSYS_ADDITIONAL_BAG_SLOT_NUM 1` | Cheat. Set a known work to 0–65535. The game can require a smaller range. | Proven |

**One travel request per launch.** Restart between destinations. Developer test maps are excluded. Two tests on the early field save failed during repeated travel before this limit was added.

- From 34 to 36, 144 ticks after requesting 34, with one new level 30 party member. The game crashed at main offset `16e33ec`.
- From 43 to 48, 222 ticks after requesting 43, with an empty party. The game stopped at guest address `70082ec550`. This was the third change.

Fresh trips to 48 and 53 reached the right areas. X and Z held steady but Y varied by 0.42 and 1.04 units respectively, so stable landings are not proven. Index 62 reached the requested area but the last read changed position. A stable landing at 62 and travel to 2 are not proven. The early save already starts in 2. Requesting that same area left the field unreadable for over 900 ticks. The command now rejects travel to the current area.

### Virtual pad

Requires full play and either the bridge or CEUS_DEV=1. Cheats reach player one even if F1 has captured real input. They do not navigate F1. Input combines with recorded input, with sticks clamped to their normal range. A hold ends on expiry, reset, clear or disconnection of its client. A later command for the same control replaces the earlier hold.

| Example | What to expect | Status |
|---|---|---|
| `pad.press X` | Press for two ticks. UP opened the save menu, B closed it. | Proven |
| `pad.hold ZL 15` | Hold for 1–1800 ticks. | Proven |
| `pad.stick L 0 1 40` | Stick L or R, X and Y from −1 to 1, duration 1–1800 ticks. Positive Y is up. | Proven |
| `pad.clear` | Release every virtual control. | Proven |

Buttons are A, B, X, Y, LSTICK, RSTICK, L, R, ZL, ZR, PLUS, MINUS, LEFT, UP, RIGHT and DOWN.

## Running the checks

Run `python tools/test_console.py` for the small C harness and the loopback protocol checks. Run `python tools/test_console_live.py EXE EXTRACTED` for the real code lab. Add `--field EARLY_FIELD_FIXTURE` to also test hidden play on a temporary copy of a disposable early save. That fixture must start in area 2, with an empty party and room in the bag. For a matching frozen build and snapshot, use `--frozen SNAPSHOT` instead. Never point these checks at your own save.

## Not proven

Player and party healing, mission commands, running whole event scripts, battle control, on-screen text and choices, save and reload and settings edits are not proven. Spawning wild Pokémon is not available yet. Use `help` to see what this build offers.
