# Player profile (`SaveGame/<profile>/user.dat`)

**Status:** partial — layout of the default profile complete; some value meanings open (OQ-111).

## Files covered
- Glob: `SaveGame/*/user.dat`
- Count in GOG 2.0.0.5: 0 shipped (the install has no `SaveGame` folder). The game creates `SaveGame/ANNOnymous/user.dat` (216 bytes) at its first start; `ANNOnymous` is the default profile name. After that first start the base prefix's `user.reg` (`/root/anno/prefix/user.reg` in the AnnoHarness distro, read 2026-10-22) holds `[Software\\Max-Design\\Anno1503]` `"AKTPLAYER"="ANNOnymous"`. The strings `AKTPLAYER`, `ANNOnymous` and `%s\SaveGame\%s` sit together in `AnnoFrame.dll` (file offset `0x95c64`, next to `tFrameStartupProfile` RTTI), and `1503Startup.exe` has `AKTPLAYER` near `Software\Max-Design\Anno1503` (`0xec30`, `0xebcd`). That the game reads the value to choose the active profile is likely but not traced (OQ-111). The evidence below is that file, created by the first start in the Wine runner's base copy (2026-10-22).
- Related formats: [`chunk-container.md`](chunk-container.md) (generic chunks: 12-byte NUL-padded name, `u32` size, payload)

## Identification
- Root chunk `USDAT` holding one `PROFIL` container. P: the default profile the game created at its first start.
- Rewritten by the game at once when the in-game Music and Speech volume sliders were moved (two observed changes, Wine runner 2026-10-22, T16); whether every option change writes it is not checked.

## Layout
All integers little-endian. Offsets are relative to each chunk's payload.

| Chunk | Size | Type | Meaning | Evidence |
|---|---|---|---|---|
| `USDAT` | 200 | container | the profile file | P |
| `PROFIL` | 184 | container | one profile | P |
| `USGUID` | 16 | bytes | profile GUID; the human player's object holds the same 16 bytes at player `+0x64` | P; running game (T16, player object) |
| `SONGS` | 72 | 18 × (`u16` song id, `u16` enabled) | the in-game Music tab's playlist and its ticks; ids 2…19, all enabled | P; Music tab shows a ticked list |
| `VOLUME` | 8 | 2 × `i32` | the Music and Speech volume sliders: `0` = slider at the right end (full, the default), `-250` = slider at the left end. Which value is which, and how `-250` maps to DirectSound attenuation | P + experiment (both sliders dragged fully left: `0, 0` → `-250, -250`); order and scale ? OQ-111 |
| `SPEECH` | 4 | `u32` | which advisor speech messages play; the Speech tab lists 11 ticked categories, the default file holds `0xffffffff` | P; bit assignment ? OQ-111 |
| `HELPPLAYER` | 4 | `u32` | `1` in the default file; meaning not traced | P; ? OQ-111 |

## Status
- No engine parser yet (OPEN1503 uses its own settings file rather than modifying legacy profiles).
