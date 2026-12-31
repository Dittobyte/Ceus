# Change the water colours

In Graphics, turn on **Graphics remaster**, choose **Water → Painted** and look at the water.
The colours change immediately. Foam and rings around characters may need a restart.
A normal release uses the colours built into the game. For live editing you need the
remaster folder with its shaders and [areas.ini](../../runtime/remaster/areas.ini).

Set **Water vibrance** to 100% when judging area colours. The slider changes the
saturation of shallow and deep colours after area blending. It leaves foam and
opacity alone.

From the Ceus checkout in PowerShell, run this before starting Ceus from the same window.

```powershell
$env:CEUS_REMASTER_DIR = (Resolve-Path .\runtime\remaster).Path
```

Alternatively, set `CEUS_DEV=1` when running from the checkout. An explicit folder takes priority.

## Try a colour

Open `areas.ini` in a text editor. In the Fieldlands, stand near a shallow bank.
Add a line under the existing heading so it reads like this.

```ini
[fieldlands]
shallow = #ff9933
```

Save the file. The shallows should turn orange within about a quarter second of play.
Delete the line and save again to restore the lagoon colour. The game's sunlight,
weather and time of day still affect the result.

## What you can change

Use a colour picker's six-digit hex code, including the #. Use a decimal point for numbers.
Start a comment with a semicolon. Keep the file under 32 KiB and save as UTF-8 without a BOM.

| Setting | Effect |
| --- | --- |
| `shallow`, `deep`, `foam` | Colours at the bank, in deep water and on the white edge |
| `half_depth` | Depth in metres halfway between the two water colours |
| `shore_opacity`, `deep_opacity` | How much of the bed is hidden, from 0 to 1 |
| `foam_width` | Width of the white contact edge in metres |
| `outer_foam_width` | Approximate reach of incoming lines beyond the edge, from 0 to 100 metres. Around bodies the reach is shorter. |
| `outer_foam_strength` | Opacity of the outer foam, from 0 to 1. Set either outer foam value to 0 for the contact edge alone. |
| `glints`, `bed_light` | Sun sparkles and moving light on the bed, from 0 to 4, with 1 as normal |
| `reflection` | Reflection strength at a low angle, from 0 to 1 |
| `patch_size`, `bed_pattern_size` | Size of surface patches and the pattern on the bed in metres |

The bed light fades out before the foam begins, including in the gaps between lines. A wider band leaves less of the bank available for that light. Adjust `bed_light` to brighten the remaining pattern and `bed_pattern_size` to change its scale.

Except for outer foam width, distances range from 0.001 to 100 metres. The sections `[fieldlands]`, `[mirelands]`,
`[coastlands]`, `[highlands]`, `[icelands]` and `[village]` inherit omitted or invalid
values from `[default]`. Other places use that default too. Missing defaults come from
the built-in lagoon. If the file is missing, Ceus uses its built-in area colours.
Area changes blend over two seconds, except after loading.

## Check individual effects

In `[debug]`, set `mode` to 0 for normal water, 1 for pink, 2 for metre stripes,
3 for depth, 4 for distance to shore, 5 for surface direction or 6 for reflections.

For `layers`, add the numbers of the effects you want. Colour is 2, foam 4, glints 8,
patches 16, reflections 32, rings 64 and bed light 128. For example, 6 shows colour and
foam. Restore 254 to enable all seven.

These file controls work only in developer mode. The environment variables
`CEUS_REMASTER_DEBUG` and `CEUS_REMASTER_LAYERS` override them, including in a release.
Remove those variables and restart to use the file controls again.
