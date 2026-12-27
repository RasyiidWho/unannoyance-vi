# Makes IV Mechanic Less Annoying

This project is a configurable VISE plugin for offline Grand Theft Auto VI
version 1.0.2.1. It is intended to make frustrating or repetitive mechanics
less annoying without forcing one play style: adjust day and night pacing,
crime witnesses and reports, player and NPC recovery, police search radius,
incoming melee damage, and NPC combat behavior
independently.

The plugin is `unannoyance.asi`; its active settings are read from
`unannoyance.ini` beside it. Configuration is read at plugin startup, so
restart the game after changing the INI.

> [!WARNING]
> `unannoyance.default.ini` keeps the supported game mechanics at their
> normal, 1:1 behavior. Tune its settings yourself, or rename
> `unannoyance.recommended.ini` to `unannoyance.ini` to use the recommended
> profile.

If `unannoyance.ini` is missing or unreadable, the plugin creates it with
default values. Those values match `unannoyance.default.ini`.

## Installation

1. Install VISE and confirm it is configured for the supported GTA VI build.
2. Clone this repository into the VISE source tree as
   `plugins\unannoyance` (or copy this repository's files into that folder).
3. Configure and build VISE with plugin building enabled. The
   `unannoyance` CMake target produces `unannoyance.asi` and copies both
   preset INIs beside the build output.
4. Copy `unannoyance.asi`, `unannoyance.default.ini`, and
   `unannoyance.recommended.ini` to the runner's `bin\plugins` directory.
5. To choose a preset, rename it to `unannoyance.ini`. If you rename neither
   preset, the plugin creates `unannoyance.ini` with default values on startup.
6. Edit the active INI if desired, then start or restart the game.

The plugin CMake target uses the VISE C++ SDK target (`vise::sdk_cpp`), so it
is built from within the VISE CMake project rather than as an independent
standalone CMake project. The source and both preset INIs are kept in this
repository; do not copy the repository's `src` directory into `bin\plugins`.

## Install from a GitHub release

1. Download the ZIP asset from the repository's **Releases** page and extract
   it. The archive contains `unannoyance.asi`,
   `unannoyance.default.ini`, and `unannoyance.recommended.ini`.
2. Copy the ASI and both preset INIs into the VISE runner's `bin\plugins`
   directory.
3. Choose one preset and rename it to `unannoyance.ini`:
   - Rename `unannoyance.default.ini` for unchanged, 1:1 game mechanics.
   - Rename `unannoyance.recommended.ini` for the recommended settings.
4. Leave the other preset in the directory under its original name, or remove
   it. The plugin reads only `unannoyance.ini`.
5. If neither preset is renamed and there is no existing `unannoyance.ini`,
   the plugin generates `unannoyance.ini` with the same default values as
   `unannoyance.default.ini`.
6. Start or restart the game.

## Configuration conventions

- Every Boolean toggle is written as `0` (off) or `1` (on).
- Numeric multipliers are parsed as numbers and clamped to their documented
  ranges.
- `Default` values below match the shipped `unannoyance.default.ini`.
- `Recommended` values form a suggested profile, not a universal gameplay
  recommendation.
- Older INI files may still use the text values `on` and `off`; new and
  documented configurations should use `1` and `0`.
- The deprecated `nowitness` key remains supported as an alias for both
  `witness` and `report`. Explicit `witness` and `report` lines take priority.
- The deprecated `fasterhealregen` and `fasterstaminaregen` keys remain
  supported as aliases for `buffheal` and `buffstamina`. The deprecated
  `buffregenrate` key remains a shared recovery-rate alias unless an
  individual rate is explicitly set.

## Settings reference

| Setting | Default | Recommended | Description |
| --- | ---: | ---: | --- |
| `daymultiplier` | `1` | `3` | Daytime game-clock speed, from 1-10. `1` is normal; `3` advances daytime three times as fast. |
| `nightmultiplier` | `1` | `5` | Nighttime game-clock speed, from 1-10. `1` is normal; `5` advances nighttime five times as fast. |
| `witness` | `0` | `1` | Prevents nearby NPCs from witnessing crimes against the player. Does not itself suppress reports or direct law-system detections. |
| `report` | `0` | `1` | Suppresses witness-generated crime reports. Reports or detections generated directly by game law logic can still happen. |
| `lawdetection` | `0` | `0` | Suppresses direct law-system crime detections; may also prevent wanted stars. |
| `lawreaction` | `0` | `0` | Suppresses law-enforcement reactions to the player. |
| `lawignore` | `0` | `0` | Makes law enforcement ignore the player. This can prevent wanted responses. |
| `policeignore` | `0` | `0` | Makes police ignore the player, including crimes committed directly against them. |
| `smallerheatradius` | `1` | `0.1` | Multiplies active wanted-incident search radius, from 0.1-10. `1` is normal; `0.1` is one tenth of the normal radius. |
| `npccrimeignore` | `0` | `0` | Makes NPCs ignore crimes committed by the player. |
| `buffheal` | `0` | `1` | Enables player health recovery after observed health loss, including while health is still decreasing. |
| `buffstamina` | `0` | `1` | Enables player stamina recovery after observed stamina loss, including while stamina is still decreasing. |
| `bufffocus` | `0` | `1` | Enables special-ability focus-meter recovery after observed focus loss, including while the meter is still decreasing. |
| `buffhealrate` | `1` | `0.01` | Health recovery rate, from 0.0001-10. `1` matches 100% of the observed health-loss pace; `0.01` matches 1%. |
| `buffstaminarate` | `1` | `0.04` | Stamina recovery rate, from 0.0001-10. `1` matches 100% of the observed stamina-loss pace; `0.04` matches 4%. |
| `bufffocusrate` | `1` | `1` | Focus-meter recovery rate, from 0.0001-10. `1` matches 100% of the observed focus-loss pace. |
| `npcbuffheal` | `0` | `1` | Enables recovery for nearby NPCs after observed damage. Cannot revive NPCs killed between scans or prevent non-health-based knockdowns. |
| `npcbuffhealrate` | `1` | `1` | NPC health recovery rate, from 0.0001-10. `1` matches the observed NPC health-loss pace. |
| `npcbuffdamage` | `1` | `3` | Multiplies incoming melee-type damage to the player from NPCs and animals. Range 1-10; `1` is normal and `3` is triple damage. |
| `npccombat` | `0` | `1` | Enables the stronger combat profile only for NPCs already fighting the player. See limitations below. |
| `debug` | `0` | `0` | Enables status and native-call logging to `unannoyance.log` beside the INI. A new log is created at plugin startup. |

For toggle settings, use only `0` or `1`. For example:

```ini
npcbuffdamage=3
bufffocus=1
npcbuffheal=1
npccombat=1
```

## Feature details and limitations

### Game time

`daymultiplier` and `nightmultiplier` are independent. `1` leaves the
corresponding part of the game clock at normal speed; larger values make it
advance faster. Values below 1 are not supported.

### Crime and law behavior

`witness` prevents nearby NPCs from witnessing crimes against the player.
`report` suppresses reports that use the witness-report path, but it does not
block direct reports or detections made by the game law system. Use
`lawdetection` to suppress direct detections; that can also prevent wanted
stars. `lawreaction`, `lawignore`, `policeignore`, and `npccrimeignore` are
separate controls and may significantly change law or NPC behavior. All are
disabled by default.

### Incoming NPC melee damage

`npcbuffdamage` changes the player's incoming defense multiplier for the
game's melee damage type. It does not change player-dealt damage or NPC
health. Ordinary NPC and animal melee attacks are included when the game
classifies them as melee; bullets are not. Because this is a player-specific
damage-type modifier, it does not increase NPC-versus-NPC damage.

The setting is a direct multiplier: `1` is normal damage, `2` is twice normal
damage, and `3` is three times normal damage. The supported range is 1-10.

### Player and NPC recovery

`buffheal=1`, `buffstamina=1`, and `bufffocus=1` enable recovery for health,
stamina, and the player's special-ability focus meter. Each recovery starts at
zero until it observes that the stat or meter has decreased; it then restores
at the configured rate times the measured loss pace. A rate of `1` restores
at 100% of that pace. A rate of `0.0001` restores at 0.01%. Each recovery rate
is independent. Focus recovery uses the special-ability meter, capped at its
normal 0-100 range; it does not increase the character's permanent Fitness
app Focus skill.

`npcbuffheal=1` applies the same observed-loss approach to nearby NPC health.
`npcbuffhealrate` is independent of the player rates. NPC health is not raised
above its normal maximum, and this feature cannot revive an NPC that dies
between scans.

### Wanted-incident radius

`smallerheatradius` scales the search radius of active wanted incidents.
`0.5` means half the normal radius; `0.1` means one tenth. It does not
guarantee that police will fail to detect the player through other game
systems.

### NPC combat

`npccombat=1` applies the combat profile only to NPCs already fighting the
player; it does not make NPCs initiate combat. The profile encourages
aggressive movement and charging, enables cover and weapon blocking, improves
weapon accuracy, enables unlimited clips, and resists bullet flinch and
critical hits. There is no verified direct dodge-probability or
counter-attack trigger, so those actions remain controlled by the game's AI.
Cover and blocking also depend on the NPC's weapon and AI. Captured combat
attributes are restored when NPCs leave the profile or the plugin unloads.
The SDK has a setter but no getter for weapon blocking, so restoration turns
blocking off rather than restoring a captured per-NPC value.

## Recommended profile

The shipped `unannoyance.default.ini` is neutral. The recommended preset
contains the values below; rename it to `unannoyance.ini` to apply them:

```ini
daymultiplier=3
nightmultiplier=5
witness=1
report=1
lawdetection=0
lawreaction=0
lawignore=0
policeignore=0
smallerheatradius=0.1
npccrimeignore=0
buffheal=1
buffstamina=1
bufffocus=1
buffhealrate=0.01
buffstaminarate=0.04
bufffocusrate=1
npcbuffheal=1
npcbuffhealrate=1
npcbuffdamage=3
npccombat=1
debug=0
```

## Building from source

This repository is a VISE plugin subdirectory and uses the VISE C++ SDK. Clone
it as `plugins\unannoyance` inside a VISE source checkout, configure VISE with
plugin building enabled, and build the `unannoyance` CMake target. The output
is `plugins\unannoyance.asi` under the selected build directory; the build
also copies both preset INIs beside it.

The plugin requires Windows and is intended for offline GTA VI 1.0.2.1 with a
compatible VISE runner. Do not use it in GTA Online.
