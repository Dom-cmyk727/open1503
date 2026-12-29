# Scenario script (`BIGBROTHER` chunk)

**Status:** partial.
- **Grammar:** complete for the 50 shipped scripts. All parse without a fallback and re-emit byte-identically (`tools/bigbrother.py check`; T17, 2026-10-22).
- **C++ reader** (T20 stage 1, 2026-10-23): `anno::formats::bigbrother` reads the grammar and the interpreter's reading (grouping, read-on) and re-emits all 50 byte-identically; `anno-dump bigbrother` = `tools/bigbrother.py dump` (§8). No evaluation yet (stage 2).
- **Meanings:** conditions and actions are read from their names, arguments and uses. The action and condition handlers were not traced (OQ-122, OQ-123).
- **The interpreter's reading** (T19, D): the statement reader, the condition parser and the evaluation are traced in §12. That settles the grouping of `&&`/`||` (OQ-120) and the statements without `;` (OQ-121); see §3.4.

Evidence: **P** = parsed from the 50 `.sze` files (and seven quicksaves); **S** = strings in `AnnoScene.dll` (GOG 2.0.0.5, image base ``, addresses as virtual addresses); **D** = specification ( §12 and other notes).

## Files covered
- **Scenarios:** the last child of `SCENE` in every `.sze` (50 of 50, P; `sze.md`).
- **Savegames:** a direct child of the root (`ANNOADDON1`) in `SaveGame/<profile>/Lastgame.sav`. P: seven quicksaves of two games in the Wine runner (T16), not in git.
- **The interpreter:** `AnnoScene.dll` (`AnnoBigBrother`; the script ops lie in ``–``, O-16). The net client steps it before every simulation advance (AnnoFrame ``, O-34).
- **Size:** 174–29,425 bytes per script. 37 scripts have at least one statement. The kernel is empty in the nine endless games of `0010SingleEndlos`, in `endless03` and in the three tutorials.

## 1. Bytes
- **Plain text.** No terminator and no length field besides the chunk's.
- **Encoding:** the reference reads it as Latin-1, which maps every byte to one character. 236 bytes are ≥ 0x80, all in comments and strings (German umlauts).
- **Mixed line endings, written that way by the game (S):**
  - section headers and define lines end in LF; script, `[SIGNALS]` and `[CAMARAPOS]` lines end in CRLF;
  - totals: 6,257 CRLF, 1,216 LF, no bare CR, 1,590 tabs (P);
  - the format strings `"\n[SIGNALS]\n"`, `"%s = %s\r\n"` (one per signal), `"\n[CAMARAPOS]\n"` and `"%d,%d\r\n"` (``, ``, ``, ``) produce exactly the endings of a savegame's `[SIGNALS]` and `[CAMARAPOS]` (P: seven quicksaves); their writer was not traced;
  - the define writers use `"[OBJECT_DEFINE]\n"`, `"OBJECT_FIGUR \"%s\" %d\n"`, `"[AREA_DEFINE]\n"`, `"[PLAYERMAPPER_DEFINE]\n"` and `"[CAMARAPOS]\n"` (``, ``, ``, ``, ``).

## 2. Tokens (P: every byte of the 50 scripts is one of these)

| Token | Form | Notes |
|---|---|---|
| newline | `\r\n` or `\n` | both kept |
| blank | spaces and tabs | |
| comment | `$` to the end of the line | the whole line or after a statement; only in the kernel (1,273 of 1,273) |
| section | `[NAME]` | a line of its own (300 of 300); the first byte of the script |
| string | `"…"` | no escapes, no line break inside |
| number | `-?[0-9]+` | negative only as `SET_DIPLOMACY`'s value (−127, −128) |
| name | `[A-Za-z_][A-Za-z0-9_]*` | keywords, variables, actions; all upper case in the corpus |
| operator | `&&` `\|\|` `==` `<` `>` `=` `(` `)` `{` `}` `,` `;` | `!=`, `<=`, `>=` and `!` never occur; the interpreter's comparison table (S, ``–``, after `"Unbekannter Vergleichsoperator!"`) has `!=`, `==`, `>`, `<` |

- **Tokens may touch.** `AREA"NEGER"TOUCHED_BY_SHIP_FROM"HUMAN"` (endless01) has no blank between the tokens.
- **The interpreter's delimiter table** (S, ``–``): `THEN`, `{`, `}`, `||`, `&&`, `;`.

## 3. Sections
- **Order:** every shipped script has six sections, always in this order (P, 50 of 50): `[OBJECT_DEFINE]`, `[AREA_DEFINE]`, `[PLAYERMAPPER_DEFINE]`, `[SCRIPT_KERNEL]`, `[SIGNALS]`, `[CAMARAPOS]`.
- **The reader's names:** it looks the sections up as `"OBJECT_DEFINE\n"` … `"SIGNALS\n"` (S, ``–``).
- **`STARTUP`:** a seventh name (``) that no shipped script uses (OQ-122).
- **In the readers** (the reference and the C++ reader): the six names are data, required once each and in this order. A section of any other name (its body must still be tokens of §2) is kept as read and not interpreted, so a script with `STARTUP` loads and re-emits.

### 3.1 `[OBJECT_DEFINE]`: named objects, one per line
| Form | Uses | Reading |
|---|---|---|
| `OBJECT_FIGUR "NAME" n` | 133 | a unit; `n` is likely the unit's id in its `SPIELER` record |
| `OBJECT_STADT "NAME" n` | 80 | a city; `n` not traced |
| `OBJECT_ANLAGE "NAME" x,y,t` | 37 | a building: tile x, tile y and the `Anlagen.dat` type (e.g. 2221, 2223, 1383; S01_04_01, S01_08_01, S01_12_01); likely |

- **How the kernel refers to them:** as `OBJECT "NAME" …` in conditions, and as action arguments.
- **Names the engine itself looks up (S):**
  - `SCHIFF_ATTACK` and 29 `SOLDAT_*` names stand in `AnnoScene.dll` (``–``) and are the objects of the combat tutorial (`03T_Combat_01`).
  - `ERZ01` (``, next to `"Please unload scout"`) is an area of the discovery tutorial (`01Discover01`).
  - Both tutorials have empty kernels, so their logic is likely in the code, which knows their object names.

### 3.2 `[AREA_DEFINE]`: `"NAME" a, b, c, d`
- **The numbers:** four integers in 0–1025 (P).
- **Corners, likely:** the survey reads them as x0, y0, x1, y1. The first pair is not always the smaller (`"IDOL" 195, 62, 69, 203`, endless01), so two opposite corners `(a, b)` and `(c, d)` in tiles is likely. Not traced (OQ-122).

### 3.3 `[PLAYERMAPPER_DEFINE]`: `"NAME" slot`
- **What it does:** maps the player names the kernel uses to player slots (the `SPIELER` index).
- **Slot 0** is `"HUMAN"` in 32 files, `"HUMAN01"` in 14 and the misspelt `"HUNAM01"` in 1. The other three missions give slot 0 another name: `"CG1"`, `"CG2"`, `"BERTRECHT"`.
- **Slot 31** is `"DUMMYPLAYER"` in all 50.
- **Other names:** `CG01`…, `PIRAT` (16 files), `VENEZIANER`, native peoples (P).
- **Every name once:** no define section repeats a name (P, 50 of 50).

### 3.4 `[SCRIPT_KERNEL]`
Grammar as read from the files (P):
```
kernel    = { initblock | set | if } ;
initblock = "INITBLOCK" "(" ")" block ;
set       = "SET" NAME "=" value [ ";" ] ;
if        = "IF" condition "THEN" block [ "ELSE" block ] ;
block     = "{" { assign | call } "}" ;
assign    = NAME "=" value [ ";" ] ;
call      = NAME "(" [ value { "," value } ] ")" [ ";" ]  |  NAME ";" ;
condition = term { ( "&&" | "||" ) term } ;
term      = "(" condition ")" | primary ;
primary   = ( "PLAYER" | "OBJECT" | "AREA" ) STRING QUERY [ STRING ] [ compare value ]
          | NAME [ compare value ] ;
compare   = "==" | "<" | ">" ;
value     = "TRUE" | "FALSE" | NUMBER | STRING ;
```
- **Names:** `INITBLOCK`, `SET`, `IF`, `THEN`, `ELSE`, `TRUE` and `FALSE` are never a variable, signal, action or query name (P); the reference treats them as reserved.
- **The missing `;`:** each of the four statements without one ends its line (P), and the reference accepts a missing `;` only there.
- **Define lines** (§3.1–§3.6): `OBJECT_FIGUR` and `OBJECT_STADT` take one number, `OBJECT_ANLAGE` three (P: 133, 80, 37 lines); `[CAMARAPOS]` has exactly one line. The reference rejects anything else.
- **Counts:**
  - 35 `INITBLOCK`s, 271 `SET`s, 308 `IF`s (3 with `ELSE`, all in single33);
  - 382 assignments and 1,656 calls inside blocks;
  - no nested `IF`, no `ELSE IF`, no other statement.
- **Variables:** 147 distinct names. Their values are only `TRUE` and `FALSE`; they are set by `SET` at the top level and by assignments in blocks.
- **Timers:** `TIMER_0` … `TIMER_4` are read in conditions and only compared with numbers (24 uses in 10 files). `TIMER_FLAG` (Single_08) is a `SET` variable, not a timer.
  - Actions drive them: `TIMER_SET(slot, value)`, `TIMER_START(slot)`, `TIMER_STOP(slot)`.
  - Their state is the `SKTIMER` chunk (resurvey §4, O-31).
- **Evaluation:** the scripts are written for rules that are tested again and again. The common pattern is one-shot: `IF ONETIME && … THEN { ONETIME = FALSE; … }`. This fits a step before every advance (O-34).
  - **The step** (D, AnnoScene ``): the `INITBLOCK` runs in the first step, before any `IF`, and only while `SCHUETTIINITSIG` is TRUE; the step then sets it FALSE.
  - **The `IF`s** are evaluated round-robin from a cursor. How many per step is open (`annoscene.md` §12).
  - **An `IF`'s condition** is evaluated left operand first. `&&` skips its right operand when the left is false; `||` always evaluates both (D, ``).
  - **The blocks:** THEN runs when the condition is true, ELSE when it is false. Exception: a condition whose top connective is `&&` with a false left operand runs **neither** block.
  - **ELSE in the corpus:** the three shipped `ELSE`s (single33) all start with `CHKPARTn &&`, so their ELSE runs only while that flag is TRUE.
- **Irregular statements:** they ship, and the game loads these missions:
  - four statements without `;`:
    - `SET_PROFILE(…)` in S01_02_01;
    - `SET DEADEND_ABFRAGE = FALSE` in S01_08_01;
    - `SET_DIPLOMACY(…)` and `SET_FOR_BUY( "HEILKRAEUTER", "INDIANS", 30 )` in S01_09_01;
  - `QUESTLOG_DRAW;` without parentheses (single42).

  The reference accepts them as written.

  **The interpreter reads on (D, `annoscene.md` §12; OQ-121 closed):**
  - **In a block** (`INITBLOCK`, THEN, ELSE), a statement is the text up to the next `;` anywhere in the kernel text (`strpbrk`, ``). That `;` can be in a later statement, in a comment or past the block's `}`.
  - **What it swallows:** the action's reader takes its arguments and ignores the rest, so every statement that starts before that `;` is lost. What lies past the block's `}` is not lost, because the reader resumes after the `}`. With no `;` left in the kernel, the interpreter refuses the whole kernel.
  - **Not modelled by the readers** (no shipped case): when that `;` stands in a comment or in a later statement's string with text after it, the interpreter's next statement starts right after the `;`. The one `;` in a comment that the corpus reads on to (S01_02_01) ends its line.
  - **At the top level**, `SET` takes its value and goes on at the next word, so a missing `;` there is harmless. `QUESTLOG_DRAW;` and `QUESTLOG_DRAW();` read the same (the action takes no argument).
  - **The four shipped cases** (P):
    - `SET_PROFILE(…)` (S01_02_01) runs on to the `;` of a commented-out line in its block: nothing lost;
    - `SET DEADEND_ABFRAGE = FALSE` (S01_08_01) is top level: nothing lost;
    - `SET_DIPLOMACY(…)` (S01_09_01) is the INITBLOCK's last statement and runs on past `}` to `SET TEIL1_1 = FALSE;`, which the reader then reads again: nothing lost;
    - `SET_FOR_BUY( "HEILKRAEUTER", "INDIANS", 30 )` (S01_09_01) swallows the next statement of its block, `MINIMAP_ALERT( 640, 950 );`. **The original never shows that minimap alert.**

  `tools/bigbrother.py` models this in `read_on` (`dump` marks the statements, `quirks` lists them). The faithful port drops the swallowed statement. Restoring the alert would be a QoL change behind a `rules` option, with the owner picking the default (CLAUDE.md).
- **Precedence:** 28 of the 308 conditions (in 10 files) mix `&&` and `||` without parentheses. Example (Single_01): `MISSION_FLAG == FALSE && (… DEAD && … DEAD && … DEAD) || PLAYER "HUMAN" INHABITANTCOUNT "BUERGER" > 2999`. The reference keeps the sequence as written.

  **The interpreter's grouping (D, `annoscene.md` §12; OQ-120 closed):**
  - **Equal rank, to the right:** `&&` and `||` have equal rank and group to the right. The first connective takes the whole rest of the condition as its right operand: `a op b op c` = `a op (b op c)`; parentheses group as written (condition parser ``).
  - **The 28 shipped conditions:** all have the shape `guard && … && alt1 || alt2 …`, and the interpreter reads them as `guard && (… && (alt1 || alt2 …))`. Single_01 reads as `MISSION_FLAG == FALSE && ((… DEAD && …) || … > 2999)`.
  - **Against C precedence,** each of the 28 means something else: the alternatives after the first `||` would fire without their guard. So the interpreter's grouping is what the one-shot pattern needs; the C reading would make the rules fire again.
  - **In the reference:** `grouped`/`describe_grouped` give the grouping, `evaluate`/`branch` the evaluation; `dump` prints the grouping under each mixed condition.

### 3.5 `[SIGNALS]`: the script's state
- **Form:** one `NAME = TRUE|FALSE` per line, no `;`, CRLF.
- **In every shipped scenario** (50 of 50, P): exactly the kernel's `SET` variables with their initial values, plus `SCHUETTIINITSIG = TRUE`.
- **In a savegame** (P: seven quicksaves of two "Citizen" games in the Wine runner, T16):
  - the definitions and the kernel are byte-identical to those of exactly one scenario, `00_1024_easyentry_01.sze`, so a Citizen game starts from it (its kernel is empty; the islands are generated);
  - `[SIGNALS]` holds only `SCHUETTIINITSIG`, now `FALSE`; `[CAMARAPOS]` is still `0,0`.
- **`SCHUETTIINITSIG`:** `TRUE` in every scenario, `FALSE` once the game has run. It marks the `INITBLOCK` as pending (D, AnnoScene step ``):
  - the first step runs the `INITBLOCK` only while it is TRUE, then sets it FALSE. So a game loaded with it FALSE does not run the block again (likely: that `[SIGNALS]` is applied before the first step was not traced);
  - the kernel reader creates it TRUE when the script does not define it (``).

  The quicksaves' flip fits; their script has no `INITBLOCK`.
- **Load check:** the loader reports `Signal "%s" ist nicht vorhanden!` ("signal … does not exist", S, ``), likely for a signal the kernel does not define. A signal name has a maximum length: `Name "%s" für Signalobject zu lang\nMax. %d Zeichen!` (S, ``): 34 characters for a `SET` name (D, ``).
- **What a savegame keeps of the script:**
  - the whole text (definitions and kernel; P);
  - one `NAME = value` line per signal (P for `SCHUETTIINITSIG`). That variables are saved with their current values is likely from the format strings of §1; the saved scripts have no variables, so it was not observed (OQ-123);
  - `[CAMARAPOS]` (P);
  - the timers, which live in `SKTIMER` (resurvey §4).

### 3.6 `[CAMARAPOS]`
- **Form:** `x,y`, one line; it is `0,0` in all 50 scenarios and in the seven quicksaves (P).
- **Meaning:** `CAMERA_MEMORY`'s slot (D, UI-MINIMAP-1 F4): the reader stores `x,y` in the script object `+0x64`/`+0x68` (AnnoScene ``..``), `CAMERA_MEMORY` writes the frame's camera there (``), `CAMERA_RECALL` moves the camera to it (frame command 3, ``), the writer saves it (``). It is not a start camera (OQ-122, OQ-638).

## 4. Conditions (P)
The query names a property of the subject. An optional string narrows it, and an optional comparison tests a count or value.

| Condition | Forms after the query (count) | Uses | Files | First file |
|---|---|---|---|---|
| `variable` | — (228), == bool (201) | 429 | 37 | endless01.sze |
| `OBJECT KILLED` | — (77) | 77 | 21 | S01_01_01.sze |
| `AREA TOUCHED_BY_SHIP_FROM` | "…" (53) | 53 | 9 | endless01.sze |
| `PLAYER DEAD` | — (30) | 30 | 7 | S01_02_01.sze |
| `AREA TOUCHED_BY_CONSTRUCTION` | "…" (30) | 30 | 3 | single33.sze |
| `TIMER_n` | > number (10), == number (8), < number (6) | 24 | 10 | S01_07_01.sze |
| `AREA TOUCHED_BY_SOLDIER_FROM` | "…" (26) | 26 | 5 | endless01.sze |
| `PLAYER INHABITANTCOUNT` | "…" > number (21), "…" < number (5) | 26 | 17 | S01_01_01.sze |
| `AREA TOUCHED_BY_SOLDIERS_FROM` | "…" (22) | 22 | 11 | S01_05_01.sze |
| `AREA TOUCHED_BY_OBJECT` | "…" (19) | 19 | 5 | S01_01_01.sze |
| `PLAYER WAR_STATUS` | "…" (15) | 15 | 7 | S01_01_01.sze |
| `OBJECT INHABITANTCOUNT` | "…" > number (9), "…" < number (4) | 13 | 3 | S01_05_01.sze |
| `AREA CONTAINS` | "…" > number (8) | 8 | 2 | S01_01_01.sze |
| `AREA SHIPCNT_FROM` | "…" > number (8) | 8 | 1 | single32.sze |
| `OBJECT OWNER` | == string (7) | 7 | 2 | S01_08_01.sze |
| `OBJECT WARECOUNT` | "…" > number (6) | 6 | 1 | Single_14.sze |
| `PLAYER BOUGHT` | "…" > number (5) | 5 | 5 | S01_01_01.sze |
| `PLAYER SHIPCNT` | > number (2), == number (2), < number (1) | 5 | 4 | S01_05_01.sze |
| `PLAYER SOLDIERCOUNT` | "…" < number (3), "…" == number (2) | 5 | 3 | S01_06_01.sze |
| `OBJECT CONTAINS` | "…" > number (5) | 5 | 1 | single30.sze |
| `PLAYER WARECOUNT` | "…" > number (4) | 4 | 2 | S01_05_01.sze |
| `PLAYER INHABITANT_AMOUNT` | > number (2), < number (2) | 4 | 4 | Single_15.sze |
| `PLAYER PAID_TRIBUTE_TO` | "…" (2) | 2 | 1 | S01_04_01.sze |
| `AREA SOLDIERCNT_FROM` | "…" < number (2) | 2 | 2 | S01_07_01.sze |
| `PLAYER SOLDIERLOST` | > number (2) | 2 | 2 | single31.sze |
| `PLAYER MAKES_PROFIT` | — (1) | 1 | 1 | S01_03_01.sze |
| `OBJECT HEALTH` | < number (1) | 1 | 1 | S01_11_01.sze |
| `PLAYER SHIPLOST` | > number (1) | 1 | 1 | single38.sze |
| `AREA TOUCHED_BY_ANYCITY` | — (1) | 1 | 1 | single42.sze |

String arguments of the conditions (P):
- **Player, object and area names** from the define sections.
- **`INHABITANTCOUNT`:** the levels `ALL` (17), `BUERGER` (9), `KAUFLEUTE` (6), `SIEDLER` (3), `ADEL` (3), `PIONIER` (1).
- **`SOLDIERCOUNT`:** `ALL` (3), `MOERSER` (1), `BEDIENER` (1).
- **`CONTAINS`** (13 uses) takes units and goods: `PIONIER` (6), `BOGENSCHUETZE`, `SCHWERTKAEMPFER`, `HOLZ`, `WERKZEUG`, `NAHRUNG`, `PELZE`, `HEILKRAEUTER` (1 each). `BOGENSCHUETZE` is not in the interpreter's unit-class block, which has `BOGEN` (§6).
- **`WARECOUNT`:** `EISENERZ` (6), `FLACHS` (3), `NAHRUNG` (1).
- **`"type@player"`:** `TOUCHED_BY_CONSTRUCTION "1210@HUMAN"`, a building type of a player (single33).
- **`"player@ware"`:** `BOUGHT "HUMAN@SALZ"`.
- **`"player@ware:n"`:** `SHIPCNT_FROM "HUMAN@WERKZEUG:1"` (single32).

**Goods in the scripts** (P; conditions and actions together, uses / files): `HEILKRAEUTER` 8/4, `EISENERZ` 6/1, `FLACHS` 6/1, `EISEN` 4/2, `WERKZEUG` 3/3, `NAHRUNG` 2/2, `SALZ` 2/1, `GEWUERZE` 2/2, and once each `HOLZ`, `PELZE`, `TABAK`, `TABAKWAREN`, `SCHWERT`, `SCHMUCK`, `GOLD`, `SEILE`. They are the `WARETYPE` names.

**Units in the scripts** (P): `PIONIER` (6), `BOGENSCHUETZE`, `SCHWERTKAEMPFER`, `MOERSER`, `BEDIENER` (1 each).

The interpreter's error messages (S) show some of its checks. They are shared by conditions and actions (`"… bei Bedingung: %d"` ends both):
- `"Kein THEN bei Bedingung: %d"` (no THEN);
- `"%s ist unbekannter Disastertyp bei Bedingung: %d"` (``, next to `DISASTER_AT`'s types);
- `"Anlage mit ID %d existiert nicht bei Bedingung: %d"` (``, next to `SETCONSTRUCTION_DRAWSTATE`);
- `"Menge muß Positiv sein bei Bedingung %d"` (count must be positive, ``);
- `"GOTO_SCREEN Zoom Value muß zwischen 0 und 3 sein bei Bedingung: %d"` (``);
- `"KILLPLAYER hat keinen \"SpielerNamen\" definiert bei Bedingung: %d"` (``);
- `"SE ScriptChunk im File ist defekt!"` (the script chunk is broken, ``).

## 5. Actions (P)

| Action | Argument types (count) | Uses | Files | First file |
|---|---|---|---|---|
| `QUESTLOG_SHOW` | (string, string, bool) 669 | 669 | 28 | S01_01_01.sze |
| `DISASTER_AT` | (number, number, string) 230 | 230 | 3 | single30.sze |
| `SET_UNIT_VISIBLE` | (string, bool) 117 | 117 | 7 | S01_01_01.sze |
| `PLAYVIDEO` | (string) 83 | 83 | 13 | S01_01_01.sze |
| `SHOWTEXT` | (string) 72 | 72 | 24 | S01_01_01.sze |
| `LOST` | (string) 36, (string, number) 19 | 55 | 21 | S01_01_01.sze |
| `ASSIGN_OBJECT` | (string, string) 53 | 53 | 7 | S01_08_01.sze |
| `QUESTLOG_DRAW` | () 42 | 42 | 11 | Single_10.sze |
| `WON` | (string) 29, (string, number) 6 | 35 | 35 | S01_01_01.sze |
| `SET_DIPLOMACY` | (string, string, number) 30 | 30 | 14 | S01_02_01.sze |
| `ATTACK_AREA` | (string, string) 27 | 27 | 5 | S01_02_01.sze |
| `SETCONSTRUCTION_DRAWSTATE` | (string, string, bool) 25 | 25 | 6 | endless01.sze |
| `TIMER_SET` | (number, number) 25 | 25 | 10 | S01_07_01.sze |
| `MINIMAP_ALERT` | (number, number) 23 | 23 | 7 | S01_01_01.sze |
| `SET_PROFILE` | (string, string, number) 16, (string, string, bool) 6 | 22 | 4 | S01_02_01.sze |
| `PLAYWAVE` | (string) 18 | 18 | 7 | endless01.sze |
| `TIMER_START` | (number) 17 | 17 | 10 | S01_07_01.sze |
| `WAKEUP` | (string) 17 | 17 | 3 | single30.sze |
| `TIMER_STOP` | (number) 16 | 16 | 8 | Single_08.sze |
| `GOTO_SCREEN` | (number, number, number) 13, (string, number) 1 | 14 | 13 | S01_01_01.sze |
| `FREEZE_CITY` | (string) 10 | 10 | 7 | S01_04_01.sze |
| `MONEY_ADD` | (string, number) 8 | 8 | 5 | endless01.sze |
| `MOVE_UNIT` | (string, string) 8 | 8 | 2 | S01_11_01.sze |
| `SET_PIONIER_ITEM` | (string, number, bool) 7 | 7 | 1 | single30.sze |
| `ATTACK_OBJECT` | (string, string, number) 6 | 6 | 1 | Single_24.sze |
| `SETWARELOG` | (string, string, string, string) 5 | 5 | 5 | S01_01_01.sze |
| `SET_FOR_BUY` | (string, string, number) 5 | 5 | 3 | S01_02_01.sze |
| `ASSIGN_ALL_SOLDIERS` | (string, string) 4 | 4 | 3 | single31.sze |
| `SETTRIBUTE` | (string, string, number, string, number, string, number) 2 | 2 | 1 | S01_04_01.sze |
| `CHEAT` | (string, string, number) 2 | 2 | 1 | S01_05_01.sze |
| `ADD_SCORE` | (string, number) 2 | 2 | 1 | Single_24.sze |
| `ADD_HEALTH` | (string, number) 2 | 2 | 1 | single30.sze |
| `SETCONSTRUCTION_DRAWSTATE_ALL` | (string, bool) 1 | 1 | 1 | endless01.sze |
| `BEAMUP` | (string) 1 | 1 | 1 | S01_01_01.sze |
| `BEAMDOWN` | (string) 1 | 1 | 1 | S01_02_01.sze |
| `KILLPLAYER` | (string) 1 | 1 | 1 | single30.sze |
| `SHOWMESSAGE` | (string) 1 | 1 | 1 | single41.sze |

Observed numeric arguments (P). The readings are likely; none is traced in the handlers:

| Action | Argument | Values | Reading |
|---|---|---|---|
| `DISASTER_AT(x, y, type)` | x, y | 200–756, 137–810 | tile position |
| `MINIMAP_ALERT(x, y)` | x, y | 120–970, 45–950 | tile position |
| `GOTO_SCREEN(x, y, z)` | z | 1, 2, 3 | zoom level; the interpreter allows 0–3 (S, ``) |
| `TIMER_SET(slot, value)` | slot, value | 0–4; 0–10,800 | timer slot; seconds |
| `SET_DIPLOMACY(a, b, n)` | n | −128, −127, 0, 30 | treaty or relation value |
| `SET_PROFILE(player, key, n)` | key, n | `COMPCAPS_*`; 0, 1, 2, 5 or `TRUE`/`FALSE` | an AI profile parameter of `COMPPROFIL2` (T18) |
| `MONEY_ADD(player, n)` | n | 2,000 – 10,000,000 | gold |
| `WON(player, n)`, `LOST(player, n)` | n | 8–20 | not traced |
| `SET_FOR_BUY(ware, player, n)` | n | 20–120 | price or amount |

The disaster types of `DISASTER_AT` (S, ``–``):

| Type | Uses | Files |
|---|---|---|
| `FIRE` | 158 | single40 |
| `VULCAN` | 70 | single40 (68), single30 (2) |
| `EARTHQUAKE` | 2 | single41 |
| `DROUGHT`, `PLAGUE` | — | known to the interpreter, unused |

### 5.1 State versus presentation (lockstep)
Read from their names, the conditions ask about simulation state: inhabitants, goods, money, units, areas, kills, treaties and timers (likely; the handlers were not traced). The unused `SELECTED_CURSORCONSTRUCTION` is likely the exception: by its name it asks about the local player's build cursor, which is UI state (OQ-123).

The actions split by what they change. The split is likely, read from the names and arguments; the handlers (O-16) decide.

**Simulation state:**
- `DISASTER_AT`, `MONEY_ADD`, `MONEY_SET`;
- `SET_DIPLOMACY`, `ADD_DIPLOMACY`, `SETTRIBUTE`;
- `ATTACK_AREA`, `ATTACK_OBJECT`, `KILLPLAYER`;
- `ASSIGN_OBJECT`, `ASSIGN_ALL_SOLDIERS`, `ASSIGN_ALL_SHIPS`, `MOVE_UNIT`, `SET_UNIT_VISIBLE`, `BEAMUP`, `BEAMDOWN`;
- `ADD_HEALTH`, `SUB_HEALTH`, `FREEZE_CITY`, `WAKEUP`, `SET_PROFILE`;
- `SETCONSTRUCTION_DRAWSTATE(_ALL)`, `UPGRADE_ENABLE`, `SET_PIONIER_ITEM`;
- `SET_FOR_BUY`, `SET_FOR_SELL`, `SETWARELOG`, `SET_REBELLION`;
- `CHEAT`, `ADD_SCORE`;
- the timers, `WON`, `LOST`, and every variable assignment.

**Presentation:** `QUESTLOG_SHOW`, `QUESTLOG_DRAW`, `PLAYVIDEO`, `PLAYWAVE`, `SHOWTEXT`, `SHOWMESSAGE`, `GOTO_SCREEN`, `MINIMAP_ALERT`, `CAMERA_MEMORY`, `CAMERA_RECALL`.

**Session:** `LOAD`, `SAVE`.

### 5.2 What the engine does with the mission commands
The handlers are untraced, so these are choices, not findings. Where noted (B) they follow the modding community's "Admiral Drakes Skriptbuch" (2016), which rests on trying the commands out. The state is saved with the world (header extension tag 9, `mission_state.hpp`).

| Command | In the engine |
|---|---|
| `QUESTLOG_SHOW` | saved per player and key. An entry the script never named is shown unless its text file marks it `***HIDE***` |
| `SHOWTEXT`, `QUESTLOG_DRAW`, `GOTO_SCREEN` | events for the display; zoom 1 is far, 2 middle, 3 near (B) |
| `WON`, `LOST` | the first one a player gets stays; the game can go on. The number of the second form is not used |
| `INHABITANTCOUNT` | residents at this level **or above** (B) of the player's largest city: the texts of these goals say "a city with", and only mission 16, with `INHABITANT_AMOUNT`, says "on these islands"; `ADEL` is the fifth level |
| `DEAD` | defeated, or without a ship and without a standing city |
| `KILLED`, `WARECOUNT` | with the enhanced rules a city counts as destroyed when its last warehouse and market are gone |
| `SETWARELOG(…, "CLEAR")`, `BOUGHT` | whole tons sold by ship from one player to the other since `CLEAR` |
| `SET_DIPLOMACY` | a negative value is war for both sides, 0 and above ends it (B) |
| `SET_PROFILE` | only `COMPCAPS_KAMPFTYP`: the low two bits are for fights at sea, the high two for land. The comments in S01_02 (1) and S01_07 (2) call both values the ship fight; (B) has 1 as land, 2 as sea |
| `SET_FOR_BUY` | n is the tons to buy up to (B), at the good's normal price |
| `ATTACK_AREA` | the target of the player's warships; they stay near their own cities while the sea bits of `KAMPFTYP` are 0 |
| `INHABITANT_AMOUNT` | residents of all the player's cities together |
| `MAKES_PROFIT` | the balance the city information shows, all cities and units, is 0 or more (B) |
| `WAR_STATUS` | the two are at war, whichever is named first (B) |
| `SHIPCNT`, `SOLDIERCOUNT` | ships; soldiers on land and on board, with `ALL` without scouts and mules |
| `SOLDIERCNT_FROM` | the player's soldiers on land in the area |
| `CONTAINS` of an area | units, or goods on ships and in packs, of the human players there |
| `TOUCHED_BY_SOLDIERS_FROM` | the same as `TOUCHED_BY_SOLDIER_FROM` (B) |
| `FREEZE_CITY` | the computer player builds nothing more in this city (B) |
| `MINIMAP_ALERT` | a notice; the place itself is not marked on the small map yet |
| `SHOWMESSAGE` | the same as `SHOWTEXT` (B) |
| `PLAYVIDEO` | the movie beside the scenario, else in the movie folder: a `.bik` file or a `.ddf` picture show (`<IMAGES>`, then per picture `<IMAGEPATH>`, `<IMAGETIME>` seconds, `<BLENDTIME>`, `<BLENDFLAGS>`, `<SOUND>`). The movies before and after a campaign mission (`SzNN.bik`, `SzNN_outro.bik`) are not named in the scripts |
| `BEAMDOWN` | the ships kept by the mission before arrive on the water of the area. Without any (the mission was chosen from the list), the human player gets what mission 1 asks for at its end, on a large warship |
| `BEAMUP` | the human player's ships in the area, with load, cannons and all aboard, are kept for the next mission; units standing on land are not |
| `OBJECT_FIGUR` | the number is the unit's place in the map's unit list, resolved once when the mission starts |
| `OBJECT_ANLAGE` | x and y are a tile of the building, often not its corner; without a building of the type there, the nearest one up to 3 tiles away is meant |
| `KILLED` of a unit or building | it is gone. What the map does not have at the start never counts as lost |
| `HEALTH` | the hit points themselves (B: `> 250` was tried on a scout, which has 350). For a lost unit neither `<` nor `>` holds. A volley that would sink a ship from above a mark the script asks about with `<` leaves it just below first: damage comes once a second, and S01_11 wants the flagship to give up, not to sink |
| `INHABITANTCOUNT` of an `OBJECT` | the residents at this level or above in that city; 0 once it counts as destroyed |
| `WARECOUNT` of a `PLAYER` | the good in all the player's cities together |
| `TOUCHED_BY_OBJECT` | the unit itself stands or sails in the area; aboard a ship it does not count |
| `SET_UNIT_VISIBLE` | a hidden unit leaves the world with everyone aboard and comes back where it was |
| `MOVE_UNIT` | an ordinary move to the middle of the area. A computer player leaves such a ship alone from then on |
| `ASSIGN_OBJECT` | units only, with their crew |
| `GOTO_SCREEN("UNIT", zoom)` | the place where the unit is |
| `CHEAT` | n tons more in the city's stock, up to its capacity; negative takes away (B) |
| `SETTRIBUTE(who, payer, gold, good, n, good, n)` | a demand the payer settles as a whole in the diplomacy window (B for the order of the arguments); the goods come from all the payer's cities |
| `PAID_TRIBUTE_TO` | the demand was settled |

The visit of the script ends after a branch that hides, shows, moves or hands over a unit or fills a stock; the world carries that out before the next condition is read.

`OBJECT .. OWNER == "PLAYER"` is true while the building stands in a city of that player. A building changes hands when its owner's warehouse or main market is taken over: the game's help pages say to destroy it almost completely and to build an own one over it, which hands over its service area. Ours takes a quarter of its strength as "almost"; siege weapons spare the buildings a script asks `OWNER` of.

In lockstep, two arrangements are possible:
- every client runs the script on identical state, in which case the conditions must read only synchronised state;
- or one machine runs it and turns the state-changing actions into commands.

The shipped multiplayer scenarios do not exist in this build, so the original's choice is open (resurvey §2.3).

## 6. The interpreter's names (S)
**The count.** The task's 284 names are the lines that `strings -n 4` prints for `AnnoScene.dll` (the whole file) and that match `^[A-Z][A-Z0-9_]+$`. `tools/bigbrother.py keywords` reproduces that count exactly.

**How roles are assigned:**
- **Used names:** by their use in the scripts (P).
- **Unused names:** by the block of the string table they stand in (likely). The interpreter keeps its names in contiguous blocks:
  - the reader (``–``);
  - the actions (``–``, ending in `SET`, `INITBLOCK`, `ELSE`, `IF`; the `COMPCAPS_*` parameters and the disaster types sit inside it);
  - the unit classes (``–``);
  - the conditions (``–``).

**Short names:** `IF`, `SET`, `ALL`, `WON` and `THEN` are shorter than 4 characters or embedded (`"-THEN"`), so the 284 miss them; they are listed with a note.

Script vocabulary: 159 of the 284, plus 5 shorter names. Used = in at least one shipped script (P); unused = only in the DLL (S).

| Name | Address | Role | Uses | Files | First file |
|---|---|---|---|---|---|
| `SIGNALS` | `` | section | 50 | 50 | 00_1024_easyentry_01.sze |
| `SCRIPT_KERNEL` | `` | section | 50 | 50 | 00_1024_easyentry_01.sze |
| `CAMARAPOS` | `` | section | 50 | 50 | 00_1024_easyentry_01.sze |
| `PLAYERMAPPER_DEFINE` | `` | section | 50 | 50 | 00_1024_easyentry_01.sze |
| `AREA_DEFINE` | `` | section | 50 | 50 | 00_1024_easyentry_01.sze |
| `OBJECT_DEFINE` | `` | section | 50 | 50 | 00_1024_easyentry_01.sze |
| `STARTUP` | `` | section | unused (S) |  |  |
| `THEN` | `` | statement (below the 4-character rule) | 308 | 37 | endless01.sze |
| `SET` | `` | statement (below the 4-character rule) | 271 | 37 | endless01.sze |
| `INITBLOCK` | `` | statement | 35 | 35 | endless01.sze |
| `ELSE` | `` | statement | 3 | 1 | single33.sze |
| `IF` | `` | statement (below the 4-character rule) | 308 | 37 | endless01.sze |
| `FALSE` | `` | value | 1217 | 37 | endless01.sze |
| `TRUE` | `` | value | 783 | 50 | 00_1024_easyentry_01.sze |
| `SCHUETTIINITSIG` | `` | internal signal (`TRUE` in scenarios, `FALSE` in saves; §3.5) | 50 | 50 | 00_1024_easyentry_01.sze |
| `OBJECT` | `` | condition subject | 109 | 22 | S01_01_01.sze |
| `AREA` | `` | condition subject | 169 | 21 | endless01.sze |
| `PLAYER` | `` | condition subject | 100 | 27 | S01_01_01.sze |
| `MONOPOLY_ON` | `` | condition query | unused (S) |  |  |
| `MONEY` | `` | condition query | unused (S) |  |  |
| `FINANCE_EXPANSES` | `` | condition query | unused (S) |  |  |
| `FINANCE_INCOME` | `` | condition query | unused (S) |  |  |
| `SELECTED_CURSORCONSTRUCTION` | `` | condition query | unused (S) |  |  |
| `KRIEGSPAKT_STATUS` | `` | condition query | unused (S) |  |  |
| `WAR_STATUS` | `` | condition query | 15 | 7 | S01_01_01.sze |
| `HANDELSPAKT_STATUS` | `` | condition query | unused (S) |  |  |
| `DEAD` | `` | condition query | 30 | 7 | S01_02_01.sze |
| `SOLDIERCOUNT` | `` | condition query | 5 | 3 | S01_06_01.sze |
| `MONUMENTCOUNT` | `` | condition query | unused (S) |  |  |
| `PLAYERKILLED` | `` | condition query | unused (S) |  |  |
| `SHIPKILLED` | `` | condition query | unused (S) |  |  |
| `SHIPLOST` | `` | condition query | 1 | 1 | single38.sze |
| `SOLDIERKILLED` | `` | condition query | unused (S) |  |  |
| `SOLDIERLOST` | `` | condition query | 2 | 2 | single31.sze |
| `STARTSKILL` | `` | condition query | unused (S) |  |  |
| `WARECOUNT` | `` | condition query | 10 | 3 | S01_05_01.sze |
| `SELLS` | `` | condition query | unused (S) |  |  |
| `BUYS` | `` | condition query | unused (S) |  |  |
| `MAKES_LOSS` | `` | condition query | unused (S) |  |  |
| `MAKES_PROFIT` | `` | condition query | 1 | 1 | S01_03_01.sze |
| `SHIPCNT` | `` | condition query | 5 | 4 | S01_05_01.sze |
| `SOLD` | `` | condition query | unused (S) |  |  |
| `BOUGHT` | `` | condition query | 5 | 5 | S01_01_01.sze |
| `MOOD` | `` | condition query | unused (S) |  |  |
| `PAID_TRIBUTE_TO` | `` | condition query | 2 | 1 | S01_04_01.sze |
| `INHABITANTMOOD` | `` | condition query | unused (S) |  |  |
| `INHABITANTCOUNT` | `` | condition query | 39 | 18 | S01_01_01.sze |
| `INHABITANT_AMOUNT` | `` | condition query | 4 | 4 | Single_15.sze |
| `CONSTRUCTIONCOUNT` | `` | condition query | unused (S) |  |  |
| `CAN_CONSTRUCTION` | `` | condition query | unused (S) |  |  |
| `HAS_CONSTRUCTION` | `` | condition query | unused (S) |  |  |
| `OWNER` | `` | condition query | 7 | 2 | S01_08_01.sze |
| `CONTAINS` | `` | condition query | 13 | 3 | S01_01_01.sze |
| `TOUCHED_BY_OBJECT` | `` | condition query | 19 | 5 | S01_01_01.sze |
| `TOUCHED_BY_CONSTRUCTION` | `` | condition query | 30 | 3 | single33.sze |
| `TOUCHED_BY_ANYCITY` | `` | condition query | 1 | 1 | single42.sze |
| `TOUCHED_BY_ANYSOLDIER` | `` | condition query | unused (S) |  |  |
| `TOUCHED_BY_SOLDIERS_FROM` | `` | condition query | 22 | 11 | S01_05_01.sze |
| `TOUCHED_BY_SOLDIER_FROM` | `` | condition query | 26 | 5 | endless01.sze |
| `TOUCHED_BY_SHIP_FROM` | `` | condition query | 53 | 9 | endless01.sze |
| `SOLDIERCNT_FROM` | `` | condition query | 2 | 2 | S01_07_01.sze |
| `SHIPCNT_FROM` | `` | condition query | 8 | 1 | single32.sze |
| `TOUCHED_BY_ANYSHIP` | `` | condition query | unused (S) |  |  |
| `HEALTH` | `` | condition query | 1 | 1 | S01_11_01.sze |
| `KILLED` | `` | condition query | 77 | 21 | S01_01_01.sze |
| `PLAYTIME` | `` | condition query | unused (S) |  |  |
| `TIMER_4` | `` | timer | 1 | 1 | single41.sze |
| `TIMER_3` | `` | timer | 1 | 1 | single41.sze |
| `TIMER_2` | `` | timer | 2 | 2 | single40.sze |
| `TIMER_1` | `` | timer | 13 | 4 | S01_07_01.sze |
| `TIMER_0` | `` | timer | 7 | 6 | Single_08.sze |
| `ADEL` | `` | inhabitant level (condition argument) | 3 | 1 | single42.sze |
| `KAUFLEUTE` | `` | inhabitant level (condition argument) | 6 | 5 | Single_06.sze |
| `BUERGER` | `` | inhabitant level (condition argument) | 9 | 9 | S01_02_01.sze |
| `SIEDLER` | `` | inhabitant level (condition argument) | 3 | 3 | S01_01_01.sze |
| `PIONIER` | `` | inhabitant level (condition argument); 6 of the 7 uses are a `CONTAINS` unit | 7 | 3 | S01_01_01.sze |
| `ALL` | `` | inhabitant level (condition argument; 17 `INHABITANTCOUNT`, 3 `SOLDIERCOUNT`) (below the 4-character rule) | 20 | 9 | S01_05_01.sze |
| `MEDICUS` | `` | unit class (condition argument) | unused (S) |  |  |
| `BEDIENER` | `` | unit class (condition argument) | 1 | 1 | S01_06_01.sze |
| `MUSKETEN` | `` | unit class (condition argument) | unused (S) |  |  |
| `ARMBRUST` | `` | unit class (condition argument) | unused (S) |  |  |
| `BOGEN` | `` | unit class (condition argument) | unused (S) |  |  |
| `MOERSER` | `` | unit class (condition argument) | 1 | 1 | S01_06_01.sze |
| `MUSKTIER` | `` | unit class (condition argument) | unused (S) |  |  |
| `KANONEN` | `` | unit class (condition argument) | unused (S) |  |  |
| `SOLDATCOUNT_BELAGERUNGSMASCHINE` | `` | unit class (condition argument) | unused (S) |  |  |
| `KATAPULT` | `` | unit class (condition argument) | unused (S) |  |  |
| `REITER` | `` | unit class (condition argument) | unused (S) |  |  |
| `LANZENTRAEGER_SCHWER` | `` | unit class (condition argument) | unused (S) |  |  |
| `LANZENTRAEGER_LEICHT` | `` | unit class (condition argument) | unused (S) |  |  |
| `SCHWERTKAEMPFER` | `` | unit class (condition argument) | 1 | 1 | S01_01_01.sze |
| `OBJECT_FIGUR` | `` | object kind (OBJECT_DEFINE) | 133 | 13 | S01_01_01.sze |
| `OBJECT_STADT` | `` | object kind (OBJECT_DEFINE) | 80 | 17 | S01_02_01.sze |
| `OBJECT_ANLAGE` | `` | object kind (OBJECT_DEFINE) | 37 | 8 | S01_04_01.sze |
| `SET_PIONIER_ITEM` | `` | action | 7 | 1 | single30.sze |
| `ASSIGN_ALL_SHIPS` | `` | action | unused (S) |  |  |
| `ASSIGN_ALL_SOLDIERS` | `` | action | 4 | 3 | single31.sze |
| `SUB_HEALTH` | `` | action | unused (S) |  |  |
| `ADD_HEALTH` | `` | action | 2 | 1 | single30.sze |
| `ASSIGN_OBJECT` | `` | action | 53 | 7 | S01_08_01.sze |
| `MOVE_UNIT` | `` | action | 8 | 2 | S01_11_01.sze |
| `CHEAT` | `` | action | 2 | 1 | S01_05_01.sze |
| `MONEY_ADD` | `` | action | 8 | 5 | endless01.sze |
| `MONEY_SET` | `` | action | unused (S) |  |  |
| `SETCONSTRUCTION_DRAWSTATE_ALL` | `` | action | 1 | 1 | endless01.sze |
| `SETCONSTRUCTION_DRAWSTATE` | `` | action | 25 | 6 | endless01.sze |
| `UPGRADE_ENABLE` | `` | action | unused (S) |  |  |
| `KILLPLAYER` | `` | action | 1 | 1 | single30.sze |
| `ADD_DIPLOMACY` | `` | action | unused (S) |  |  |
| `SET_DIPLOMACY` | `` | action | 30 | 14 | S01_02_01.sze |
| `SET_PROFILE` | `` | action | 22 | 4 | S01_02_01.sze |
| `FREEZE_CITY` | `` | action | 10 | 7 | S01_04_01.sze |
| `SET_REBELLION` | `` | action | unused (S) |  |  |
| `LOAD` | `` | action | unused (S) |  |  |
| `SAVE` | `` | action | unused (S) |  |  |
| `DISASTER_AT` | `` | action | 230 | 3 | single30.sze |
| `MINIMAP_ALERT` | `` | action | 23 | 7 | S01_01_01.sze |
| `PLAYVIDEO` | `` | action | 83 | 13 | S01_01_01.sze |
| `PLAYWAVE` | `` | action | 18 | 7 | endless01.sze |
| `SHOWMESSAGE` | `` | action | 1 | 1 | single41.sze |
| `SHOWTEXT` | `` | action | 72 | 24 | S01_01_01.sze |
| `LOST` | `` | action | 55 | 21 | S01_01_01.sze |
| `WON` | `` | action (below the 4-character rule) | 35 | 35 | S01_01_01.sze |
| `CAMERA_RECALL` | `` | action | unused (S) |  |  |
| `CAMERA_MEMORY` | `` | action | unused (S) |  |  |
| `ATTACK_OBJECT` | `` | action | 6 | 1 | Single_24.sze |
| `ATTACK_AREA` | `` | action | 27 | 5 | S01_02_01.sze |
| `SET_UNIT_VISIBLE` | `` | action | 117 | 7 | S01_01_01.sze |
| `BEAMDOWN` | `` | action | 1 | 1 | S01_02_01.sze |
| `BEAMUP` | `` | action | 1 | 1 | S01_01_01.sze |
| `TIMER_STOP` | `` | action | 16 | 8 | Single_08.sze |
| `TIMER_START` | `` | action | 17 | 10 | S01_07_01.sze |
| `TIMER_SET` | `` | action | 25 | 10 | S01_07_01.sze |
| `QUESTLOG_SHOW` | `` | action | 669 | 28 | S01_01_01.sze |
| `QUESTLOG_DRAW` | `` | action | 42 | 11 | Single_10.sze |
| `SETTRIBUTE` | `` | action | 2 | 1 | S01_04_01.sze |
| `SETWARELOG` | `` | action | 5 | 5 | S01_01_01.sze |
| `SET_FOR_BUY` | `` | action | 5 | 3 | S01_02_01.sze |
| `SET_FOR_SELL` | `` | action | unused (S) |  |  |
| `ADD_SCORE` | `` | action | 2 | 1 | Single_24.sze |
| `WAKEUP` | `` | action | 17 | 3 | single30.sze |
| `GOTO_SCREEN` | `` | action | 14 | 13 | S01_01_01.sze |
| `COMPCAPS_PIRATEATTACKALL` | `` | SET_PROFILE parameter | 6 | 1 | single34.sze |
| `COMPCAPS_SUSPEND` | `` | SET_PROFILE parameter | 12 | 1 | single41.sze |
| `COMPCAPS_BAULOGICOFF` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_ADDDIPLOMATIE` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_FIXDIPLOMATIE` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_SETHELPANLAGE` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_MINEISEN` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_MINBAUMAT` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_KAMPFTYP` | `` | SET_PROFILE parameter | 4 | 2 | S01_02_01.sze |
| `COMPCAPS_ZIELGRUPPE` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_MAXSTADT` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_LAGER` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_PROZENTE` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_TRANSPORT` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_HANDEL` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `COMPCAPS_TYP` | `` | SET_PROFILE parameter | unused (S) |  |  |
| `EARTHQUAKE` | `` | disaster type (DISASTER_AT) | 2 | 1 | single41.sze |
| `FIRE` | `` | disaster type (DISASTER_AT) | 158 | 1 | single40.sze |
| `DROUGHT` | `` | disaster type (DISASTER_AT) | unused (S) |  |  |
| `PLAGUE` | `` | disaster type (DISASTER_AT) | unused (S) |  |  |
| `VULCAN` | `` | disaster type (DISASTER_AT) | 70 | 2 | single30.sze |
| `CLEAR` | `` | argument value (SETWARELOG, SETTRIBUTE) | 8 | 6 | S01_01_01.sze |

Not script vocabulary (the rest of the 284):

| Block | Addresses | Count | Names |
|---|---|---|---|
| code bytes | ``–`` | 29 | `SUVW`, `SUV3`, `PWQV`, `RPVU`, `IQVS`, `QSUVW`, `PSUV`, `RWPS`, `RWPQ`, `QSUV`, `YDVW`, `SUVW3`, `QQSVW`, `QSVW`, `SVW3`, `NWVS`, `WVS3`, `PPPPPPPP`, `QQV3`, `FGQPS`, `VC20XC00U`, `SVWU`, `QQVW`, `YYPW`, `RPWV`, `QQSV`, `QQS3`, `PSSW`, `PPPP` |
| other data (no string table) | ``–`` | 3 | `PERT`, `HMXB`, `E0S0` |
| combat-tutorial object names (03T_Combat_01 OBJECT_DEFINE) | ``–`` | 30 | `SCHIFF_ATTACK`, `SOLDAT_BOGEN`, `SOLDAT_KAVAL`, `SOLDAT_SCHWERT`, `SOLDAT_LANZE`, `SOLDAT_SPIESS`, `SOLDAT_VICTIM_1`, `SOLDAT_VICTIM_2`, `SOLDAT_VICTIM_3`, `SOLDAT_VICTIM_4`, `SOLDAT_VICTIM_5`, `SOLDAT_PINOIER`, `SOLDAT_BEDIN_KATA1`, `SOLDAT_BEDIN_KATA2`, `SOLDAT_KATAPULT`, `SOLDAT_BEDIN_MOERSER`, `SOLDAT_MOERSER`, `SOLDAT_BEDIN_KANONE`, `SOLDAT_KANONE`, `SOLDAT_SANI`, `SOLDAT_WOUNDED`, `SOLDAT_WOUNDER`, `SOLDAT_FOR_TURM`, `SOLDAT_FEUERMACHER`, `SOLDAT_BELAGTURM`, `SOLDAT_BEDIN_BELAG1`, `SOLDAT_BEDIN_BELAG2`, `SOLDAT_SCHLEUSS1`, `SOLDAT_SCHLEUSS2`, `SOLDAT_SCHLEUSS3` |
| runtime library (KERNEL32, CRT error ids) | ``–`` | 13 | `KERNEL32`, `R6028`, `R6027`, `R6026`, `R6025`, `R6024`, `R6019`, `R6018`, `R6017`, `R6016`, `R6009`, `R6008`, `R6002` |
| profile chunk names (P: `PROFIL`, `USDAT`, `HELPPLAYER`, `SPEECH`, `VOLUME`, `SONGS`, `USGUID` are the chunks of the profile file the game writes, `docs/formats/user-dat.md`, T16) | ``–`` | 8 | `PROFIL`, `USDAT`, `HELPPLAYER`, `SPEECH`, `VOLUME`, `SONGS`, `SOGUID`, `USGUID` |
| scene and player chunk names (`sze.md`) with three `Texte.dat` section names (`COMPSPIELER_NAME`, `NATIVE_SPIELER`, `NATIVE_STADT`; `data-text.md`) and `PIRAT`, the island-file filter next to `"DUMMY.scp"` (`sze.md`). `PIRAT` also names the pirate player in 16 scripts' `[PLAYERMAPPER_DEFINE]` | ``–`` | 25 | `COMPSPIELER_NAME`, `WELT`, `SCENE`, `ANNOADDON1`, `ANNO`, `ENTRY`, `K_DATA`, `GUID`, `ALIASNAME`, `SPIELER`, `HEAD`, `BIGBROTHER`, `INFO`, `COMPUTER`, `COMP`, `INSEL5`, `SCHATZ`, `ERZE`, `ROHSTOFF`, `INSELLNK`, `COMPPROFIL2`, `AUFTRAGTEXT`, `PIRAT`, `NATIVE_SPIELER`, `NATIVE_STADT` |
| keys of the `SPIELER`/`COMP` record (AI parameters; T18, §11) | ``–`` | 16 | `CHEATLIMIT`, `SUSPEND`, `MINEISEN`, `MINBAUMAT`, `ZIELANZAHL`, `ZIELGRUPPE`, `MAXSTADT`, `HAUPTKLIMA`, `KAMPFTYP`, `SETTRIBUTSPERRE`, `OPTIONAL`, `PROZENTE`, `TRANSPORT`, `HANDEL`, `LAGER`, `FLAECHE` |
| discovery-tutorial area name (01Discover01 AREA_DEFINE) | ``–`` | 1 | `ERZ01` |

Total: 284 names = 159 script + 125 other.

## 7. Corrections to the second survey ( §2)
- **`SOLDAT_*` and `SCHIFF_ATTACK` are not the script's unit names.** They are the combat tutorial's object names, which the engine looks up by name (§3.1).
- **`HELPPLAYER` and `VOLUME` are not unused actions.** They are chunk names of the player profile (`SaveGame/<profile>/user.dat`).
- **`CHEATLIMIT` and `SETTRIBUTSPERRE` are not unused actions.** They are keys of the `SPIELER`/`COMP` record (``–``; T18).
- **`SOLDATCOUNT_BELAGERUNGSMASCHINE` is not a condition.** It stands among the unit classes, so it is likely a unit-class argument.
- **`MONOPOLY_ON` and `STARTSKILL` are not actions.** They stand in the condition block (likely conditions).
- **Disaster use:** 226 of the 230 `DISASTER_AT` calls are in one mission, single40 (`FIRE` 158, `VULCAN` 68). The rest are `VULCAN` 2 (single30) and `EARTHQUAKE` 2 (single41). `DROUGHT` and `PLAGUE` are unused.

## 8. Reference and checks
- `python -I tools/bigbrother.py check <files>`:
  - all 50 `.sze` files: 50/50 parsed and re-emitted byte-identically;
  - the seven quicksaves of T16: 7/7.
- `python -I -m doctest tools/bigbrother.py`: the grammar on a synthetic script of our own.
- `python -I tools/test_bigbrother.py`: the doctests, plus synthetic cases:
  - the tree of a synthetic script: values, argument kinds, areas, slots, the camera;
  - every byte is one token, and the Latin-1 round trip;
  - each rule of §2–§3 refused when broken;
  - the interpreter's reading (T19):
    - the grouping, with C precedence shown to differ;
    - `&&`'s skip and `||`'s full evaluation, and which block runs;
    - the statements without `;` that swallow the next one, swallow nothing, end in a comment's `;`, or have no `;` after them.

  With `ANNO1503_GAME_DIR` set, it also runs the corpus cases (skipped otherwise):
  - all 50 scripts re-emit byte-identically;
  - the counts of §3.4 and §4;
  - `[SIGNALS]` equals `SCHUETTIINITSIG = TRUE` followed by the `SET` variables in order;
  - `AnnoScene.dll` has 284 names;
  - the interpreter's reading of the corpus: 28 mixed conditions in 10 files, each different from the C reading; three block statements without `;`, one lost statement (`MINIMAP_ALERT`, S01_09_01).
- `dump [--full] <file>...` prints the tree, with the grouping of mixed conditions and the statements without `;` marked (the reference dump below). `vocab <files>` and `keywords <AnnoScene.dll> <files>` produce the counts and tables of §4–§6. `quirks <files>` lists the mixed conditions as grouped and the statements without `;` with what they swallow (§3.4).
- The synthetic fixtures: `fixtures/synthetic/bigbrother_synthetic/`, written by `python -I tools/bigbrother_fixtures.py` (our own text; `test_bigbrother.py` checks that the committed files are its output).

### C++ reader: `anno::formats::bigbrother` (T20 stage 1)
- `src/formats/include/anno/formats/bigbrother.hpp`:
  - `parse` returns the tree or an `Error` with the byte offset, the line (1-based, in LF bytes) and the reason;
  - `emit` gives back the bytes (every byte is in one token);
  - `find_payload` finds the chunk in a scenario or a savegame;
  - `grouped` and `read_on` are the interpreter's reading of §3.4. No evaluation.
- **No limits compiled in:** the six section names of §3, the three object kinds of §3.1 and the three subjects of §3.4 are tables; numbers are kept as written. The names of §4–§6 are not known to the reader: a call is a name plus values.
- **One limit, an option:** `Options::max_condition_depth` (default `kMaxConditionDepth` = 256; the reference's `MAX_CONDITION_DEPTH`). It bounds how deep a condition nests: along any path of its grouping, the connectives plus the parentheses.
  - **Reason:** the parser and every walk of a condition recurse once per level. So does the interpreter (`` recurses on each connective and group). Without a bound, a deep modded script would overflow the stack instead of being refused.
  - **The corpus needs 21** (P).
- **Tests:** `src/formats/tests/bigbrother_test.cpp` (synthetic) and `bigbrother_corpus_test.cpp` (`ANNO1503_GAME_DIR`). The corpus case asserts:
  - 50/50 byte-identical;
  - the counts of §3.4, plus 4 statements without `;`, 1 call without `()`, 24 timer and 429 variable primaries, 1,273 comments, 147 variables and 37 scripts with statements;
  - `[SIGNALS]` as in §3.5;
  - 28 mixed conditions in 10 files, each guarded by its first term and different from C's reading;
  - the three block statements without `;` and the one lost statement.

  Its output names files and counts only.
- `tools/agree.py --commands bigbrother`: `anno-dump bigbrother [--full]` prints the same bytes as `tools/bigbrother.py dump [--full]`. It runs on the synthetic fixtures (the accepted ones, then all with the refused ones) and, with the game dir, on the 50 `.sze`.

### Reference dump
`anno-dump bigbrother [--full] <file.sze|file.sav>...` and `python3 tools/bigbrother.py dump [--full] <file>...` print:
```text
# <path>
SCRIPT bytes=<n> tokens=<n> sections=<n> crlf=<n> lf=<n>
[OBJECT_DEFINE]
  <kind> "<name>" <n>[,<n>,<n>]                     one per line
[AREA_DEFINE]
  "<name>" <a>,<b>,<c>,<d>
[PLAYERMAPPER_DEFINE]
  "<name>" <slot>
[SCRIPT_KERNEL]
  INITBLOCK
    CALL <name>(<v>, ...)[  (no ())][  (no ;)][  <read-on note>][  (LOST: read into the statement before)]
    <name> = <v>[  (no ;)][  <read-on note>][  (LOST: ...)]
  SET <name> = <v>[  (no ;)]
  IF <condition (describe): terms blank-separated, in parentheses> THEN
     grouped by the interpreter: <grouping>          only for a mixed condition
    <statements>
  ELSE
    <statements>
[SIGNALS]
  <name> = TRUE|FALSE
[CAMARAPOS]
  <x>,<y>
[<OTHER>]  (not read: <n> tokens kept)               <n> without the header
TOKEN <offset> <NEWLINE|WS|COMMENT|SECTION|STRING|NUMBER|IDENT|OP> <text>   --full: every token
```
- **Read-on notes:**
  - `(reads on to the ';' at offset <n>; loses <k> statement(s))`;
  - `(the interpreter refuses the kernel: no ';' follows)`.
- **Values:** kernel values print as written, strings with their quotes. Every define number (objects, areas, slots, the camera) prints as its decimal value (`-0`, `007` print `0`, `7`).
- **Escaping:** in every line but `# <path>` (printed as given), each byte outside printable ASCII, and `\`, prints as `\xHH`. So a script's text is ASCII on every platform.
- **Refusals:** a file whose script is refused, or that has no single `BIGBROTHER` chunk, prints `NOPARSE` (the reason goes to stderr), and the exit code is 1. A file that cannot be read prints nothing on stdout (`<path>: cannot read` on stderr), and the exit code is 1.
