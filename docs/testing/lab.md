---
title: The lab
description: Start Ceus without a window, picture or sound and test the game's own code.
parent: Testing
nav_order: 4
---

# The lab

The lab is Ceus without a window, a picture or sound. It runs the game's own code, so a test can ask the game itself and get an answer in microseconds.

## State

| Level | Start it with | State |
|---|---|---|
| code | `--lab=code` | Works on Windows. See below for what is ready. |
| frozen | `--lab=frozen:FILE` | Works on Windows. The file comes from a full run, see below. |
| full | `--lab` | Works on Windows. Two equal runs are equal, and walking matched a normal run tick for tick. See below. |

Linux: the lab isn't there yet. `--lab` is an unknown option there.

## Level code

```
CEUS_BRIDGE_PORT=0 Ceus.exe PATH/extracted --lab=code
```

The log shows `[bridge] listening on 127.0.0.1:PORT` first. Commands sent before the lab is ready wait. The line `[lab] ready` says how long the start took.

What has run at that point:

- The game's code and its libraries are loaded, and their start code has run.
- The start of the game's main function has run: its memory, its settings object and its app object.
- The game's own loaders have read the settings files (`app_config`), moves, species, learnsets, evolutions, items and the names of all of them. The player's mods are on top, as in the game.

What isn't there: a picture, sound, physics, a save, a world. The main loop has not started. A function that needs one of these ends as an error. It does not give a made-up value.

Measured on a Ryzen 7 8700F (release build of the game code):

| What | Value |
|---|---|
| Start until the first command | 1.2 s |
| Memory of the process | 190 MB |
| Base damage function | 6.8 million calls per second |
| Species table lookup | 50 million calls per second |
| One command over the bridge | 0.1 to 0.2 ms |

## Level frozen

A frozen world is the game's memory at one moment of a full run, for example standing in the field with a save loaded. A lab that starts from it has that player, bag, party and world.

Make the file once. Start a full lab (or a normal hidden run, without `--lab`) with these variables, bring it to the place you want, then send `lab.freeze` over the bridge:

```
CEUS_DEV=1 CEUS_BRIDGE_PORT=0 CEUS_UNIT_HEAP_SCALE=1 Ceus.exe PATH/extracted --lab
lab.freeze C:/FULL/PATH/build/world.bin
```

The run goes on after it. Then start as many labs from the file as you need:

```
CEUS_BRIDGE_PORT=0 Ceus.exe PATH/extracted --lab=frozen:build/world.bin
```

| What | Value |
|---|---|
| Size of the file, in the field | 1.0 GB |
| Writing it | 0.8 s from a normal run, 1.9 s from a full lab |
| Start until the first command | 1.0 to 1.3 s |
| Memory of each lab | 70 MB. The file's pages are shared. |
| Six labs started together | All ready after 1.9 s |
| `lab.reset` after changing the bag and money | 0.04 ms |

The file belongs to the exact `Ceus.exe` that wrote it, and to its game code. After every build the lab refuses the old file with "made by another build of Ceus" and exit code 3: make a new one.

In a normal run and in a full lab, `lab.call` and `lab.freeze` need both `CEUS_DEV=1` and `CEUS_BRIDGE_PORT`, because they can call any function and write a file. Nothing protects `lab.call` there: a wrong call can crash that run. `lab.bench`, `lab.reset`, `lab.keep` and `lab.limit` are only in code and frozen labs.

## Level full

The whole game with its main loop: walking, AI, battles, menus. There is no window, GPU or sound, and the game has a clock of its own.

```
CEUS_BRIDGE_PORT=0 Ceus.exe PATH/extracted --lab
```

Point `CEUS_SAVE_DIR` at a copy of a save: the game writes to it as always.

| Command | What it does |
|---|---|
| `lab.pause` | Stops between two ticks. Commands still work. |
| `lab.step N` | Runs exactly N ticks, stops again, then answers. Needs `lab.pause` first. |
| `lab.run` | Goes on. |
| `lab.speed X` | 1 is the game's own speed. 0 is as fast as possible, the default. |
| `lab.seed N` | The system's random numbers start again from N. Only generators that the game makes afterwards follow it. |

`CEUS_LAB_PAUSED=1` stops before the first tick. `CEUS_LAB_SEED=N` sets the seed for the whole run; without it the seed is 1. `CEUS_LAB_DISK=<MB/s>` simulates a slow disk at a fixed rate (otherwise files load with zero game time) to reproduce bugs that only appear while data is still loading. `CEUS_LAB_SLIPS=1` dumps all thread stacks on the first three turn-timeout slips.

| What | Value |
|---|---|
| Start until the field, with a save and A presses | About 4 s |
| Ticks per second in the field | About 119, four times the game's speed |
| Memory in the field | 1.4 GB in the village, 2.0 GB in the first open area. A normal run takes about 4 GB. |

How it keeps runs equal:

- One game thread runs at a time and keeps its turn until it waits. Time only moves when all of them wait. In the field each tick is 1/30 second.
- Loading a file takes no game time, unless you set `CEUS_LAB_DISK`. So a full lab reaches the field after fewer ticks than a normal run. Compare the two from a moment in the game, not from the start.
- The date is always the same and random numbers come from the seed.
- Commands act between two ticks. For equal runs, pause and step, so that each command falls on the same tick.

`slips` in `lab.info` counts how often a thread kept its turn for two seconds and the others had to go on beside it. A run with slips can differ from the next one.

Compared with a normal hidden run: the same save, `party.add` and two walks with the stick, 262 ticks in all. The position was equal at every tick. Money, bag, party, box 1 and weather were equal before and after. The village clock stands still, so the clock was compared in the first open area: 598 game seconds in 299 ticks in both.

What it can't show:

- Anything about the picture, sound or real frame times.
- Faults that need two threads at the same moment. Only one runs at a time here, so an order that a normal run sometimes takes may never come up.

## Commands

| Command | What it does |
|---|---|
| `lab.info` | Level, start time, memory, number of calls. `ready` is false until the lab takes commands. |
| `lab.call FUNCTION [ARGUMENTS]` | Calls any function of the game. |
| `lab.bench COUNT FUNCTION [ARGUMENTS]` | Calls it many times and shows calls per second. |
| `lab.reset` | Puts the game's memory back to where it was kept. |
| `lab.keep` | Keeps the memory as it is now for `lab.reset`. |
| `lab.limit MS` | How long one command may take. 5000 at the start. |

`FUNCTION` is the hex offset in main, or `sym:NAME` for a function of the SDK. Arguments go to the game in order: a number (`25`, `0x19`, `-1`), a float (`f:1.5`), bytes (`b:01000000`) or empty room (`z:64`). The answer has `x0`, `w0`, `s0` and what the function left in each buffer.

## When a call goes wrong

The lab turns these into an error for that one command and goes on:

- A crash, also when a wrong pointer lands inside the game's address space. Outside the lab such a read gives a silent zero.
- An abort or a FATAL of the game.
- Endless recursion.
- A write to the game's code or constants.
- A call that takes longer than `lab.limit`, in a loop or waiting for a thread that never answers.

The game's memory is then back at its last kept state. `generation` in `lab.info` counts how often that happened.

Two cases end the process. A call that hangs in Ceus's own code stops the lab with exit code 70. A crash that leaves a lock behind makes every later command fail with "This lab can't go on".

## The test

```
python tools/test_lab.py --ceus build/Ceus.exe --data FOLDER [--frozen build/world.bin] [--full --save FOLDER]
```

`FOLDER` is the one with `extracted/` in it. The test takes about 5 seconds, 25 with `--full`. It calls the game's functions, makes calls go wrong in each of the ways above, checks that memory comes back, and starts three labs at once. `--full` also runs the whole game twice on a copy of the save and compares the runs.

## How a frozen world works, and what it can't do

A full run without a window reaches the field. `lab.freeze FILE` then writes the game's memory to a file, between two ticks. A lab started with `--lab=frozen:FILE` puts that file at the same addresses. All labs share the file's pages; a page becomes a lab's own when it is written.

The game's memory is not all there is. This is what lives outside it:

| What | In a frozen lab |
|---|---|
| Memory map, heap size, order of Ceus's own functions | Saved and put back. A file from another build of Ceus or the game is refused. |
| The main thread's registers, stack and thread data | Saved and put back. Commands run on it, as in a full run. |
| All other threads (file reading, jobs, drawing, sound) | Gone. Their place in the code is on the host's stack and can't be saved. They stay in the thread list as threads that never answer. |
| Mutexes | They are in the game's memory. One that another thread held stays held for ever. The freeze waits until the others are at rest, so this should not happen. |
| Events | Saved with their state. |
| Connections to the console's services, open files | Gone. Using one is an error. |
| Object pools that Ceus makes larger than the game does | They are in host memory. The freeze refuses unless the run was started with `CEUS_UNIT_HEAP_SCALE=1`. |
| Graphics objects | They hold addresses of the graphics driver. Using one ends as an error. |

So a frozen lab can ask everything that is computed on the main thread from what is in memory: Pokémon, items, quests, spawners, scripts. It can't load a file through the game, start a job, draw or let time pass. A call that needs one of these ends as an error or as "took too long".

The file holds the player's game data. Keep it in `build/`, never share it.
