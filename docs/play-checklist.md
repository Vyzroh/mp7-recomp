# Native overlay play checklist (GP7E01 rev 1)

129 overlays: **117 reachable** in normal play, **12 not**. A tick means the overlay has run in the game with `--no-fallback`. 116 of the 117 have.

Most ticks come from automatic runs on 2026-12-14 with computer players and no input (`tools/run_coverage_batch.py`). They show that the recompiled code runs and that the pictures look right at a glance. They don't show how a game sounds or plays, and menus were only loaded, not used.

## What you still need to play

- [ ] **Finish a party game.** The results at the end (bdresultdll) are the only overlay that has never run. A 10-turn game is enough.
- [ ] **Use the menus:** Party Cruise setup, shop, Control Room (change a setting and save), Free Play.
- [ ] **Save, quit and load** your save.
- [ ] **A few mic games with a real microphone**, above all Mathemortician. It waits for spoken numbers, so it has started but never finished by itself.
- [ ] **A few minigames with your controller**, in 16:9, compared with the hybrid build: picture, sound, speed, rumble. The bold ones create their own threads, so start there.
- [ ] **One minigame twice in a row**, and quit one from the pause menu.
- [ ] **B + X + Start.** The soft reset now runs natively. Hold it for a moment; the game should start again from the first screen.

## How to start

```
python tools/play_native.py --from-user dist/MP7Recomp/user    first time: copies your save and controller setup
python tools/play_native.py                                    normal start with that copy
python tools/play_native.py --start-at "Catchy Tunes"          straight to a minigame, board or menu
python tools/play_native.py --start-at menu                    pick it in the game
python tools/play_native.py --starts                           every name --start-at knows
python tools/play_native.py --list                             what has never run
python tools/run_coverage_batch.py                             run everything by itself again
```

- The original save isn't changed. A direct start doesn't load or change the copied save either.
- `--people 2` makes two players human. The default is 1; the rest are computers.
- Direct starts can't reach file select or the results of a party game. Boards started this way skip the party setup, so use a normal start for the party game.
- If the game stops because code is missing, the script prints the address. Note the minigame and what was on screen.

## Unlocking things in a normal game

Direct starts ignore all of this. A minigame has to be played once before Free Play lists it.

- Volcano Peril: one 4-player, one 1-vs-3 and one 2-vs-2 game played. Waterfall Battle: one duel. Pearl Hunt: one 4-player game.
- Decathlon Castle, full race: m703, m704, m706, m711, m712, m713, m714, m748, m749 and m756 played.
- Board 6 and more shop items: finish Solo Cruise.
- m738, m776, King of the River and the staff records are in the Duty-Free Shop. King of the River also needs m701, m704, m712, m721, m725, m747, m751, m758, m761 and m763 played.

## Minigames (89)

Free Play lists types 4-player, mic, 1-vs-3, 2-vs-2, battle, duel, DK and Bowser. The 8-player games are in the Deluxe Cruise Free Play.

**4-player (13)**

- [x] **m701** Catchy Tunes
- [x] **m702** Bubble Brawl
- [x] m703 Track & Yield
- [x] m704 Fun Run
- [x] m705 Cointagious
- [x] m706 Snow Ride
- [x] **m708** Picture This
- [x] **m709** Ghost in the Hall
- [x] m710 Big Dripper
- [x] **m711** Target Tag
- [x] m712 Pokey Pummel
- [x] m713 Take Me Ohm
- [x] m714 Kart Wheeled

**Mic, 4-player (5)**

- [x] m715 Balloon Busters
- [x] **m716** Clock Watchers
- [x] m717 Dart Attack
- [x] m719 Oil Crisis
- [x] m788 Mathemortician (started; needs a microphone to finish)

**Mic, 1-vs-3 (5)**

- [x] **m720** Number Crunchers
- [x] m729 Wheel of Woe
- [x] **m730** Boxing Day
- [x] **m731** Be My Chum!
- [x] **m732** StratosFEAR!

**1-vs-3 (9)**

- [x] m721 La Bomba
- [x] **m722** Spray Anything
- [x] m723 Balloonatic
- [x] m724 Spinner Cell
- [x] **m725** Think Tank
- [x] **m726** Flashfright
- [x] **m727** Coin-op Bop
- [x] m728 Easy Pickings
- [x] m733 Pogo-a-Go-Go

**2-vs-2 (13)**

- [x] m734 Buzzstormer
- [x] **m735** Tile and Error
- [x] m736 Battery Ram
- [x] **m737** Cardinal Rule
- [x] m738 Ice Moves (shop)
- [x] **m739** Bumper Crop
- [x] m740 Hop-O-Matic 4000
- [x] **m741** Wingin' It
- [x] m742 Sphere Factor
- [x] m743 Herbicidal Maniac
- [x] m744 Pyramid Scheme
- [x] **m745** World Piece
- [x] m775 Spider Stomp

**Battle (5)**

- [x] **m748** Helipopper
- [x] **m749** Monty's Revenge
- [x] m750 Deck Hands
- [x] **m756** Air Farce
- [x] m757 The Final Countdown

**Duel (13)**

- [x] m746 Warp Pipe Dreams
- [x] m747 Weight for It
- [x] **m751** Mad Props
- [x] **m752** Gimme a Sign
- [x] **m753** Bridge Work
- [x] m754 Spin Doctor
- [x] m755 Hip Hop Drop
- [x] m758 Royal Rumpus
- [x] m759 Light Speed
- [x] m760 Apes of Wrath
- [x] **m761** Fish & Cheeps
- [x] m762 Camp Ukiki
- [x] m776 Stick and Spin (shop)

**DK (6)**

- [x] m769 Peel Out
- [x] m770 Bananas Faster
- [x] m771 Stump Change
- [x] m772 Jump, Man (single player)
- [x] m773 Vine Country (single player)
- [x] m774 A Bridge Too Short (single player)

**Bowser (7)**

- [x] m763 Funstacle Course!
- [x] m764 Funderwall!
- [x] m765 Magmagical Journey!
- [x] m766 Tunnel of Lava! (single player)
- [x] m767 Treasure Dome! (single player)
- [x] m768 Slot-O-Whirl! (single player)
- [x] m786 Bowser's Lovely Lift! (board 6 final event)

**8-player (12)**

- [x] m707 Real Smoothie
- [x] **m777** Synch-row-nicity
- [x] m778 Grin and Bar It
- [x] **m779** Hammer Spammer
- [x] m780 Gimme a Brake
- [x] **m781** Bumper to Bumper
- [x] **m782** Spin Off
- [x] **m783** Rope a Dope
- [x] **m784** Duct & Cover
- [x] m789 Bob-ombic Plague
- [x] m790 Unhappy Trails
- [x] m791 Shock Absorbers

**Board event (1)**

- [x] m785 microphone space. Boards only; not a listed minigame and has no name of its own.

## Boards (7)

- [x] w01 Grand Canal
- [x] w02 Pagoda Peak
- [x] w03 Pyramid Park
- [x] w04 Neon Heights
- [x] w05 Windmillville
- [x] w06 Bowser's Enchanted Inferno! (after Solo Cruise)
- [x] w10 tutorial board

## Menus, modes and result screens (21)

- [x] bootmp7dll: boot, logos, title
- [x] fileseldll: file select
- [x] mdsel7dll: main menu
- [x] mdparty7dll: Party Cruise setup
- [x] mdsing7dll: Solo Cruise setup
- [x] mdmic7dll: Deluxe Cruise setup
- [x] mdmini7dll: Minigame Cruise menu
- [x] mdbank7dll: Duty-Free Shop
- [x] mdoption7dll: Control Room
- [x] mgfreedll: Free Play
- [x] mgkachidll: Volcano Peril
- [x] mggachidll: Waterfall Battle
- [x] mgmitsudll: Pearl Hunt
- [x] mgdecadll: Decathlon Castle
- [x] mgriverdll: King of the River
- [x] mgicedll: 8-Player Ice Battle
- [x] instdll: minigame instructions
- [x] resultdll: minigame result on a board (not after duel, Bowser or DK games)
- [ ] bdresultdll: results at the end of a party game
- [x] endingdll: Solo Cruise ending
- [x] staffdll: staff credits

Evidence: `work/native-test/batch/summary.csv` and its logs; file select ran in normal starts.

## Not reachable in normal play (12)

No retail code path that requests these was found. All compile and pass the offline test. The ones in the debug menu (actman, mde3, meschk, motchk, results) and the menu itself have also run natively.

| Overlay | What it is |
|---|---|
| selmenudll | Debug overlay menu. Nothing requests it (118). |
| actmandll, meschkdll, motchkdll | Debug tools (meschk checks messages; the others are guessed from their names). Only in the debug menu. |
| mde3dll | Trade-show demo menu. Only in the debug menu. |
| resultsdll | Near copy of resultdll. Only in the debug menu. |
| bootdll | Older boot overlay. Never requested. |
| m787dll | Unused minigame. Its table slot starts m701 instead. m718 is also a dead slot and has no file. |
| motchk2dll, safdll, sequencedll, test8dll | Tests, going by their names. Not even in the debug menu. |

## What could still miss the native path

| # | Risk | Certainty | When |
|---|---|---|---|
| 1 | **Soft reset runs code that was never recompiled.** `HuRestartSystem` `0x80072C44` -> `OSResetSystem` `0x800A3590` -> `__OSBootDolSimple` `0x800A1024` loads the disc's apploader to `0x81200000` and calls it (`0x800A12E0`, `0x800A131C`, `0x800A1394`, `0x800A13A8`), or jumps to code at `0x81300000`. | Miss is certain if this path runs | B + X + Start; reset from the disc error screen (`_HuDvdErrDispXFB` `0x80072990`) |
| 2 | Hot reset, `Reset` `0x800A3470`, writes the console reset register. The host only logs it and resets the drive, so the game probably hangs rather than misses. | Likely | Wrong disc only |
| 3 | Debugger code copied to `0x60` (`OSExceptionInit` `0x8009E000`) and the debugger vector template `0x800035E4` are left out on purpose. | Very unlikely | Only with a console debugger |
| 4 | Threads in 32 minigames (bold above). All 32 have run without a miss, with computer players only. | Very unlikely | Bold minigames |
| 5 | Loading the same overlay again, or another at the same address. One path only: `omDLLLink` `0x80041774`; one overlay at a time. | Unlikely | Replaying a minigame |
| 6 | 41 overlays call through C++ member pointers whose targets are only known at run time. Every instruction address is a valid entry, so a wrong target is unlikely. | Unlikely; can't be proven by reading | Any minigame |
| 7 | Mic and speech code (`MBCapsuleMic` `0x801DA8E8`, callbacks). All in covered `main.dol` code. | Unlikely; ran without a miss, but never with real speech | Mic games, mic space |
| 8 | Movies use the locked cache (`THPSimpleInit`). Handled. | Very unlikely: the instructions pages of all minigames have run | Instructions page |
| 9 | Code changed in memory by cheat codes is refused and falls back. 16:9 is built in. | Certain | Cheats |

Checked and fine:

- **`main.dol`:** the 144 native chunks cover both code sections in full (`0x80003100`-`0x800056C0`, `0x80005920`-`0x8023F9E0`). The gap holds exception tables, not code.
- **Low-memory vectors** are covered, except the debugger pieces in risk 3.
- **Jumps into the middle of a function** can't miss: each instruction is an entry point. All 93,763 direct calls from overlays land on a known function or inside their own code.
- **Code run from data sections:** none found.
- **The 304 instructions sent to the interpreter hook** are all types handled natively with `--no-fallback`.
- **Memory card, SRAM and crash screens:** their CPU code is in covered `main.dol` code. Not played, apart from what file select does.

## Evidence

- Overlay numbers: `_ovltbl` `0x80257264`, 129 entries.
- Minigame number, type and name: `MgDataTbl` `0x80259DF0` (91 slots, `0x7C` bytes each) with the name bank in the English message file. The type numbers have no labels; what they mean was worked out from function names, menu text and grouping.
- Free Play contents: own minigame table in `mgfreedll` (data + `0x550`) and type list (data + `0x3394`).
- Mode locks: `mdmini7dll` `fn_1_3E8`; played-before flags `GWMgUnlockGet` `0x8003ED68`, `GWMgUnlockSet` `0x8003EDD4`.
- Menus to overlays: tables in `mdsel7dll`, `mdmini7dll` and `mdmic7dll`. Board names: record list order matched to board order.
- Mic space: `MBMasuMicEvent` `0x801F705C` -> `MBCapsuleMic` -> `MBMgCallMic` `0x80222DE8`. m786: `MBMgCallLast`, called only by w06.
- Thread and member-pointer lists: `docs/phase0/rel-inventory.md`.

Not settled: exactly what Solo Cruise needs for the ending; whether the credits must be bought; which boards are open on a new save. That 10 turns is the shortest game comes from general knowledge of the menus as well as their text.
