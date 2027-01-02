---
title: Instant text
description: Show the game's messages all at once instead of letter by letter.
---

# Instant text

The game's own **Text Speed** goes up to Fast, which still types three or four letters per step. **Instant text** shows the whole page at once.

Turn it on in the pause menu: **Settings**, then the **Game** page (X or ZR goes to the next page), then **Instant text**. It works right away, even for a message that is already on screen.

- While it is on, the game's Text Speed has no effect. Turn it off and your Text Speed is back: Ceus never changes it or your save.
- You still press A for the next page.

In `ceus.ini`:

```ini
instant_text = 1
```

| Value | Meaning |
| --- | --- |
| `0` (default) | The game's Text Speed |
| `1` | A whole page at once |

## Limits

- It covers the messages that the game's Text Speed controls.
- Pauses that are written into a text stay, so a line that stops for effect still does.
- Checked in the opening's dialogue (every page there in one step, and switching on in the middle of a page). Messages in battle are the same class but have not been checked in a real battle.
- Messages that close by themselves are up for a shorter time, because typing them took part of that time.

## For developers

`runtime/hle/instant_text.c` hooks the step function of the game's message class (main `0xfbfbd0`). Before each step it sets the message to the fourth entry of the game's speed tables, which the game has but never offers: 255 letters per step, no wait. The step puts the message's own speed back when it ends. The row is hidden if the hook can't be installed. Players don't have to recompile the game.

| Switch | What it does |
| --- | --- |
| `CEUS_INSTANT_TEXT=1` | On, whatever the setting says |
| `CEUS_INSTANT_TEXT=0` | Off, whatever the setting says |
| `CEUS_GAME_HOOKS=0` | No game hooks at all, so no instant text either |
