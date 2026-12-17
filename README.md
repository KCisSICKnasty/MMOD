<p align="center"><img src="docs/images/mmod-logo.png" alt="MMOD" width="320"></p>

# MMOD

**Find and change values in your games, understand their code, and make trainers, for single-player
and offline Windows games.**

MMOD is a memory scanner and game-modding tool. Find your health, money or ammo and change or
freeze it; follow it through pointer chains that keep working after the game restarts; browse
Unreal, Unity and Godot games by name instead of scanning; read the game's code as C; and turn what
you found into a standalone trainer with hotkeys. It works with 64-bit and 32-bit games.

https://github.com/user-attachments/assets/20d11a11-7271-4299-b721-b3b49a516878

<p align="center"><b>Made with maiTerm: <a href="https://maiterm.dev">maiterm.dev</a></b></p>

## Download

Get the latest zip from **[Releases](../../releases)**, unzip it anywhere and run `MMOD.exe`.
Windows 10 or 11 (64-bit); nothing to install. Each release lists the zip's SHA-256 checksum, so you
can check your download (`certutil -hashfile MMOD-<version>-win64.zip SHA256`).

## Quick start (5 minutes)

MMOD comes with a practice program, a tiny "game" with values to find, so you can learn with
nothing to lose. **Help > Getting started** (shown when MMOD first starts) walks through this too.

1. **Help > Open the practice program.** It shows its health (100), stamina, gold and more.
2. In MMOD, double-click **MMOD-TestTarget.exe** in the **Processes** tab to attach to it.
3. In **Scanner**, type `100` and press **First Scan**.
4. In the practice program, press `d` (health drops by 7). In MMOD, type `93`, press **Next Scan**.
   Repeat until one result is left.
5. Double-click it: it's in the **Address List**. Double-click its value to change it, or tick
   **Freeze** to keep it there (press `d` again: health stays put).
6. **File > Save Project** keeps your list for next time; **File > Export Trainer** turns it into a
   small program of its own.

Then try a real single-player game the same way. Not sure of the exact number (a health bar)?
Scan for an *unknown initial value*, then *decreased* or *increased* as it changes.

<p align="center"><img src="docs/images/scanner.png" alt="MMOD's scanner and address list" width="800"></p>

## What MMOD can do

- **Scan and change memory:** exact, unknown, increased/decreased scans for numbers, text and byte
  patterns; an address list to edit and freeze values; projects to keep them.
  Opens Cheat Engine tables (.CT) too.
- **Pointer chains that last:** the pointer scanner finds chains that lead to a value after the game
  restarts, with backup chains, and code patterns so they keep working after a game update.
- **Game engines by name:** Unreal Engine 4.25+ and 5 (the player, the world, Blueprints), Unity
  (Mono and IL2CPP: C# classes, objects, C# source, running the game's own functions) and Godot 4
  (the scene tree and script variables).
- **Understand the code:** a memory viewer and disassembler, "what writes / accesses this
  address", a debugger to step through the code, a data dissector and Ghidra's decompiler (also
  for programs opened from disk).
- **Change the code:** Auto Assembler scripts and code injection (Cheat Engine-style), and Lua
  scripts with hotkeys and timers.
- **Game speed:** make a game run faster or slower.
- **Load mod DLLs:** inject a DLL made for the game, with a warning that shows who signed it, whether
  it was downloaded, and its SHA-256 to look up first.
- **Dump game files:** a Unity game's C# code as C# projects or a Godot game's GDScript, textures
  as PNG, models as OBJ and sounds as OGG/WAV/MP3; an RPG Maker MV/MZ game's data, scripts, images
  and sounds (decrypted); a Ren'Py game's scripts and files (from its archives too); a GameMaker game's strings, textures and sounds; an Unreal game's .pak and .utoc files listed (reads the files on disk; the game isn't touched).
  Then put the files you edited back into the game (Godot 4, RPG Maker and Ren'Py games, Unity text and textures), with a
  backup and undo.
- **Trainers:** export what you made as a standalone trainer with hotkeys, settings and game
  functions, for people who don't have MMOD.
- **AI assistant and agents:** ask Claude to find a value or write a script (every change is shown
  to you first), or drive MMOD from the command line and MCP (`mmod-cli`).

All of it is described in detail [below](#features-in-detail).

## Use it from AI agents (MCP)

`mmod-cli.exe` (in the zip, next to `MMOD.exe`) is an MCP server, so Claude Code, Claude Desktop
and other MCP agents can attach to a game, find values by name or by scanning, read the game's code
and change values. Everything they do shows up in MMOD's window as they do it (**Agent Activity**),
`mmod-cli undo` reverts a change, and Tools > Let agents control MMOD turns them off.

```
claude mcp add mmod -- "C:\path\to\MMOD\mmod-cli.exe" mcp
```

Claude Desktop (`claude_desktop_config.json`):

```json
{ "mcpServers": { "mmod": { "command": "C:\\path\\to\\MMOD\\mmod-cli.exe", "args": ["mcp"] } } }
```

Then ask, for example: *"Attach to the practice program and find its health."* All tools are listed
in [docs/CLI.md](docs/CLI.md).

<p align="center"><img src="docs/images/unreal-browser.png" alt="Browsing an Unreal Engine game's player by name" width="800"></p>

## Safety and fair play

- **Single-player and offline games only.** Don't use MMOD in online or multiplayer games: it
  spoils the game for others and can get your account banned. MMOD refuses to load its helper into
  games that run anti-cheat, and its trainers switch themselves off if anti-cheat starts.
- **Back up your saves.** Changing a game's memory can crash the game or break a save.
- **You stay in control.** MMOD only changes a game when you do it, or when an agent asks and you
  approve (and what agents change can be undone).
- **Nothing is sent anywhere,** except your questions to Claude when you use the Assistant with
  your own API key (stored in Windows' Credential Manager), and, only when you ask for it, a
  question to GitHub about which MMOD version is the latest (Help > Check for updates; checking at
  start is off unless you turn it on). That question carries nothing about you or your PC.
- **Updating:** when a new version is out, **Download and install** in that message downloads it
  from MMOD's own GitHub release, checks it against the release's SHA-256 list (that shows the
  download isn't damaged; it doesn't prove who made it, since MMOD isn't code-signed yet), and
  after you confirm, closes MMOD, puts the new files in its folder and starts it again. If a file
  can't be replaced, everything is put back as it was. Your projects and settings aren't in
  MMOD's folder, so they aren't touched. A copy built from source isn't updated this way.

## Antivirus warnings

Some antivirus programs flag MMOD, and the trainers it exports, as a "hack tool" or "potentially
unwanted". That's because of what tools like this do: they read and change other programs' memory,
attach as a debugger and load a helper DLL into games. MMOD's source code is all here, releases are
built from it on GitHub, and each release lists its checksums. If you'd rather not trust a download,
you can build MMOD yourself.

Exported trainers are separate programs (each one is different, with your cheats inside), so an
antivirus may warn about them even when it doesn't about MMOD.

## Getting help

- **Bugs and ideas:** open an [issue](../../issues/new/choose). If MMOD crashed, it saved a report in
  `%LOCALAPPDATA%\MMOD\Crashes`: attach it.
- **Security problems:** please report them privately (see [SECURITY.md](SECURITY.md)).
- **Lua and the command line:** [docs/LUA.md](docs/LUA.md) and [docs/CLI.md](docs/CLI.md).

## Building from source

Visual Studio 2022 (Desktop development with C++), Qt 6.8 for MSVC 2022 x64 and then
`scripts\build.cmd release`. See [CONTRIBUTING.md](CONTRIBUTING.md) for the details, the layout of
the source and how to contribute.

## Features in detail

- **Free camera (Unreal tab):** photo mode. MMOD puts a camera where you stand and the game is shown
  through it; fly it with **WASD**, **Space** and **Ctrl** (**Shift**: faster) while the game is in
  front, and look around with the mouse as usual. Your character holds still meanwhile (its
  movement is set to none). Untick it (or detach) and your own view and movement come back.
  The photo row under it changes the free camera's lens: **View** (narrow to wide), **Focus** (depth
  of field: how far away it focuses; all the way left is off) and **Blur** (how much what's out of
  focus blurs). **Sun height** and **Sun direction** turn the level's sun (a directional light that
  can move), with or without the free camera, and **Sun back** puts it where the game had it. Games
  with their own day and night cycle turn their sun back each frame (MMOD says so when it sees the
  sun move back), and games set to low effects may draw no depth of field.
- **Spawn… (Unity tab, Scene page):** puts a copy of something the game has loaded where the
  camera looks, on the floor (Unity's own `Object.Instantiate`). **Find** lists the prefabs the game
  has loaded but aren't in the scene (the templates it makes items, enemies and props from); pick
  one, set how far away it may go, and **Place**. Tick **Also prefabs the game hasn't loaded
  yet** to list every prefab in the game's Resources folders (read from its files); placing one
  loads it first (`Resources.Load`), as the game would. Games that keep their things in
  Addressables or asset bundles only show what's loaded. A copy the game switches off at once
  (online objects only the game's own code can make) is pointed out. To copy something that's in the scene,
  right-click it in the list > **Spawn a copy where you look**. **Remove** and **Remove all** take
  the copies out again. With the free camera on, copies go where it looks. Some copies need the
  game's own setup and do nothing. Agents: `unity_prefabs`, `unity_spawn` (approved first; undo
  takes it out).
- **Free camera (Unity tab, Scene page):** the same for Unity games. MMOD puts a camera of its own
  where the game's camera is, set up the same way, and the game is shown through it; fly it with
  **WASD**, **Space** and **Ctrl** (**Shift**: faster) and turn it with the mouse while the game is
  in front. The game's own camera and player stay where they are. Tick **Pause the game** first to
  stop the game's time meanwhile. Untick it (or disconnect) and the game's view and time come back.
  Under it, **View** changes the free camera's field of view, **Focus** and **Blur** give it depth
  of field (games drawn with URP, Unity's Universal Render Pipeline), and **Sun height**, **Sun
  direction** and **Sun back** turn the scene's sun (its main directional light) and put it back.
  In URP games the free camera takes the game camera's own effects settings, so it looks like the
  game's view.
- **Find a value… (Scanner tab):** a step-by-step guide for one value. Name it (Health, Ammo, Money)
  and type the number the game shows; it scans, asks you to change it in the game and type the new
  number, and repeats until a few places are left, then adds them to the address list. For a bar
  or a hidden number, untick **I can see it as a number** and answer whether it went up or down
  instead. In Unreal games it first lists the player's fields with that name, which you can add
  straight away.
- **Spawn… (Unreal tab):** puts a new object where the player is looking: find a class the game
  has loaded (an item, a light, a vehicle, a creature; native or Blueprint), set how far away it may
  go, and **Place**. It goes on the floor at the spot you look at (just in front of anything in the
  way); look at the floor a few metres ahead to see it land. Tick **Also classes the game hasn't loaded yet** to list every Blueprint class in the
  game's own list of assets; placing one of those loads it first, as the game would. **Remove**
  and **Remove all** take what you placed out again. Some classes need the game's own setup and
  do nothing, or fall through the floor. Agents: `unreal_spawn_classes`,
  `unreal_spawn` (approved first; undo takes it out).
- **Save .usmap (Unreal tab):** saves the game's mappings file: every class, struct and enum
  with its fields' names and types, read from the running game in a second or two. Asset tools such
  as FModel need one to open the files of games that save their assets without field names (most
  Unreal 5 games). Agents: `unreal_save_usmap`.
- **What changed? (Unreal tab):** **Take snapshot** reads every number and bool of the player and of
  what its fields hold, two steps on (inventory, components, controller, stats); do something in
  the game (fire a shot, pick something up) and **Compare** lists the ones that changed by name,
  e.g. `player.PlayerInventory.Ammo 30 → 29`. Double-click one to add it to the address list.
  Agents get `unreal_changes` (snapshot, then compare).
- **Diagnose this game (Help menu):** a report on what MMOD can do in the attached game and, for
  what it can't, why: the engine, anti-cheat, the graphics it draws with, whether the player and
  its movement were found (fly, character speed) and whether MMOD can call the engine (console,
  teleport, the map's ground and game view). **Copy** puts it on the clipboard for a bug report.
  Agents get the same report from `diagnose`.
- **Cheat library (Scripts tab > Cheat library…):** ready-made Lua cheats. MMOD's own work in any
  Unreal game, using only what every Unreal character has: Fly and Fly through walls (Space/Ctrl up
  and down), Slow motion, Double speed, Fast character, Super jump, Gravity (your character's), Many
  jumps, No damage (the engine's own "can be damaged" switch), Save
  spot and go back (F6/F7), Show FPS, and for screenshots and play: Hide HUD (the HUD and the
  widgets on screen, e.g. with the free camera), Wider view (20° more than the game's field of view), No frame-rate
  limit (the game's own cap and vertical sync off, not saved to its settings) and Big screenshot
  (F9: twice the screen's size). In any Unity game (Mono or IL2CPP), using Unity's own speed
  and gravity and the player as the map finds it: Slow motion, Double speed, Gravity (the whole
  world's, 3D and 2D games), Free mouse (the pointer shown and let out of the window), Field of view, Save spot and go back, Hide HUD (its on-screen canvases) and No frame-rate
  limit (vertical sync and the frame cap off). Each puts back what it changed when switched off.
  **Settings:** the numbers in them (how strong the gravity, how fast, how high, how wide) are
  boxes under the script in the Scripts tab; changing one while the cheat runs starts it again with
  the new number, and trainers get the number it had. Your own cheats get a box from a line like
  `local times = 0.33  -- setting: Gravity (times the game's)`. Your own
  are the `.lua` files in your Cheats folder (`%APPDATA%\MMOD\Cheats`, **Open my Cheats folder**),
  named and given a hotkey by `-- name:` and `-- hotkey:` lines. **Add to Scripts** puts one in the
  Scripts tab; agents list them with `cheat_library` and put them in trainers with
  `export_trainer library=[...]`.
- **Standalone trainers (File > Export Trainer):** turns the address list and the Scripts tab into
  a small program of its own, for people who don't have MMOD. Tick what goes in: address list
  entries are kept at the value you enter, Auto Assembler scripts are enabled and disabled, Lua
  scripts run and stop (with their timers and hotkeys). **Combine…** makes several entries one
  cheat that switches them together (e.g. "Fly": no gravity and extra jumps; entries with the same
  name are combined), **When off: Put back** restores what a value was before the cheat went on,
  **Choices…** gives a cheat settings people pick from in the trainer's **Setting** dropdown (e.g.
  Speed: 1.5x, 2x, 5x), and **Player: Can change** lets them type their own value (**Change value…**).
  A **True/false** value (address list > Change type > True/false; C#, GDScript and Unreal bools
  are added as one; for Unreal's, which share a byte with other flags, only its own bit is changed) has a tick box in the address list, makes an on/off cheat in the trainer (Put back is
  ticked for it, so off gives the game its own value back), and with Can change people tick it in
  the trainer.
  **Game function…** adds a cheat that runs one of a Unity game's own C# functions
  each time it's switched on, such as one of the game's debug commands, with its arguments or
  several sets of them to pick from (Give gold: 100 / 1000 / ...); **Try it** runs it once in
  the game. **Add a ready-made cheat** adds Unreal cheats that need no address: a console command
  (with one to turn it off), Fly, Fly through walls, or Teleport to a spot saved in Teleport….
  the game. What you set up in the dialog is kept in the project for the next export. Each cheat
  gets a hotkey (F1, F2, ... to
  start with; any key names such as `Ctrl+Shift+H` or `Numpad1`). The trainer is a single EXE (a
  copy of `MMOD-Trainer.exe` with the cheats added, about 7 MB, no other files needed): it waits
  for the game, attaches by itself, refuses games that run anti-cheat (also anti-cheat that loads
  later: it then switches everything off and leaves), takes in DLLs the game loads later, and
  switches every cheat off when it's closed or the game exits. Hotkeys work while another window
  (the game) is in front, and beep on each press (high: on, low: off); when two share keys, the
  longer one wins (Ctrl+F1 doesn't also press F1). If a key is taken in someone's game, they can
  pick another in the trainer (**Change hotkey…**, or F2); it's kept in
  `%APPDATA%\MMOD\Trainers`, and **Default** goes back to the trainer's own. A hotkey can be
  controller buttons held together (`Pad Back+Pad A`; Xbox-style controllers through XInput): in
  the trainer, open **Change hotkey…** and press them; in Export Trainer or a Lua `createHotkey`,
  type their names (A, B, X, Y, LB, RB, LT, RT, Back, Start, LS, RS, Up, Down, Left, Right).
  Tick **In-game menu (Insert)** in the trainer and **Insert** opens a small menu over the game:
  the arrow keys pick a cheat and **Enter** switches it (the game doesn't get those keys while the
  menu shows; **Esc** or **Insert** closes it). It's a see-through window of the trainer's own on
  top of the game, nothing is drawn inside the game, so it shows over games in a window or in
  borderless full screen, not in exclusive full screen. The box is kept for next time.
  From the command line (or an agent), `mmod-cli export_trainer "My trainer.exe" "why"
  lua_files=cheats\godmode.lua` writes one too: each `.lua` file becomes a cheat (a `-- name:` line
  names it, a `-- hotkey: F5` line gives its hotkey), and `cheats=[{...}]` adds Lua, Auto Assembler
  or kept values (game paths become pointer chains). It's approved first and never overwrites a file.
  The trainer's **Licences** button shows the licences of what's built into it. Lua scripts in a trainer
  reach a Unity game's C# code too (`mono.read`/`write`/`call`, `mono:` paths); export warns when a
  script uses things only MMOD's window has (the address list, the speedhack, C# source). Entries need an address that survives a restart (a
  `Game.exe+offset` address or a pointer chain); plain addresses and C# (Mono) paths can't go in.
  A trainer only loads MMOD's helper (carried inside it) into the game for game functions, the
  first time one runs, and takes it out again when it leaves. A game update can stop a trainer from
  working, as with any trainer.

- **Decompile tab (Ghidra's decompiler):** any function of the game as C. Right-click code in the
  Memory tab for **Decompile this function** (or a C# method in the Unity tab, or type an address,
  `Game.exe+1A2B0` or `mono:Class:Method`): MMOD finds where the function starts (the C# runtime,
  the module's function table, or the padding before small functions) and names calls by C#
  method, export or import (`(*Sleep)(20)`). In Unity games (once connected), C# methods come out
  with their real signature and their class's fields: `void PlayerStats_TakeDamage(PlayerStats *this,
  float amount)` with `this->health = this->health - amount;` instead of raw offsets (IL2CPP
  methods also show the hidden `MethodInfo *method` parameter). **Callers** lists what calls the
  function shown (direct calls, and calls through import slots), **Strings…** lists a program's
  text and, for any string, the code that uses it; **Rename…** gives the function your own name
  and note, saved with the project and used everywhere it's called (names given in a file from
  disk apply in the running game too, and the other way round). **Open file…** studies an EXE or DLL from disk
  without running it, as Ghidra does: MMOD goes through the whole program (from its entry point,
  exports and function table, following the calls between functions and code addresses kept in
  data, so 32-bit programs work too) and lists every function with how many functions call it;
  double-clicking one decompiles it, headed by who calls it, what it calls and the strings it uses.
  **Calls** lists what the function shown calls, double-clicking a function's name in the code goes
  to it, and the back and forward buttons go through what you've looked at. For a file, **Find in
  code…** searches the decompiled C of every function and **Export all…** writes it all into a
  folder as .c files (with an index, who calls what and the strings each uses).
  **Types…** takes your structs, unions, enums and typedefs in C (a field with a comment giving its
  offset, `int health; // 0x9E8`, is put there), and **Signature…** gives the function shown its
  parameters in C, so `*(int *)(param_1 + 0x9e8)` reads `player->health`; both are saved with the
  project. Agents: `define_types`, `list_types`, `set_function_signature`.
  Agents get `decompile`; Lua `decompile(addr)`. For files from disk (no game needed) agents get
  `file_functions`, `file_decompile`, `file_references`, `file_strings`, `file_search_code`,
  `file_name_function` and `export_decompiled` (every function as a .c file, with an index, a call
  list and the strings each uses).
  The decompiler is Ghidra's C++ decompiler (Apache 2.0, from radareorg/ghidra-native), with the
  x86-64 language compiled at build time.

- **Godot 4 games (GDScript):** MMOD reads the scene tree (node names and classes) and the live
  values of every node's script variables from the game's memory. Write them as `godot:` paths,
  e.g. `godot:main/Player.health` (bool, int and float variables), in read_value/write_value,
  the address list (kept as a pointer chain from the scene tree), the Memory and Dissect tabs and
  Lua; agents get `godot_tree` and `godot_describe`. Checked on a Godot 4.1 game. The **Godot** tab
  browses the tree (expand a node for its children and variables, live), finds nodes by name,
  changes values (double-click) and adds them to the address list. C# Godot games and Godot 3
  aren't read.
- **Unity games (Mono and IL2CPP), the Unity tab:** MMOD reads a Unity game's C# code by asking
  the game's own C# runtime through its in-game helper: Mono, or for IL2CPP games the il2cpp_*
  functions in GameAssembly.dll (so it works across versions of both). **Connect**
  (it asks first; refused where anti-cheat runs) lists the game's classes (Assembly-CSharp, or
  any assembly), with each class's fields and methods. Static fields show live values and expand
  into the objects they lead to; **Find objects** lists a class's objects in memory. Double-click
  a value to change it. **Add to address list** keeps the field's Mono path
  (`mono:Game.GameManager.instance.player.health`), so the entry is found again after the game
  restarts. Paths follow object fields, enter structs, and take `[i]` for arrays and Lists; a
  path can also start at an object found in memory (`mono:object:1F2A3B4C5D0.health`). Mono
  paths work wherever MMOD takes an address. MMOD can also **run a C# method** of the game on
  its main thread, static or on an object (`mono.call`/`mono.callOn` in Lua, the `mono_call` tool,
  game function cheats in trainers): arguments are numbers, text, true/false, `1,2,3` for a Vector3,
  or a Unity object by name (an item prefab, say); the object can be a `mono:` path to a field
  holding it (`mono:Game.GameManager.instance.player`), found again each time. Auto Assembler scripts can write a method as
  `"mono:PlayerHealth:FixedUpdate"`, and the disassembly names C# methods. In Mono games, **C#
  source** (and "Show its C# source" on a method) shows the class's real C# code, decompiled from
  the game's assembly on disk by ILSpy's decompiler (`MMOD-CSharp.exe`, needs the .NET runtime 8 or
  newer; built when the .NET SDK is installed). Agents: `csharp_source`; Lua: `mono.source`.
  **Editing it:** press **Edit** under the C# source, change the code inside methods or properties
  (`base.` calls included), and **Apply to the game**: MMOD compiles the changed methods (Roslyn)
  into a small assembly the game loads, and the game runs them instead of its own until you press
  **Revoke**, detach, or the game closes. Nothing on disk changes. A mistake is shown with its line;
  names, types, parameters, new methods and constructors can't change, and generic methods can't be
  edited. Where the game had already built a short method into another (inlining), that place
  keeps the old code. **Values:** change a field's value where it's written (`public int gold = 250;`
  to `= 9999;`): a static field is set where it is, an object's field in every object of the class
  there is now (objects made later start with the game's value), and Revoke puts each one's own
  value back. Constants can't change (the game's code has their number written into each method
  that uses it: change it there). **IL2CPP games** have no C# left, so **C# outline** shows the
  class from the running game, static values filled in: change a field's value the same way, or make
  a method return a fixed value (`{ return 5; }`, `{ return true; }`) or, if it returns nothing, do
  nothing (`{ return; }`); MMOD writes that as the method's machine code (64-bit games). A method
  whose code IL2CPP shares with other methods (it merges identical ones) is refused, since changing
  it would change them too: before the first change MMOD goes through every method of every
  assembly it can list (seconds in a big game; generic methods' copies aren't among them). Values
  are checked before anything changes, Revoke says if something couldn't be put back, and a Mono
  `static readonly` field is refused (Mono builds its value into the code it compiles). **Save as
  mod** (Mono games with BepInEx 5 installed) makes the same changes a BepInEx plugin, which
  patches the changed methods with Harmony and sets changed static values as it loads, and adds it
  to Tools > Mods, switched on: it loads each time the game starts, and switching it off in Mods
  takes it out. Objects' values can't go into a mod (they don't exist yet when it loads). Lua: `mono.find`,
  `mono.read`/`mono.write`, `mono.instances`, `mono.method`; agents: `mono_connect` (needs
  approval), `mono_find_classes`, `mono_describe`, `mono_find_objects`, `mono_method`, and mono
  paths in `read_value`/`write_value`/`add_to_address_list`. In IL2CPP games paths are shown as
  `il2cpp:...` (either prefix works in either kind of game); the disassembly names C# methods
  from GameAssembly.dll's function tables (the game's own code is indexed in the background the
  first time it's needed). Tested on a Unity Mono game and a Unity IL2CPP game (solo, offline).
  **Obfuscated games:** names an obfuscator scrambled (letters from other scripts, invisible
  characters) are shown as stand-ins made from the kind of name and a fixed hash of the
  scrambled one: `Ns_PJCZG692.Class_SDM0EEAA`, `float_...` for a float field, `Method_...`,
  `argN`. They're the same in every session, work everywhere a name does (paths, Lua, agents,
  the decompiler, C# source), and the game's own name is in the tooltip; lookups take either.
  Detected by characters an ordinary name doesn't have, and in games whose own classes are
  mostly named like generated ASCII (`EOFGNPLMDJK`, `a`, `bC`), by that shape too. For a game
  whose real names are in another language, untick **Names in other alphabets are scrambled**
  in the Unity tab (saved with the project).
  The original names aren't in the game, so they can't be recovered, but once you've worked out
  what something is you can name it: **Rename…** on a class, field or method in the Unity tab
  (agents: `rename_csharp`; Lua: `mono.rename`). Names are saved with the project, show
  everywhere the stand-in did, and the stand-in keeps working in paths and scripts. **Suggest
  names…** guesses some from clues: what other classes call their fields of the class's type
  (`GameController.ghostAI` -> `GhostAI`), a static field of its own type (`Instance`), and
  fields whose type is unique in the class (`audioSource`); you pick which to keep (agents:
  `suggest_csharp_names`). **Find objects** shows which game object each component (a
  MonoBehaviour, a Camera, ...) is on, e.g. "on "Noise Cube"", read from Unity's own memory;
  where Unity keeps the name is worked out per game, from several kinds of component.

- **Speedhack (any game without anti-cheat):** the toolbar's Game speed box makes the game's
  clocks run faster or slower (0.01x to 20x). MMOD's in-game helper replaces the Windows
  functions games read time from (QueryPerformanceCounter, GetTickCount, GetTickCount64,
  timeGetTime); speed changes carry on smoothly from the current moment, so time never jumps or
  runs backwards. The wall clock (file and save times) is left alone on Windows 11; on older Windows
  versions it's built on the same counter and follows the game's speed too. In Unreal games the box
  offers both **World time** (Unreal's time dilation) and **Game clock** (the speedhack). Detaching
  puts the clocks back to normal and removes the helper, unless the clocks are ahead of real
  time (after running fast): then the helper stays in at normal speed until the game closes,
  because removing it would turn the game's clocks back. Agents: `set_game_speed` with
  `method=clock` (needs approval, undo); Lua: `setSpeed(x)` / `getSpeed()`.

- **In-game helper and anti-cheat check:** some features need a little MMOD code running inside
  the game (the speedhack, Unity games). `MMOD-Helper.dll` is loaded into the game, answers MMOD over a
  named pipe only your Windows user can open, and removes itself when asked. Before loading it,
  MMOD checks for anti-cheat (Easy Anti-Cheat, BattlEye, EA Anti-Cheat, XIGNCODE3, GameGuard and
  others) and refuses if one is running in the game; the Process panel shows what it found
  (files that are only installed are mentioned, not blocked). **Tools > Test the in-game
  helper** loads it, checks it answers and removes it; agents get `test_helper` (needs approval).
- **Inject a DLL (Tools > Inject a DLL):** loads a DLL of your choice (a mod or tool made for the
  game) into the attached game, the normal Windows way (LoadLibrary). A DLL is a program: inside
  the game it can do anything you can, and MMOD can't tell whether one is safe. So before loading,
  MMOD shows what it can find out about the file: whether it matches the game (32/64-bit), who
  signed it (most mods aren't signed, and a signature isn't a guarantee), whether Windows marked
  it as downloaded and from where, and its SHA-256 with a link to look it up on VirusTotal (only
  the SHA-256 is sent, never the file). Inject stays off until you tick that you trust where it
  came from. It refuses games with anti-cheat, and only you can start it: agents, Lua scripts,
  tables and trainers can't load DLLs, so nothing you download can do it on its own. A DLL the
  mod needs next to it isn't searched for there; put such DLLs next to the game's EXE.
- **Lua scripting (Scripts tab):** Lua 5.4 scripts with MMOD's functions: memory
  (`readInteger("Game.exe+1A2B0")`, `writeFloat`, the Cheat Engine names and `memory()` views
  with `:follow()`), Unreal fields by name (`unreal.object("player").PlayerInventory.CurrentHunger
  = 100`), scans, `aobScan`, `autoAssemble`, the address list, structs saved in the Dissect tab,
  timers and hotkeys. Tick a script to run it, untick it to call its `onDisable()` and stop its
  timers; errors show their line. A Lua console runs single lines, and five starter scripts
  (a game-speed hotkey, keeping a value topped up, ...) are under **New**. Scripts have no file or
  program access, and endless loops are stopped. Agents get `check_lua` and `run_lua` (needs
  approval; undo stops the script and puts back the memory it wrote). Reference:
  [docs/LUA.md](docs/LUA.md).

- **Scripts tab (Auto Assembler):** Cheat Engine-style scripts with `[ENABLE]`/`[DISABLE]`
  parts: `alloc` (memory within 2 GB of the game's code, so 5-byte jumps reach it), `dealloc`,
  `label`, `define`, `registersymbol`, `aobscan`/`aobscanmodule`, `assert`, `readmem`,
  `db`/`dw`/`dd`/`dq`, `nop N`, and x86-64 instructions (AsmJit + AsmTK). Numbers are hex unless
  written `#decimal`. Tick a script to enable it; problems are reported with their line and
  change nothing (memory already allocated is freed). Patches to the game's code are written
  while no game thread is halfway through the bytes being replaced. In the Memory tab,
  right-click an instruction for **Create a code injection script** (or an AOB version that
  finds its place by bytes and survives updates) and **Assemble here**. Scripts are saved with
  the project and load disabled. Agents get `assemble`, `injection_template`, `check_script`
  (dry run) and `run_script` (needs approval; undo runs the other part).

- **Dissect tab (data dissector):** lays a structure over memory with live values. Unreal
  objects and structs get the engine's layout (named, typed fields; object fields are followed,
  so `player.PlayerInventory` shows the inventory component); anything else gets a guessed
  layout (pointers, doubles, floats, integers) that you can retype, rename and save with the
  project. Snapshot A, do something in the game, Snapshot B: the fields that changed are
  highlighted, and "Only changed" filters to them. Double-click a value to change it or a pointer
  to follow it. Agents get `dissect` and `watch_changes` (e.g. watching an inventory object for a few seconds
  finds the hunger and thirst values ticking down).

- **Memory tab:** a live hex view (bytes that just changed light up) beside the game's code as
  instructions. The address box takes plain addresses, `Game.exe+offset`, pointer chains and
  Unreal paths like `player.PlayerInventory.CurrentHealth`. Double-click a byte to edit it;
  double-click a jump or call to follow it. Right-click an instruction to **disable** it
  (replace it with NOPs, so the game stops, say, draining hunger) and later restore it.
- **Debug symbols (.pdb):** some games ship .pdb files next to their EXE or DLLs (many Unreal
  games do). MMOD reads them with Windows' DbgHelp, so the Memory tab marks where a named function
  starts (`APlayerCharacter::TakeDamage:`), shows the name of every call's target, and says which
  function an address is in when you hover it; the decompiler uses the names too. Only the files
  on your PC are read (`<name>.pdb` in the same folder as the module); MMOD never downloads
  symbols.
- **Debugger (step through code):** in the Memory tab, right-click an instruction > **Pause the
  game here**. When a game thread reaches it the game pauses, and the Debugger window shows the
  code around it and the registers (the ones that changed in bold). **Step into** (F7) runs one
  instruction, **Step over** (F8) lets a call run to its end, **Run** (F9) carries on to the
  breakpoint again; right-click a line to move the breakpoint there. It uses CPU hardware
  breakpoints, so the game's code isn't changed, and closing the window always lets the game carry
  on. One debugger per game at a time, so it closes a "what writes" watch (and the other way round).
- **What writes / accesses this address:** right-click an entry in the address list, a scan
  result, an Unreal field or a byte in the hex view. A window lists every instruction that
  touches it, with hit counts, where it was called from (and a probable call stack) and the CPU
  registers, live. It uses a CPU hardware breakpoint through the Windows debugging API. The game
  keeps running, and stopping detaches cleanly. A watch on something touched more than 10,000
  times a second stops by itself, so the game doesn't bog down.
  Code shared by the whole game (Windows and C runtime DLLs such as memcpy) can't be disabled.
  In Unreal games each instruction also shows the **Blueprint function** that was running when
  it fired (found from the script interpreter's FFrame on the thread's stack), so a value that
  Blueprint script changes through engine code is traced to e.g. `BP_PlayerInventory_C.UpdateHunger`.
- **Fly and through walls (Unreal):** the Unreal tab's **Fly** box puts the player in the engine's
  Flying movement (it flies where it looks); **Through walls** switches its collision off (and flies
  too: walking without collision would drop through the floor). While flying, hold **Space** to go
  up and **Ctrl** to go down (MMOD reads the keys only while the game is in front), for games whose
  flying only follows the camera sideways. Untick to walk again. It works through the engine's own functions, so it also works in games that left the
  `fly` and `ghost` console commands out. Agents get `unreal_fly` (approved first; undo puts it back).
- **Teleport:** **Teleport…** in the Unreal tab (the player), or right-click an object in the Unity
  tab's Scene page. It shows where it is now, keeps saved spots per game (**Save this spot**,
  **Go there**; a spot remembers its level and isn't used in another), and moves it by an amount. Unreal players move with the engine's
  `K2_SetActorLocation` as a teleport. Agents get `unreal_teleport` (approved first; undo moves the
  player back) and `unity_scene_set` for Unity objects.
- **Overhead map (Unreal):** **Map…** in the Unreal tab shows the loaded world from above: every
  actor as a dot (coloured by class; hover for its name), you as a red marker that follows you, a
  grid and a scale bar. Scroll to zoom, drag to move, type in the box to highlight things by name or
  class (Chest, Door, Item). **Double-click** a spot to go there: MMOD asks the engine where the
  ground is there (its own line trace, `LineTraceSingle`) and puts you on it; **Shift+double-click**
  keeps your height. Indoors or underground you land on the floor at your level, not on the roof.
  Beside it, **Nearby** lists the world's objects nearest to you first (the Highlight box narrows
  them); double-click one to go next to it. Your saved Teleport spots show as pins (double-click one
  to go there exactly), and a red line shows where you've been since the map opened.
  **Game view** shows the game itself from above: MMOD puts a camera in the world over you, looking
  straight down, and the game draws its picture off screen (a scene capture) and saves it for MMOD;
  your own view in the game doesn't change. In games drawing with Direct3D 11 or 12 the pictures are
  live (about 30 a second, each marked with the camera drawing it shows): MMOD's helper copies them off the graphics card as the game finishes
  each frame, without the game waiting (it knows the camera's picture by its unusual size). In
  other games each picture is saved by the game instead: up to three a second while things move,
  otherwise one a second, each holding the game up for a few hundredths of a second. With
  **Follow** the camera stays above you as you move, and the picture shown slides along at once. MMOD sets the picture's exposure from its brightness. Untick **Effects** for the raw
  map: only the surfaces' own colours, without lighting, shadows, fog, particles or post effects.
  Double-click a spot in the picture to go onto whatever is there; drag to move the camera (that
  stops following; **Me** starts it again), and the wheel or **+**/**−** raise and lower it (the
  picture moves at once, the camera follows when you let go). Turning it off (or closing the map)
  removes the camera. **+** and **−** zoom the flat
  map too. The actors are read from memory; only the trace and the move run in the game, and a
  double-click takes a few milliseconds.
- **Map for Unity games:** in the Unity tab's Scene page, **Open map** finds the player itself (the
  object tagged Player, or the one the main camera is in or right above) and shows the scene's
  objects from above (Unity's X across, Z up the map; distances in metres), with the Nearby list and
  your trail; or right-click any object > **Map, with this as the player…**. Double-click to move it
  there, onto the ground (the game's own physics: a ray straight down), or Shift+double-click at its
  height. **Game view** (Direct3D 11 games) shows the game's own picture from above: MMOD puts a
  camera of its own over the player that draws only when the map wants a picture (no cost to the
  game otherwise), copies it off the graphics card, and brightens night scenes; zoom, drag and
  Follow work as in Unreal games, and double-clicking the picture goes to what's there. Untick
  **Effects** for the plain map (no fog, shadows or night, lit evenly; only in the map). Turning it
  off takes the camera out again.
- **Call Unreal functions:** in the Unreal tab, right-click an object (or a field holding one) >
  **Call a function…** lists its functions, Blueprint and C++ (`IncreaseHealth(Int Amount)`,
  `AddItem(...)`), with a box for each parameter, and shows what the call gave back. Numbers,
  true/false, enum values by name, text, `x,y,z` for Vectors and `object:N` for objects can be
  passed. The call runs through the engine's `ProcessEvent` on the game thread, like the console
  below, and can't be undone. Agents get `unreal_functions` (read-only) and `unreal_call` (approved
  first).
- **Unreal console (Unreal tab):** type a console command (`stat fps`, `slomo 0.5`, `fov 100`) and
  **Run**: it runs in the game as if typed into its own console, through the engine's
  `ExecuteConsoleCommand` on the game thread. Shipping games leave many commands out (those do
  nothing), and commands that go online (`open <address>`, `travel`, `connect`) or run a file of
  commands (`exec`) are refused, in every part of a line chained with `|`.
  **In-game console…** says whether the game has its console and which keys open it; if the game
  left it out, MMOD can make it the way the engine does (`GameplayStatics.SpawnObject`, given to the
  viewport). MMOD first finds the engine's `ProcessEvent` read-only (it must find exactly one) and
  checks each function against the engine's own description before calling it; a crash inside the
  game is caught and stops further calls. 64-bit games. Save before making a console, as with any
  change inside a game. Agents get `unreal_console` and `unreal_unlock_console` (approved first).
- **Game speed (Unreal games):** the toolbar's Game speed box sets the world's time dilation,
  like Unreal's `slomo` command: 2x runs everything twice as fast, 0.5x at half speed. It resets
  when a new map loads. Agents get `set_game_speed`. **Your character** in the same box speeds up
  only the player character (its own time dilation): it moves and animates faster while enemies,
  the world and timers stay normal (agents: `method=character`; Lua: `unreal.setCharacterSpeed`;
  the "Faster character" Lua starter keeps it on, also in an exported trainer).
  Agents get the same through `read_memory`, `disassemble`, `watch_access` and
  `disable_instruction`.

- **Assistant tab:** chat with Claude, which uses MMOD's tools on the attached game: Unreal
  search and browsing by name, reading values, memory scans, adding to the address list.
  Every change to the game (write or freeze) waits for your approval, a switch turns AI changes
  off, and Undo reverts them. Needs your own Claude API key (Assistant > Settings; stored in
  Windows Credential Manager). The tab shows a running token and cost estimate.
- **Command line and MCP server for local agents:** `mmod-cli` exposes the same tools to
  terminals and AI agents (`mmod-cli attach MyGame`, `mmod-cli describe player filter=health`,
  or `mmod-cli mcp` as an MCP server). Agent commands run inside MMOD's window (opening it if
  needed), so you can watch them: the **Agent Activity** panel lists every command and result,
  with changes to the game highlighted, and the Scanner, Unreal, Godot and Memory tabs follow along (an
  agent's scan lands in the Scanner tab, where you can continue it; Tools > Follow agents in the
  tabs turns the tab switching off). See [docs/CLI.md](docs/CLI.md), which is generated from
  the tool definitions and checked by a test, so it stays current.

- **Unreal browser:** attaches to Unreal Engine 5 and Unreal Engine 4 games (verified on UE 5.7,
  5.4 and another UE 5 game, a UE 4.27 and a 2016 UE 4 game; the version the game was built with
  is shown, and when a game can't be read, why) and lists
  objects, classes and fields by name with live values. Start from the Player, the World, or
  a search; fields added to the address list keep the pointer chain from GWorld. Double-click a
  value to change it. Arrays, maps and sets expand into their entries; map keys that are enums
  show their names (`MovementSpeeds` → `[Standard Sprinting] = 600`), and paths can use them:
  `player.PlayerInventory.MovementSpeeds[Standard Sprinting]`. Strings (FString, FName, FText)
  show as text, and FString fields can be added to the address list.
- **Pointers:** address list entries can be pointer chains (`Game.exe+0x7F3E2A0 → 1D8 → 38`).
  Tools > Pointer Scanner finds chains to any address, saves them to a `.mmodptr` file, and
  rescans them after a restart. Adding several chains at once can make **one entry with backup
  chains**: the address most of its chains agree on is used (also in exported trainers), so the
  entry keeps working when one chain breaks. **Find it by code too (survives game updates)** in an
  entry's menu also remembers the game code that uses the chain's start: after an update moves it,
  MMOD finds that code again and the chain keeps working (also in exported trainers; agents:
  `add_to_address_list` with `survive_updates`). Works in 32-bit games too. Agents have
  `pointer_scan` and `pointer_rescan`.

- **Scanner:** exact, bigger/smaller, between and unknown-initial-value first scans, then
  increased/decreased (by), changed/unchanged next scans, for 1/2/4/8-byte integers, floats,
  doubles, **true/false** (a byte that's 0 or 1: is it on, or did it change), text, UTF-16 text and
  byte patterns with `??` wildcards. Uses every CPU core (about
  10 GB/s on the development PC).
- **All number types:** Value type > **All number types** looks for the number as a 2, 4 and 8-byte
  whole number, a float and a double at once, for when you don't know how the game keeps it. Each
  result shows its type (`(Float)`); next scans narrow every type together, and results go to the
  address list with their own type.
- **Group scans:** Scan type > **Group of values (near each other)** finds several values that sit
  together, like a player's health, ammo and speed: type `4:100 4:30 f:1.5` (each value with its
  type: `1:` `2:` `4:` `8:` whole numbers of that many bytes, `f:` float, `d:` double) and how many
  bytes apart they may be (64 by default). The results are where the first value is; next scans
  narrow them as usual. Agents get it as `scan_first` with `scan_type` `group`.
- **Address list:** keep scan results with a description, edit values, change types and freeze
  values. Addresses inside a game file are kept as `Module.exe+offset` (shown in green), so they
  still work after a restart.
- **Share entries as text:** select entries in the address list, right-click > **Copy to share**.
  The clipboard gets a readable list (`# Health: Game.exe+1A2B0 → 30 (Float)`) and one
  `mmod:v1:` line holding the entries (pointer chains, types, update signatures). Post it anywhere;
  others right-click their address list > **Paste entries** (text around it doesn't matter).
  Pasted entries never come in frozen, so pasting doesn't change the game.
- **Unity scene view:** the Unity tab's **Scene** page lists the loaded scenes' objects as a tree,
  like Unity's own hierarchy, with each object's position and scale. Open an object to see its
  children; untick **Active** to hide an object (with everything under it); double-click a position
  or scale to change it. It all runs through MMOD's helper on the game's main thread, using
  Unity's own functions. Select an object to list its **components** (Transform, the game's own
  scripts); double-click one to open it in the Classes page with its fields, to change them or add
  them to the address list. Agents get `unity_scene` (read-only, with an object's components) and
  `unity_scene_set` (approved first; undo puts the old value back).
- **Dump game files:** Tools > **Dump game files** copies what's in a game's files out into a folder
  you pick (by default `Documents\MMOD Dumps\<game>`), in forms you can open. Unity games:
  - **C# code** (Mono games): every class of the game's own assemblies (and its plugins; tick
    **Also Unity's and .NET's own assemblies** for those too) as a C# project per assembly, a
    `.csproj` and a `.cs` file per class in folders per namespace, decompiled by ILSpy. IL2CPP games
    have no C# left in their files (it was compiled to machine code). When MMOD is attached to the
    running game and connected in the Unity tab, the dump writes **outlines** of its classes
    instead: a `.cs` file per class with its fields (and their offsets in an object) and its
    methods' names and parameters, each with where its compiled code is (`GameAssembly.dll+0x…`),
    but no method bodies; decompile a method in the Decompile tab. Agents: `mono_outline_classes`
    (Mono games too).
  - **Textures** as PNG (any format Unity uses on PC, the right way up), **3D models** as OBJ
    (positions, UVs and normals of each mesh, its sub-meshes as groups; no materials or bones),
    **sounds** from Unity's FMOD banks as OGG (Vorbis), WAV (PCM and ADPCM) or MP3, **text
    assets** (data tables, JSON, dialogue; binary ones as `.bytes`), **fonts** (TTF/OTF) and
    **videos**. From the `.assets` files and asset bundles (Addressables too), in Mono and IL2CPP
    games alike; where the game keeps its assets' original paths (asset bundles, the Resources
    folder), they're used for the folders and names. Exact copies are written once; what couldn't
    be converted is counted and said.
  Godot 4 games (the `.pck` next to the game, or the pack inside its `.exe`): **GDScript** (compiled
  scripts turned back into text: names, values, lines and indentation are the game's, comments are
  gone; a C# game's code, from the `data_*` folder next to it, as C# projects), **textures** as PNG or WebP, **sounds** as OGG, WAV (QOA-compressed ones decoded) or MP3,
  **3D models** as OBJ (each mesh in the game's imported models and scenes, with UVs and normals;
  the same mesh in several scenes once), **text** files (scenes, resources, JSON, shaders), and
  with **Fonts, videos and other files** every file in the pack as it is; files are named by the
  game's own paths. Godot 3 games (3.1 to 3.6): their compiled GDScript as text and their
  textures as PNG or WebP too; their sounds and models aren't converted yet, and edited files can't
  be put back into them yet. Encrypted packs can't be read.
  Unreal games (4 and 5): a list of every file in each `.pak` and `.utoc` container, with its size
  and how it's kept (in `Unreal file lists`), and the `.pak` files stored as they are or
  zlib-compressed copied out under `Files` (config files, for one). Files compressed with Oodle
  (Epic's own, closed) and Unreal 5's IoStore containers are listed only, and a container whose
  list of files is encrypted is named. RPG Maker MV and MZ games: the database, maps and events
  (`data/*.json`) under Text, the engine's and plugins' JavaScript under Scripts, images as PNG and
  sounds as OGG/M4A (encrypted ones, `.rpgmvp`/`.png_` and the rest, decrypted with the game's key,
  or with the key worked out from an image when the game doesn't keep it) and the other files under
  Files. Ren'Py games: the files loose in `game/` and in its `.rpa` archives (RPA-2.0 and 3.0;
  their index is read as plain data only, never run), scripts as `.rpy` (scripts the game keeps
  only compiled, `.rpyc`, are copied as they are). GameMaker games (`data.win`): every string in it
  and lists of its sprites, sounds, objects, rooms, scripts and code (Text), its texture pages as PNG
  (PNG and GameMaker's QOI; bzip2-compressed ones are counted), its sounds by name (from
  `audiogroup` files too), and the game's loose files; the code isn't turned back into GML, and
  games built with YYC have none in their files. Only the files on disk are read: the game can be running or
  not and isn't touched, and nothing is written into its folder. Big games can come to many
  gigabytes: tick only what you want. It shows the free space, its progress, and can be stopped.
  Needs the .NET runtime (8 or newer).
  Agents: `dump_game` (into a new or empty folder). For your own modding and study only: what's
  dumped belongs to the game's makers.
- **Put edited files back into a game:** Tools > **Put edited files back into a game** takes a
  folder you dumped a game into (it keeps a list of what it wrote, `mmod-dump.json`) and puts the
  files you changed there back into the game. **See what changed** lists them first. Godot 4 games'
  `.pck` so far: files dumped as they are (text, data, everything under `Files`), textures (edit
  the PNG or WebP; the game gets it without mipmaps) and GDScript (your text goes in place of the
  compiled script). Unity games: text assets and textures (edit the PNG; the game gets it as an
  uncompressed texture) in the game's `.assets` files, not yet those in asset bundles. RPG Maker
  MV/MZ games: every file (images and sounds encrypted again where the game's are). Ren'Py games:
  each changed file goes in loose, in the game's `game` folder, which Ren'Py reads before its
  archives; a changed script's compiled `.rpyc` is taken out of its archive, and undo also takes out
  the `.rpyc` Ren'Py makes from your script. GameMaker games: their loose files (such as language
  files), not yet what's in `data.win`. Converted
  sounds and models can't go back yet. Close the game first. The game's
  own pack (or `.assets` file) is copied to `%LOCALAPPDATA%\MMOD\Game backups` before the first change, and each time
  the new pack is made from that copy, so an edit you undo in the dump folder is undone in the game
  too. **Undo** puts the game's own pack back exactly. If the game was updated since, its new files
  are kept, and a dump of another version isn't put back (dump it again). Not for games with
  anti-cheat, encrypted packs or packs inside the `.exe`. Agents: `put_back_game_files` and
  `restore_game_files` (both approved first).
- **Mods:** Tools > **Mods…** keeps a game's mods, each in its own folder, and switches each one on
  and off with a tick. Add a mod from its folder or its .zip (a zip with the mod inside a folder
  named like it is unwrapped), and set **Goes into…** if its files belong in a folder inside the
  game (`Mods`, `BepInEx\plugins`, `Content\Paks\~mods`). Switching a mod on copies its files into
  the game after backing up the game's own files it replaces; switching it off puts those back
  exactly and takes out the files and folders it added. Two mods that are on can't replace the same
  file (MMOD names the other one), a file the game changed after the mod went in (an update) is left
  as it is and said, and a change cut short (MMOD closed while copying) is undone the next time.
  MMOD keeps the mods and the backups in its own folder (`%LOCALAPPDATA%\MMOD\Mods`), never in the
  game's, and only copies mods' files; it never runs them. Close the game first. Games with
  anti-cheat are left alone. Agents: `mods_list`, `mods_add` and `mods_switch` (approved first).
- **Save backups:** Tools > **Save backups** watches the save folders you pick while MMOD is open,
  and a few seconds after a game saves into one, copies it to `%LOCALAPPDATA%\MMOD\SaveBackups`
  (the newest 20 copies are kept). **Put this copy back** restores one, after copying what's there
  now, so a bad edit or a broken save never costs progress.
- **Save file editor:** Tools > **Edit a save file** opens a game's save in a hex view. Find a
  value (any number type or text); save again in the game with a different value and press
  **Reload and narrow** to keep only the places that changed to it; or **Compare with** another
  save to list the places that differ, each read as the type picked with what the other save has
  there (`99999` here, `300` there). After comparing, **Find change** finds a value you saw change
  in the game: type what it was (**Was**, in the other save) and what it is now (**Value**), e.g.
  gold that went from 1250 to 1000. Select a result (or click a byte), type a new value and
  **Change**, then **Save**: the first time, the original is kept next to it as
  `<name>.mmod-backup`. Many games check or pack their saves, so a changed save may not load; the
  backup gets you back. Saves with structure open on the **Values** tab as named values: JSON (many
  Unity and Godot games), key = value settings files (Godot `.cfg` and `.tres`, INI files) and
  Godot's own binary save format (`store_var`, Godot 3 and 4), and Unreal's own saves (`.sav`
  files starting with `GVAS`, Unreal 4 and 5): the SaveGame's properties by name, with lists, maps
  and structs opened up (`Inventory[2].Count`, `Stats{Kills}`), found by what's in the file rather
  than its name. RPG Maker saves (MV's `.rpgsave`, MZ's `.rmmzsave`) are shown unpacked, as their
  JSON, and packed the same way again when saved. Double-click a value to change it; only that value's bytes change, so the rest of
  the file (order, spacing, comments) stays as it was. A whole number stays whole. **Compare with**
  also highlights the named values that differ from the other save. **Bytes** is the hex view.
- **Unity PlayerPrefs:** Tools > **Edit Unity PlayerPrefs** lists the Unity games on this PC that
  keep settings or progress in Windows' registry, and shows a game's values by name (whole
  numbers, numbers and text, written back the way Unity writes them). Close the game first, since
  Unity writes them again when it closes. **Save** keeps a backup of all the game's values first
  (in `MMOD/PlayerPrefs backups` in your local app data); **Put back from a backup** restores one.
- **Graph a value:** right-click a number in the address list > **Graph this value over time**.
  A window draws the last minute (read 10 times a second) with the lowest, highest and current
  value; Pause holds it. Useful for telling which of a few candidates really moves with the game.
- **Projects:** save the address list as a `.mmod` file per game (File menu, recent projects).
- **Cheat Engine tables:** File > Open also opens `.CT` files. Values and pointers go to the
  address list (groups become "Group / Name"), Auto Assembler scripts to the Scripts tab, switched
  off. Addresses that start at a symbol a script registers (`pPlayer+10`) work once that script is
  on. Nothing in the table runs when it opens and nothing is frozen. Cheat Engine's Lua (the
  table's script, `{$lua}` blocks, custom types) and hotkeys aren't brought over; a summary says
  what was left out. Save it to keep it as an MMOD project.
- **Themes:** View > Theme: Windows 11, Fusion Dark, Fusion Light, Midnight and Ember.

## Disclaimer

MMOD is an independent project. It isn't affiliated with or endorsed by any game developer or
publisher, Unity Technologies, Epic Games, the Godot project, the Ghidra project or the NSA; their
names are used only to say what MMOD works with or includes. Use MMOD on single-player and offline
games, follow each game's terms, and keep backups of your saves.

## License

MMOD is licensed under the [MIT License](LICENSE). Copyright (c) 2026 Wverit. It includes
third-party software under their own licences (Qt under the LGPL v3, Ghidra's decompiler under
Apache 2.0, zlib, Zydis, AsmJit/AsmTK, Lua and, for C# source, ILSpy's decompiler, Roslyn and
Mono.Cecil): see
[THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt).