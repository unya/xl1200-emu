# Symbolics XL1200 (Genera 8.3) Keyboard & Mouse Reference

From-scratch SDL3 scancode mapping (`emu/src/ui/keymap.c`, routed by `emu/src/ui/sdl_console.c`) against authentic Symbolics 88-key SLB key numbers (`0o000`–`0o127`, `sys/console.lisp`).

- **Window-Manager Safe**: `Win` (`LGUI` / `RGUI`) and `PrtSc` (`PRINTSCREEN`) are **never required** (if your WM passes `Win` through, `LGUI`/`RGUI` still act as fallback `Left-Super`/`Right-Super`, and `NumLock` is left free for OS use).
- **Topre Realforce 104UG-HiPro**: **88 / 88** physical Symbolics keys directly reachable.
- **ASUS ROG Zephyrus G14**: All Symbolics function keys, punctuation (including `:`, `|`, `}`, `{`, `[`, `]`), Greek/math `Symbol`-layer glyphs, and all 5 bucky-bit modifier families (`Control`, `Meta`, `Super`, `Hyper`, `Symbol`, plus `Shift`, `Caps-Lock`, `Mode-Lock`, `Repeat`) are directly reachable (`79 / 88` unique scan codes; only left/right duplicate halves and user-reserved `Square`/`Circle`/`Triangle` live on Realforce's Numpad).

> Printable 2-page visual cheat sheet: open [`docs/keyboard-reference.html`](keyboard-reference.html) in a browser and print (`Ctrl+P`, **Landscape**, **Background graphics ON**).

---

## 1. Mouse Capture, Top Menu Bar & Passive LED Bezel

The GUI window separates interactive controls into a **28px `microui` top menu bar** (auto-hidden in fullscreen) while keeping the **28px XL1200 hardware LED bezel** strictly passive so `.y4m` recordings and screenshots remain pure hardware captures:

| Control | Action |
|---|---|
| **Left-Click inside VRAM display** *(when powered on, unpaused, and no menu/window hovered)* | Enter relative hardware mouse capture (`CAP` badge lights cyan on the LED bezel) |
| **Uncaptured Multi-Head Mouse (`--vme-ivpv`)** *(when `XL1200-EMU` activates `PV_CTRL_ABS_MOUSE_EN`)* | Host pointer tracks directly across monochrome and VME color windows without click-to-capture, including 3-button clicks and scroll wheel |
| **Tap `Right-Ctrl` alone** *(press & release with no other key/click)* | Release mouse capture cleanly |
| **Hold `Right-Ctrl` + key or mouse click** | Sends **`Hyper`** (`Right-Hyper`, `0016`) chord **without** dropping mouse capture |
| **3-Button Symbolics Mouse** | Host Left = L, Middle = M, Right = R *(emits SLB `%TYPE-MOUSE-SWITCH` / `%TYPE-MOUSE-MOVE`)* |
| **`F11`** *(when uncaptured and no UI textbox is focused)* | Toggle fullscreen mode (hides the 28px top menu bar; also available under **View → Toggle Fullscreen (F11)**) |
| **Top Menu Bar: `Machine`** | **Configure Machine...** (Machine Setup: Identity & NVRAM, Firmware & Memory w/ split PROM `115988`+`115989` pickers, RAM banks up to 776 MW, VME cards & Console Audio, **Save & Power On**), Open/Save `.scm`, **Power On** / **Pause / Resume**, **Send NMI (Drop to FEP)**, **Warm VME Reset**, **Cold Power Reset**, **Quit** |
| **Top Menu Bar: `Media`** | **Configure SCSI Disks...**, **Disk & Image Tools...** (SCSI Targets `0..6`, Attach/Detach, 2-click overlay Commit/Reset, FEPFS/blank/tape creation, MacIvory/VHD conversion & inspection), plus quick **CD-ROM (ID 4)** and **Tape (ID 5)** Insert/Create/Eject |
| **Top Menu Bar: `Net & Serial`** | **Network & Serial...** (`libslirp` User NAT / Linux TAP / Off, `hostfwd` rules, and live DUSCC Ch.A / Ch.B serial backend configuration) |
| **Top Menu Bar: `Actions` / `Debug` / `View`** | Custom `s7` `(define-action ...)` entries & script loader; **Debug & Snapshots** / **`s7` Lisp REPL** / `.snap` / `.y4m` / **`Save Bug Dump (.zip)...`** / hot-reload; **Fullscreen**, **Overscan Trim**, **Status LED Bezel**, **Large UI Font (18px)**, **Video Recording...**, **Keyboard Mapping...**, **Show Color Monitor**, **B&W Console (Debug)** *(in `--color-primary` mode)*, and **Mute Console Audio** |
| **Top Menu Bar Right Controls** | Active `s7` task spinner + **`[Stop Task]`**, crimson **`[Stop REC mm:ss]`** *(while recording)*, **`[Bug Dump]`**, **`[Power On]`** / **`[Pause]`** / **`[Resume]`**, **`[KM:<TAG>]`** quick keymap switcher, and capture/power status hint |
| **Passive 28px Hardware LED Bezel** *(bottom)* | Displays `PANEL PWR`, `MAIN FAULT/RUN/U1/U0`, `I/O +12V/RCV/CD/XMT/SCSI` LEDs and passive status pills (`CAP`, `POWER OFF`/`PAUSED`/`HALT`, `LED:0xX`, `NET:*`, `TAPE`/`TP:-`, `CD`/`CD:-`, `DISK:*`, `KM:<TAG>`) |

> Headless and IPC control equivalents are available via `./scripts/xl1200-ctl.sh` (Unix) and `python3 scripts/xl1200-ctl.py` (Linux/macOS/Windows: `keymap`, `keymap list`, `keymap set <name>`, `power-reset`, `reset`, `nmi`, `scsi attach/detach`, `audio`, `vme-list`, `pv-status`, etc.).

---

## 2. Unified Key Map (Both Keyboards)

### Bucky-Bit Modifiers & Locks

| Symbolics Key | Octal | Zephyrus G14 & Main Block | Realforce 104 Extra Alias |
|---|---|---|---|
| **Left-Shift** / **Right-Shift** | `0030` / `0025` | `Left Shift` / `Right Shift` | `Left Shift` / `Right Shift` |
| **Caps-Lock** | `0001` | `Caps Lock` | `Caps Lock` |
| **Left-Control** | `0013` | `Left Ctrl` | `Left Ctrl` |
| **Right-Control** | `0004` | *(Use `Left Ctrl` — identical in Lisp)* | `Numpad 9` |
| **Left-Meta** (`m-`) | `0003` | `Left Alt` | `Left Alt` |
| **Right-Meta** | `0015` | *(Use `Left Alt`)* | `Numpad 6` |
| **Right-Super** (`s-`) | `0005` | `Right Alt` | `Right Alt` *(or `RWin`)* |
| **Left-Super** | `0012` | *(Use `Right Alt`)* | `Numpad 5` *(or `LWin`)* |
| **Right-Hyper** (`h-`) | `0016` | `Right Ctrl` *(hold to chord, tap to ungrab mouse)* | `Right Ctrl` |
| **Left-Hyper** | `0002` | *(Use `Right Ctrl`)* | `Numpad 4` |
| **Left-Symbol** | `0011` | `←` (Left Arrow) | `←` (Left Arrow), `Numpad 7` |
| **Right-Symbol** | `0036` | *(Use `←`)* | `Menu` (`App`), `Numpad 8` |
| **Mode-Lock** | `0007` | `↑` (Up Arrow) | `Scroll Lock`, `↑` (Up Arrow) |
| **Repeat** | `0026` | `↓` (Down Arrow) | `Pause`, `Numpad +`, `↓` (Down Arrow) |

### Navigation & Editing Cluster

| Symbolics Key | Octal | Zephyrus G14 | Realforce 104UG-HiPro | Role in Genera / FEP |
|---|---|---|---|---|
| **Rubout** | `0040` | `BackSpace` | `BackSpace` | Delete character before cursor |
| **Backspace** *(overstrike)* | `0077` | `Delete` | `Delete`, `Numpad .` | Cursor left / overstrike backspace (NOT Rubout!) |
| **Line** | `0057` | `Fn + ←` (`Home`) | `Home`, `Numpad Enter` | Newline & indent in ZMacs (`LF`) |
| **End** | `0017` | `Fn + →` (`End`), or `F10` | `End`, `F10` | Accept / terminate input or form |
| **Page** | `0067` | `Fn + ↑` (`PgUp`) | `Page Up` | Form feed / clear / page view |
| **Scroll** | `0006` | `Fn + ↓` (`PgDn`) | `Page Down` | Scroll forward (`m-Scroll` = backward) |
| **\| / }** *(Vertical Bar / Right Brace)* | `0117` | **`→` (Right Arrow)** | `Insert`, **`→`**, `Numpad /` | Unshifted `\|`, **Shifted `}`** |

### Function Row (`F1`–`F12`)

| PC Key | Symbolics Key | Octal | Genera Function |
|---|---|---|---|
| **`F1`** | **Select** | `0010` | Activity prefix (`Select L` Listener, `E` ZMacs, `P` Peek, `D` DocEx, `N` Namespace, `?` help) |
| **`F2`** | **Function** | `0060` | FEP / Hardware prefix (`h-c-Function` = `RCtrl+LCtrl+F2` drops to FEP!) |
| **`F3`** | **Network** | `0050` | Network / Telnet-Terminal escape prefix |
| **`F4`** | **Local** | `0000` | Console hardware chords (`Local-G` bell, `Local-B`/`D` brightness) |
| **`F5`** | **Resume** | `0127` | Continue from Debugger error / break frame |
| **`F6`** | **Abort** | `0027` | Throw out one level (`c-Abort`, `m-Abort`, `c-m-Abort`) |
| **`F7`** | **Suspend** | `0126` | Asynchronous break into Debugger (`m-Suspend` = immediate) |
| **`F8`** | **Help** | `0037` | Print contextual help (`Symbol + F8` = Symbol Key Help) |
| **`F9`** | **Complete** | `0047` | Command / symbol completion |
| **`F10`** | **End** | `0017` | Alternate `End` key without `Fn` on laptops |
| **`F11`** | **Clear-Input** *(captured)* / **Fullscreen** *(uncaptured)* | `0125` | Erase current type-in line (captured) or toggle fullscreen (uncaptured) |
| **`F12`** | **Refresh** | `0121` | Redraw / refresh screen |

---

## 3. Non-ANSI Punctuation Differences (Read This First!)

Because the Symbolics keyboard places Lisp parentheses unshifted and puts `[` `]` `{` `}` on shifted/extra keys, note these physical positions:

| Want to type | On PC Keyboard press | Symbolics Physical Key (`Octal`) |
|---|---|---|
| **`(`** | `Shift + 9` OR unshifted `[` | `9 / (` (`0114`) or `( / [` (`0076`) |
| **`)`** | `Shift + 0` OR unshifted `]` | `0 / )` (`0105`) or `) / ]` (`0066`) |
| **`[`** | **`Shift + [`** *(shifted `[`!)* | `( / [` (`0076`) |
| **`]`** | **`Shift + ]`** *(shifted `]`!)* | `) / ]` (`0066`) |
| **`\`** | Unshifted `\` | `\ / {` (`0107`) |
| **`{`** | `Shift + \` | `\ / {` (`0107`) |
| **`\|`** | **`→`** (or `Insert` / `Numpad /`) | `\| / }` (`0117`) |
| **`}`** | **`Shift + →`** (or `Shift + Insert` / `Shift + Numpad /`) | `\| / }` (`0117`) |
| **`:`** | `Shift + ;` OR `Numpad *` | `; / :` (`0045`) or dedicated `:` (`0100`) |
| **`±`** | `Symbol + Shift + ;` OR `Symbol + Numpad *` | `Plus-Minus` (`0o14`) |

---

## 4. Topre Realforce 104UG-HiPro Numpad Map

NumLock state does not matter (`NUMLOCKCLEAR` is ignored; numeric pad keys always emit fixed scancodes):

```text
+-----------+-----------+-----------+-----------+
| NumLock   | /         | *         | -         |
| (OS free) |  | / }    |  : (ded.) | Clear-Inp |
+-----------+-----------+-----------+-----------+
| 7         | 8         | 9         | +         |
| L-Symbol  | R-Symbol  | R-Control | Repeat    |
+-----------+-----------+-----------+           |
| 4         | 5         | 6         |           |
| L-Hyper   | L-Super   | R-Meta    |           |
+-----------+-----------+-----------+-----------+
| 1         | 2         | 3         | Enter     |
| Square    | Circle    | Triangle  | Line (LF) |
+-----------+-----------+-----------+           |
| 0                     | .         |           |
| Space                 | Backspace |           |
+-----------------------+-----------+-----------+
```

- Realforce Navigation 6-pack: `Ins` = `| / }`, `Home` = `Line`, `PgUp` = `Page`, `Del` = `Backspace`, `End` = `End`, `PgDn` = `Scroll`.
- Realforce Top-Right: `PrtSc` = *(OS/WM reserved)*, `ScrLk` = `Mode-Lock`, `Pause` = `Repeat`.
- Realforce Bottom-Right: `RAlt` = `Right-Super`, `RWin` = *(WM reserved, fallback `Right-Super`)*, `Menu` = `Right-Symbol`, `RCtrl` = `Right-Hyper`.

---

## 5. `Symbol`-Layer Math & Greek Character Chart

Hold **`Symbol`** (`←` on both keyboards; also `Menu`, `KP 7`, or `KP 8` on Realforce), optionally with `Shift`, and press the key shown (`sys/console.lisp:1137-1226`, `sys2/character-sets.lisp:229-380`):

| Key | `Symbol + Key` | `Symbol + Shift + Key` |
|---|---|---|
| **`Q`** | `∧` (*And-sign*) | — |
| **`W`** | `∨` (*Or-sign*) | — |
| **`E`** | `∩` (*Intersection*) | `ε` (*Epsilon*) |
| **`R`** | `∪` (*Union*) | — |
| **`T`** | `⊂` (*Subset*) | — |
| **`Y`** | `⊃` (*Right-Horseshoe* / Superset) | — |
| **`U`** | `∀` (*For-All*) | — |
| **`I`** | `∞` (*Infinity*) | — |
| **`O`** | `∃` (*There-Exists*) | — |
| **`P`** | `∂` (*Partial-Delta*) | `π` (*Pi*) |
| **`A`** | — | `α` (*Alpha*) |
| **`D`** | — | `δ` (*Delta*) |
| **`G`** | `↑` (*Up-Arrow*) | `γ` (*Gamma*) |
| **`H`** | `↓` (*Down-Arrow*) | — |
| **`J`** | `←` (*Left-Arrow*) | — |
| **`K`** | `→` (*Right-Arrow*) | — |
| **`L`** | `↔` (*Double-Arrow*) | `λ` (*Lambda*) |
| **`B`** | — | `β` (*Beta*) |
| **`8 / *`** | — | `⊗` (*Circle-X* / Tensor) |
| **`- / _`** | `¬` (*Not-sign*) | — |
| **`= / +`** | `≠` (*Not-Equals*) | `⊕` (*Circle-Plus*) |
| `` ` / ~ `` | `≡` (*Equivalence*) | — |
| **`;` / `:`** | `±` on `KP *`; — on `;` | `±` (*Plus-Minus* on `Shift+;` / `KP *`) |
| **`' / "`** | `·` (*Center-Dot*) | — |
| **`, / <`** | `≤` (*Less-Or-Equal*) | — |
| **`. / >`** | `≥` (*Greater-Or-Equal*) | — |
| **`/ / ?`** | `∫` (*Integral*) | — |
| **`Esc`** | `◊` (*Lozenge* / `Alt`) | `◊` (*Lozenge*) |
| **`Help` (`F8`)** | `Symbol-Help` (pop up key guide) | `Symbol-Help` |

---

## 6. Essential Genera 8.3, ZMacs & FEP Chords

| Chord | PC Keys (Both Keyboards) | Effect |
|---|---|---|
| **`h-c-Function`** | `RCtrl + LCtrl + F2` | Drop out of Genera to **FEP Command:** prompt |
| **`Abort`** | `F6` | Abort current command / prompt |
| **`c-Abort` / `m-Abort`** | `LCtrl+F6` / `LAlt+F6` | Immediate abort (`m-` throws out of all levels) |
| **`Suspend`** | `F7` | Enter interactive Debugger (`c-m-Suspend` = immediate) |
| **`Resume`** | `F5` | Proceed / continue from error or break |
| **`Select` + key** | `F1`, then `L` / `E` / `P` / `D` / `N` / `F` / `C` / `T` / `?` | Switch to Listener (`L`), ZMacs (`E`), Peek (`P`), DocEx (`D`), Namespace (`N`), File Maint (`F`), Converse (`C`), Terminal (`T`), help (`?`); add `LCtrl+letter` to create a fresh window |
| **`Local-G`** | `F4 + G` | Sound XL1200 console audio bell |
| **`Scroll` / `m-Scroll`** | `Fn+↓` (`PgDn`) / `LAlt + PgDn` | Scroll forward / backward by screens |
| **`End` / `Complete`** | `Fn+→` or `F10` / `F9` | Accept input / complete symbol or filename |
| **`Clear-Input` / `Refresh`** | `F11` *(captured)* / `F12` | Clear input line / repaint entire display |

---

## 7. Complete 88-Key Physical Octal Audit (`0o000`–`0o127`)

| Octal | Symbolics Key | PC Scancode(s) | Octal | Symbolics Key | PC Scancode(s) |
|---|---|---|---|---|---|
| `000` | `Local` | `F4` | `044` | `k / K` | `K` |
| `001` | `Caps-Lock` | `CapsLock` | `045` | `; / :` | `;` |
| `002` | `Left-Hyper` | `KP 4` | `046` | `Return` | `Enter` |
| `003` | `Left-Meta` | `LAlt` | `047` | `Complete` | `F9` |
| `004` | `Right-Control` | `KP 9` | `050` | `Network` | `F3` |
| `005` | `Right-Super` | `RAlt`, (`RWin`) | `051` | `a / A` | `A` |
| `006` | `Scroll` | `PgDn` (`Fn+↓`) | `052` | `d / D` | `D` |
| `007` | `Mode-Lock` | `↑`, `ScrollLock` | `053` | `g / G` | `G` |
| `010` | `Select` | `F1` | `054` | `j / J` | `J` |
| `011` | `Left-Symbol` | `←`, `KP 7` | `055` | `l / L` | `L` |
| `012` | `Left-Super` | `KP 5`, (`LWin`) | `056` | `' / "` | `'` |
| `013` | `Left-Control` | `LCtrl` | `057` | `Line` | `Home` (`Fn+←`), `KP Enter` |
| `014` | `Space` | `Space`, `KP 0` | `060` | `Function` | `F2` |
| `015` | `Right-Meta` | `KP 6` | `061` | `w / W` | `W` |
| `016` | `Right-Hyper` | `RCtrl` | `062` | `r / R` | `R` |
| `017` | `End` | `End` (`Fn+→`), `F10` | `063` | `y / Y` | `Y` |
| `020` | `z / Z` | `Z` | `064` | `i / I` | `I` |
| `021` | `c / C` | `C` | `065` | `p / P` | `P` |
| `022` | `b / B` | `B` | `066` | `) / ]` | `]` |
| `023` | `m / M` | `M` | `067` | `Page` | `PgUp` (`Fn+↑`) |
| `024` | `. / >` | `.` | `070` | `Tab` | `Tab` |
| `025` | `Right-Shift` | `RShift` | `071` | `q / Q` | `Q` |
| `026` | `Repeat` | `↓`, `Pause`, `KP +` | `072` | `e / E` | `E` |
| `027` | `Abort` | `F6` | `073` | `t / T` | `T` |
| `030` | `Left-Shift` | `LShift` | `074` | `u / U` | `U` |
| `031` | `x / X` | `X` | `075` | `o / O` | `O` |
| `032` | `v / V` | `V` | `076` | `( / [` | `[` |
| `033` | `n / N` | `N` | `077` | `Backspace` | `Delete`, `KP .` |
| `034` | `, / <` | `,` | `100` | `:` *(ded.)* | `KP *` |
| `035` | `/ / ?` | `/` | `101` | `2 / @` | `2` |
| `036` | `Right-Symbol` | `Menu`, `KP 8` | `102` | `4 / $` | `4` |
| `037` | `Help` | `F8` | `103` | `6 / ^` | `6` |
| `040` | `Rubout` | `BackSpace` | `104` | `8 / *` | `8` |
| `041` | `s / S` | `S` | `105` | `0 / )` | `0` |
| `042` | `f / F` | `F` | `106` | `= / +` | `=` |
| `043` | `h / H` | `H` | `107` | `\ / {` | `\` |
| `110` | `1 / !` | `1` | `120` | `Escape` | `Esc` |
| `111` | `3 / #` | `3` | `121` | `Refresh` | `F12` |
| `112` | `5 / %` | `5` | `122` | `Square` | `KP 1`, (`F13`) |
| `113` | `7 / &` | `7` | `123` | `Circle` | `KP 2`, (`F14`) |
| `114` | `9 / (` | `9` | `124` | `Triangle` | `KP 3`, (`F15`) |
| `115` | `- / _` | `-` | `125` | `Clear-Input` | `F11`, `KP -` |
| `116` | `` ` / ~ `` | `` ` `` | `126` | `Suspend` | `F7` |
| `117` | `\| / }` | `→`, `Insert`, `KP /`, (`ISO \`) | `127` | `Resume` | `F5` |

---

## 8. Switchable Keymap Profiles (`emu/src/ui/keymap.c`)

Nine keyboard profiles are available via `IvoryKeymapId` (`emu/include/ivory_keymap.h`) — switchable live from the top menu bar (**`[KM:<TAG>]`** or **View → Keyboard Mapping...**), via `--keymap <name>` / `--list-keymaps`, via `:keymap` in `xl1200.scm`, or via `scripts/xl1200-ctl.sh keymap set <name>`:

| ID | CLI Name (`aliases`) | Badge | Profile | Reference Source |
|---|---|---|---|---|
| `0` | `xl1200` (`default`, `xl`) | `XL` | XL1200 Unified (Realforce + G14) | `emu/src/ui/keymap.c` |
| `1` | `nxp-default` (`nxp`) | `NXP` | NXP1000 / Genera X11 Default | `x11/screen/keyboards.lisp` (`:default`) |
| `2` | `ncd-n101` (`ncd`, `ncd-n-101`) | `NCD` | NCD N-101 X Terminal | `x11/screen/keyboards.lisp` (`:ncd-n-101`) |
| `3` | `nds` | `NDS` | Northwest Digital Systems | `x11/screen/keyboards.lisp` (`:nds`) |
| `4` | `sun-type-4` (`sun4`, `sun-type4`) | `SUN4` | Sun Type 4 | `x11/screen/keyboards.lisp` (`:sun-type-4`) |
| `5` | `sgi-iris` (`sgi`) | `SGI` | SGI Iris | `x11/screen/keyboards.lisp` (`:sgi-iris`) |
| `6` | `pc-101` (`pc`) | `PC` | IBM PC 101 / MS-Windows | `embedding/keyboards/pc-keyboards.lisp` |
| `7` | `mac-ext` (`mac`) | `MAC` | Apple Extended Keyboard II | `embedding/keyboards/mac-kcap.lisp` |
| `8` | `nxp-ascii` (`asc`, `ascii`) | `ASC` | NXP1000 Serial ASCII (`Ctrl-_`) | `NXP1000_User_s_Guide.pdf` (pp. 11–12) |

### Profile Highlights

- **`nxp-default`**: `LAlt`/`RAlt` = `Left-Symbol`/`Right-Symbol`, `LGUI`/`RGUI` = `Left-Meta`/`Right-Meta`, `Menu` = `Right-Symbol`, `KP .` = `Rubout`, `KP 1/3/5/9` = `End`/`Scroll`/`Right-Symbol`/`Page`.
- **`ncd-n101`**: `LAlt`/`RAlt` = `Left-Meta`/`Right-Meta`, `Menu` = `Right-Symbol`.
- **`nds`**: `LAlt` = `Left-Meta`, `RAlt` = `Right-Super`, `Insert` = `Line` (`0057`).
- **`sun-type-4`**: `LAlt` = `Left-Symbol`, `RAlt` (`AltGr`) = `Right-Hyper`, `Menu`/`Compose` = `Right-Super`, `LGUI`/`RGUI` = `Left-Meta`/`Right-Meta`, `Stop`/`Cancel` = `Abort`, `Help` = `Help`.
- **`sgi-iris`**: `LAlt`/`RAlt` = `Left-Meta`/`Right-Meta`, `Pause` = `Suspend`, `ScrollLock` = `Mode-Lock`.
- **`pc-101`**: `F1`=`Abort`, `F2`=`Resume`, `F3`=`Function`, `F4`=`Network`, `F5`=`Select`, `F6`=`Backspace` (`0077`), `F7`=`Help`, `F8`=`Left-Symbol`, `F9`=`Left-Hyper`, `F10`=`Left-Super`, `F11`=`Clear-Input`, `F12`=`Refresh`; `LAlt`/`RAlt`=`Left-Meta`/`Right-Meta`, `Home`=`Complete`, `End`=`End`, `PgUp`=`Page`, `PgDn`=`Line`, `Pause`=`Suspend`, `ScrollLock`=`Mode-Lock`, `KP+`=`Scroll`, `KP-`=`Refresh`, and shifted `KP 1/3/5/7/9` = `End`/`Line`/`Clear-Input`/`Complete`/`Page`.
- **`mac-ext`**: `Esc`=`Select`, `LAlt`/`RAlt` (Option)=`Left-Meta`/`Right-Meta`, `LGUI`/`RGUI` (Cmd)=`Left-Super`/`Right-Super`, `F1`–`F5` unmapped, `F6`=`Square`, `F7`=`Circle`, `F8`=`Triangle`, `F9`=`Function`, `F10`=`Escape`, `F11`=`Network`, `F12`=`Refresh`, `F13`/`PrtSc`=`Local`, `F15`/`ScrollLock`=`Mode-Lock`, `Insert`/`Help`=`Help`, `Home`=`Complete`, `End`=`End`, `PgUp`=`Page`, `PgDn`=`Line`, `Delete`=`Backspace`, `←`=`Left-Hyper`, `↑`=`Left-Symbol`, `KP*`=`Abort`, `KP/`=`Resume`, `KP Enter`=`Scroll`, `KP-`/`KP=`=`Suspend`, `NumLock`/`Clear`=`Clear-Input`.

### NXP1000 / Genera X11 `F1`–`F12` Dual-Legend Table (`nxp-default`, `ncd-n101`, `nds`, `sun-type-4`, `sgi-iris`)

When `Shift` is held on a dual-legend key, the keymap suppresses held `Shift` (`KEY_UP`), emits the shifted SLB key (`KEY_DOWN`), and restores `Shift` on release:

| Host Key | Unshifted SLB (`Octal`) | `Shift + Key` SLB (`Octal`) |
|---|---|---|
| **`F1`** | `Select` (`0010`) | `Square` (`0122`) |
| **`F2`** | `Network` (`0050`) | `Circle` (`0123`) |
| **`F3`** | `Function` (`0060`) | `Triangle` (`0124`) |
| **`F4`** | `Suspend` (`0126`) | `Mode-Lock` (`0007`) |
| **`F5`** | `Resume` (`0127`) | `Resume` (`0127`) |
| **`F6`** | `Abort` (`0027`) | `Abort` (`0027`) |
| **`F7`** | `Left-Super` (`0012`) | `Left-Super` (`0012`) |
| **`F8`** | `Left-Hyper` (`0002`) | `Left-Hyper` (`0002`) |
| **`F9`** | `Scroll` (`0006`) | `Page` (`0067`) |
| **`F10`** | `Clear-Input` (`0125`) | `Refresh` (`0121`) |
| **`F11`** | `Complete` (`0047`) | `End` (`0017`) |
| **`F12`** | `Help` (`0037`) | `Help` (`0037`) |

### NXP1000 `Ctrl-_` Serial ASCII Table (`nxp-ascii`, `NXP1000_User_s_Guide.pdf` pp. 11–12)

Pressing **`Ctrl+-`** (`Ctrl+_`) arms the prefix (suppressing `-`) so the next key emits the corresponding Symbolics key or one-shot `Symbol` modifier:

| Prefix + Key | Symbolics Key (`Octal`) | Prefix + Key | Symbolics Key (`Octal`) |
|---|---|---|---|
| **`Ctrl-_ A`** | `Abort` (`0027`) | **`Ctrl-_ R`** | `Resume` (`0127`) |
| **`Ctrl-_ B`** | `Backspace` (`0077`) | **`Ctrl-_ S`** | `Suspend` (`0126`) |
| **`Ctrl-_ C`** | `Complete` (`0047`) | **`Ctrl-_ X`** | `Escape` (`0120`) |
| **`Ctrl-_ E`** | `End` (`0017`) | **`Ctrl-_ @`** (`Shift+2`) | `Select` (`0010`) |
| **`Ctrl-_ F`** | `Refresh` (`0121`) | **`Ctrl-_ #`** (`Shift+3`) | `Function` (`0060`) |
| **`Ctrl-_ H`** | `Help` (`0037`) | **`Ctrl-_ Space`** | `Scroll` (`0006`) |
| **`Ctrl-_ I`** | `Clear-Input` (`0125`) | **`Ctrl-_ 1`** | `Square` (`0122`) |
| **`Ctrl-_ L`** | `Line` (`0057`) | **`Ctrl-_ 2`** | `Circle` (`0123`) |
| **`Ctrl-_ N`** | `Network` (`0050`) | **`Ctrl-_ 3`** | `Triangle` (`0124`) |
| **`Ctrl-_ P`** | `Page` (`0067`) | **`Ctrl-_ 0`** | `Null` *(no-op)* |
| **`Ctrl-_ _`** (`Shift+-`) | One-shot **`Symbol`** toggle | **`Ctrl-_ ?`** | Help table *(no-op)* |

**Un-prefixed One-Shot Modifiers (`nxp-ascii`)** *(wrap the next emitted SLB key with modifier `KEY_DOWN`/`KEY_UP`)*:

| Sequence | One-Shot Modifier Bit |
|---|---|
| **`Ctrl+Shift+2`** (`C-@`) | Toggle **Shift** (`0x01`) |
| **`Ctrl+6`** (`C-^`) | Toggle **Control** (`0x02`) |
| **`Ctrl+[`** (`C-[`) | Toggle **Meta** (`0x04`) |
| **`Ctrl+]`** (`C-]`) | Toggle **Super** (`0x08`) |
| **`Ctrl+\`** (`C-\`) | Toggle **Hyper** (`0x10`) |
