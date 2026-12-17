# Changes

## 1.9.0 (2026-12-17)

- **Update MMOD from inside it.** Help > Check for updates now offers **Download and install**:
  the new version comes from MMOD's GitHub release, is checked against the release's SHA-256 list,
  and replaces MMOD's files after it closes (every old file goes back if one can't be replaced),
  then MMOD starts again. Nothing downloads without a click. (This first helps from the release
  after this one: older versions only point to the release page.)
- **Agent tools for Unity games, more reliable.** `mmod-cli <tool> --input '{...}'` no longer
  crashes. `mono_find_objects` marks objects Unity has destroyed as GONE (and probable leftover
  copies in memory as MAYBE STALE) and lists them last; calls on destroyed ones are refused
  instead of failing. A call that crashes
  inside the game now says so. `csharp_source` finds property getters (`get_X`). `unity_scene`
  takes an object's name as well as its ID. Struct fields (Colors, Vectors) show their numbers.
  Running a setter with `mono_call` (`set_X`, or `SetX` with a matching `GetX`, such as
  `Material.SetColor`) reads the value first, so undo puts it back.
- **New `unity_material` tool:** a material's shader properties and their values in one go, and,
  for a renderer, a warning when override values (a MaterialPropertyBlock) hide changes to its
  material.

- **Edit a Mono game's C# while it runs.** Under a class's or method's C# source (Unity tab), press
  **Edit**, change the code inside its methods or properties, and **Apply to the game**: the game
  runs your version from then on. **Revoke** puts the game's own code back (so do detaching and
  closing the game); nothing on disk changes. Mistakes are shown with their line. `base.` calls
  work; names, types, parameters, new methods and constructors can't be changed, and generic
  methods can't be edited. Short methods the game had already built into others keep their old
  code there.
- **Change values in code.** In the C# source, change a field's value (`= 250` to `= 9999`) and
  apply: static fields are set, and object fields in every object of the class there is now;
  Revoke puts each one's own value back. Constants are refused with where to change them instead.
- **IL2CPP games too.** The Unity tab's **C# outline** shows an IL2CPP class with its static values;
  change a field's value, or make a method return a fixed number or true/false, or do nothing
  (64-bit games). Methods whose machine code IL2CPP shares with others are refused.
- **Save as mod.** In a Mono game with BepInEx 5, **Save as mod** under the C# source turns your
  changes into a BepInEx plugin (Harmony patches for the methods, and the static values set as it
  loads) and adds it to Tools > Mods, switched on, so it loads every time the game starts.
- **RPG Maker MV and MZ games.** Tools > Dump game files copies out their database, maps and events
  (JSON), their JavaScript, and their images and sounds, decrypting encrypted ones (with the
  game's key, or the key worked out from an image when the game doesn't keep it). Edited files go
  back in with Put edited files back into a game (encrypted again where the game's were), and Undo
  puts the game's own back. The save editor opens their saves (`.rpgsave`, `.rmmzsave`) as named
  values and packs them the same way again when saving.
- **Ren'Py games.** Dump game files copies out what's loose in their `game` folder and in their
  `.rpa` archives (scripts as `.rpy`). Edited files go back as loose files, which Ren'Py reads before
  its archives; for a changed script, its compiled copy is taken out of the archive so the game
  doesn't load both. Undo takes it all out again. Archives are read as plain data only: one that
  asks to run code isn't read. Scripts a game keeps only compiled (`.rpyc`) can't be turned back
  into text yet.
- **GameMaker games.** Dump game files reads `data.win`: every string and lists of its sprites,
  sounds, objects, rooms, scripts and code as text, texture pages as PNG (GameMaker's own QOI
  decoded), and sounds by name, from `audiogroup` files too. The game's loose files (language
  files and the like) can be edited and put back. The code isn't decompiled, and nothing goes back
  into `data.win` yet. Diagnose says GameMaker keeps numbers as doubles, for the scanner.

## 1.8.0 (2026-12-11)

- **Cheat settings:** a library cheat's numbers are boxes under it in the Scripts tab: how strong
  the gravity, how fast Slow motion, Double speed and Fast character are, how high Super jump, how
  many jumps, how much wider the view. Changing one while the cheat runs starts it again with the
  new number; trainers get the number it had. Your own cheats get a box from a line like
  `local times = 0.33  -- setting: Gravity (times the game's)`.
- **Gravity you choose** (cheat library): **Gravity (Unity)** (the whole world's, in 3D and 2D
  games) and **Gravity** for Unreal characters, in place of Moon gravity (a third is still where
  they start).
- **More cheats:** for Unity games **Free mouse** (the pointer shown and let out of the window, for
  games that hold it) and **Field of view**; for Unreal games **No damage** (the engine's own "can be damaged" switch).
- **Trainer hotkeys no longer clash with a cheat's own keys.** Exporting gave cheats F1, F2, ... in
  order, so one could get F6 or F7, the keys Save spot and go back listens for itself: one press
  switched that cheat and did Save spot's job too. Those keys are now skipped, and typing one in says which cheat uses it.

- **Spawn… for Unity games** (Unity tab, Scene page): a copy of a loaded prefab, or (right-click)
  of an object in the scene, placed where the camera looks, on the floor, and taken out again.
  **Also prefabs the game hasn't loaded yet** lists every prefab in the game's Resources folders,
  read from its files (Unity 5.5 to 6), and loads one when it's placed. Agents: `unity_prefabs`
  (`all=true`), `unity_spawn` (an ID or a `path`).
- **In-game menu for exported trainers.** Tick **In-game menu (Insert)** in a trainer and Insert
  opens a menu over the game: the arrow keys pick a cheat, Enter switches it, Esc closes it (the
  game doesn't get those keys meanwhile). It's a see-through window of the trainer's own on top
  of the game (nothing is drawn inside the game or hooked), so it shows in windowed and borderless
  games, not in exclusive full screen.

- **Fix: Spawn said Mono games "can't make copies of objects".** MMOD's helper looked Unity's
  functions up by their full parameter names, as IL2CPP games write them; Mono writes short ones
  (`Object`, `string`). Both forms now match in Mono games, also in Call a function and Lua.
- **Fix: Mono games with BepInEx showed every object as gone.** BepInEx loads its own patched copy
  of Unity's core code, and the file's copy can be loaded too; MMOD used the copy the game doesn't,
  so the Scene page showed no positions and "There's no object with that ID any more", and
  `Camera.main` or `GameObject.Find` threw "Specified cast is not valid". MMOD now uses the copy
  the game's own code is bound to.

## 1.7.0 (2026-12-10)

- **Save file editor: Unreal saves by name.** Unreal's own save files (`.sav`, Unreal 4 and 5,
  including the new layout from Unreal 5.4) open on the Values tab as named values: whole numbers,
  numbers, true/false, text, vectors and the like, with lists, maps and structs opened up
  (`Inventory[2].Count`, `Stats{Kills}`). Change one and only its bytes change; longer or shorter
  text updates the sizes Unreal keeps in front of it. Values a game keeps in a format of its own
  are shown but not changed. Agents: `save_values` lists a save's named values (read-only).
- **Controller buttons as hotkeys.** A hotkey can be buttons on a controller held together, such
  as `Pad Back+Pad A`, in exported trainers, Export Trainer and Lua's `createHotkey`. In a trainer,
  **Change hotkey…** takes them by pressing them. Read through XInput (Xbox-style controllers, and
  most others through Steam or their drivers), any of four controllers.
- **Save .usmap (Unreal tab):** saves a running Unreal game's mappings file: every class, struct
  and enum with its fields' names and types (enum values included where they skip), which FModel
  and other asset tools need to open most Unreal 5 games' files. Agents: `unreal_save_usmap`.
- **Photo tools for the free cameras.** Unreal tab: **View** (field of view), **Focus** and
  **Blur** (depth of field) for the free camera, and **Sun height** and **Sun direction** for the
  level's sun (a directional light that can move), with **Sun back**. Unity tab (Scene page):
  **View**, **Focus** and **Blur** (depth of field, in games drawn with URP) for the free camera,
  and the same sun controls for the scene's sun. When a game's own day cycle turns the sun back,
  the status line says so.
- **Fix: Unity's free camera lost the game's effects in URP games** (bloom, colour grading): it
  now takes the game camera's URP settings.
- **Spawn… (Unreal tab):** puts a new object where the player is looking (the engine's own spawning),
  and takes it out again: any loaded class, or any Blueprint class in the game's list of assets
  (the engine's asset registry), loaded first. Agents: `unreal_spawn_classes` (`all=true` for the
  ones not loaded), `unreal_spawn` (a name or a class path). It's placed on the floor where the
  player is looking (up to the distance set), just in front of anything in the way, and the
  status says how far away it went.
- **Fix: Blueprint classes weren't found by name** (spawning, calling and other places that look
  a class up): only the engine's own classes were.
- **Version details in MMOD's programs.** MMOD.exe, mmod-cli, the helpers, the trainer (and so
  every exported trainer) and the practice program now say what they are in Explorer's
  Properties > Details: product MMOD, a description, the version and where the code is. Programs
  without them look more suspicious to antivirus programs.
- **Tests:** the "downloaded from the internet" check is tested on a text file, not on a DLL
  marked as downloaded (antivirus cloud lookups flagged that copy).

## 1.6.0 (2026-12-09)

- **Mods (Tools menu):** keep a game's mods, each in its own folder, and switch each one on and off
  with a tick. Switching on backs up the game's own files the mod replaces; switching off puts them
  back exactly and takes out what the mod added. Mods come from a folder or a .zip, can go into a
  folder inside the game, and two mods that are on can't replace the same file. A file the game
  changed since (an update) is kept, and a change cut short is undone the next time. Games with
  anti-cheat are left alone. Agents: `mods_list`, `mods_add`, `mods_switch`.
- **Cheat library: Unreal photo and display cheats.** Hide HUD (the HUD and every widget on
  screen, shown again when switched off), Wider view (20° more than the game's field of view), No frame-rate limit
  (the game's own cap and vertical sync off, put back when switched off, not saved) and Big
  screenshot (F9, twice the screen's size). They use only what every Unreal game has. For Unity
  games: Hide HUD (Unity) and No frame-rate limit (Unity). Lua:
  `unreal.instances(className)` lists the objects of a class or the classes made from it.
- **Save file editor: comparing saves.** **Compare with** now shows each place that differs read as
  the type picked, with what the other save has there (pick another type to read them again).
  **Find change** then finds a value you saw change: what it was in the other save (**Was**) and
  what it is in this one (**Value**), e.g. gold from 1250 to 1000.
- **Live game view in Direct3D 12 games** (Unreal tab > Map… > Game view): the pictures now come
  live in games that draw with Direct3D 12 too (most Unreal 5 games), about 30 a second, instead of
  a few saved ones. MMOD's helper copies each one off the graphics card on the game's own queue
  after its frame, moving the picture only from the state the game itself left it in.
- **Fix: the Unity map's Game view could freeze a game.** Some games draw the map camera's
  picture with one graphics device and show their frames with another; copying the picture across
  the two lost the game's graphics, and the game hung. The copy is now made with the picture's own
  device (and never across two).
- **Dump game files: Unreal games.** Tools > Dump game files (and `dump_game`) now reads Unreal
  4 and 5 games' containers: a list of every file in each .pak and .utoc (with its size and how
  it's kept), and the .pak files stored as they are or zlib-compressed copied out (config files,
  for one). Files compressed with Oodle (Epic's own, closed) are listed only, as are Unreal 5's
  IoStore containers; a container whose list of files is encrypted is named.
- **Free camera for Unity games** (Unity tab > Scene): photo mode, as the Unreal tab has. A camera
  of MMOD's is put where the game's camera is and the game is shown through it; fly it with WASD,
  Space and Ctrl (Shift: faster) and turn it with the mouse while the game is in front. **Pause the
  game** stops the game's time meanwhile. Unticking it brings the game's own view (and time) back.
- **Fix: trees missing from the Unity map's Game view.** Some games add things such as trees only
  to the frames they draw themselves, so MMOD's map camera, drawn apart from them, showed the
  ground and the trees' shadows but no trees. It now draws with the game's own frame (switched on
  for one frame per picture), which is also lighter on the game. (Effects off still draws the
  plain map apart, so there they can still be missing.)
- **Fix: MMOD's helper could stay in a game after it said goodbye.** Two connections to a game
  started at the same moment (MMOD's window and the map's or free camera's own, or MMOD and its
  command line) could both load the helper, and Windows then kept it loaded after it left. Loading
  is now one at a time for each game.
- **Scanner fix:** a next scan could lose real results when memory near them was freed between
  scans (common in a busy game): a whole block of results was dropped when any page in it couldn't
  be read. Now only the values on the pages that went are dropped. The first scan reads the same
  way, so values next to memory being freed are no longer missed.

## 1.5.0 (2026-12-05)

- **Decompile tab: whole-program analysis, as Ghidra does.** Opening an EXE or DLL from disk now
  goes through the whole program: every function the code leads to (from the entry point, exports,
  the function table, the calls between functions and code addresses kept in data), who calls
  each one, what it calls and the strings it uses. 32-bit programs, which have no function table,
  get their functions listed now too (before, only the entry point and exports). The function list
  shows how many functions call each one, and a decompiled function starts with its callers, its
  calls and its strings. A function that only jumps to another (a thunk) or ends by jumping to
  another is shown calling it, instead of with the other function's code inside it.
- **Decompile tab: getting around.** **Calls** lists what the function shown calls (in the game or
  a file); double-clicking a function's name in the code goes to it; back and forward buttons go
  through the functions shown. For a file, **Find in code…** searches the decompiled C of every
  function listed and **Export all…** writes them all as C into a folder, both in the background
  with a Stop button.
- **Your own types, as in Ghidra:** **Types…** in the Decompile tab takes structs, unions, enums
  and typedefs written in C (read by Ghidra's own C parser; `unsigned int`, `uint8_t`, `DWORD` and
  the like work). A field with a comment giving its offset (`int health; // 0x9E8`) is put there,
  so a struct can list just the fields you know. **Signature…** gives the function shown its
  return type and parameters in C; then `*(int *)(param_1 + 0x9e8)` reads `player->health`. Both
  are saved with the project and apply in the game and in files from disk. Agents:
  `define_types`, `list_types`, `set_function_signature`.
- **Agents can study programs from disk without running them:** `file_functions`,
  `file_decompile`, `file_references`, `file_strings`, `file_search_code` (search all the
  decompiled C), `file_name_function` and `export_decompiled` (every function as a .c file, with an
  index, the calls between them and the strings they use).

## 1.4.0 (2026-12-03)

- **Dump game files: Godot 3 games.** Their compiled scripts (Godot 3.1 to 3.6) come out as GDScript
  text and their textures as PNG or WebP, as for Godot 4 games. Their sounds and models aren't
  converted yet.
- **Dump game files: IL2CPP class outlines.** IL2CPP games keep no C# in their files, so when MMOD
  is attached to the running game and connected in the Unity tab, the dump now writes an outline of
  each class instead: its fields with their offsets, and its methods' names and parameters with
  where their compiled code is (no method bodies). Agents: `mono_outline_classes`.
- **True/false values:** a value type of its own (scanner, address list, Lua, agents: `bool`). In
  the address list a tick box switches it; in an exported trainer it's an on/off cheat that gives
  the game its own value back when switched off, and with **Can change** people tick it there. C#
  (Unity), GDScript and Unreal bools are added to the list as true/false. Lua reads it as
  `true`/`false`.
- **Unreal bools that share a byte** (several flags in one byte, as Unreal packs them): changing,
  freezing or undoing one from the address list, an agent or a trainer now changes only its own
  bit. Before, the whole byte was written, which could switch the other flags in it.
- **Cheat library for Unity games:** Slow motion, Double speed, Moon gravity and Save spot and go
  back (F6/F7), for any Unity game (Mono or IL2CPP). Each puts back what it changed when switched
  off. Lua scripts can find the player with `unity.player()`, the same way the map does.
- **Save file editor: named values.** Saves with structure open on a new **Values** tab: JSON,
  key = value settings files (Godot ConfigFile and text resources, INI) and Godot's binary save
  format (Godot 3 and 4). Double-click a value to change it. Only that value's bytes change, and the
  rest of the file stays exactly as it was. **Compare with** highlights the named values that
  differ.
- **Unity PlayerPrefs** (Tools > Edit Unity PlayerPrefs): see and change the settings and
  progress Unity games keep in Windows' registry, by name. Save keeps a backup of all the game's
  values first, and **Put back from a backup** restores one.
- **Dump game files: Godot sounds and 3D models.** Godot 4 games' sounds come out as OGG, WAV
  (QOA-compressed ones decoded) or MP3, and the meshes in their models and scenes as OBJ with UVs
  and normals (compressed resources and compressed meshes included).
- **Dump game files: Godot C# games.** Their code (the .NET assemblies in the `data_*` folder next
  to the game) comes out as C# projects, as Unity Mono games' does.
- **Put edited files back into a game** (Tools > Put edited files back into a game…; agents:
  `put_back_game_files`, `restore_game_files`): the files you changed in a dump folder go back into
  the game. Godot 4 games' `.pck` for now: text and data files, textures (from PNG or WebP) and
  GDScript; Unity games' text assets and textures in their `.assets` files (not yet in asset
  bundles). The game's own files are backed up first, outside its folder, and **Undo** puts them back
  exactly. Not for games with anti-cheat. Dumps now keep a list of what they wrote
  (`mmod-dump.json`).
- **Dump game files: Godot textures kept as PNG** (lossless imports with PNG forced) now come out
  as PNG files that open. Before, they had 4 extra bytes at the start.
- **Dump game files: Godot normal maps** compressed for PC (DXT5 or ETC2 with green kept in alpha)
  now come out as usual normal-map PNGs instead of being skipped.
- **mmod-cli in scripts and agents:** a command that started MMOD (or its service) no longer keeps
  the caller waiting after it's done. MMOD held on to the command's output, so a shell reading
  it to the end never finished.

## 1.3.0 (2026-12-03)

- **Dump game files** (Tools > Dump game files…; agents: `dump_game`): copies what's in a Unity
  or Godot 4 game's files out into a folder you pick, in forms you can open: its C# code as C#
  projects (Mono games; ILSpy's decompiler), textures as PNG, models as OBJ, sounds as OGG/WAV/MP3, text assets,
  fonts and videos, named by the game's own asset paths where it keeps them, with exact copies
  written once. Godot 4 games: their GDScript (compiled scripts turned back into text), textures,
  text files and every file in the pack, under the game's own paths. Only the files on disk are
  read; the game isn't touched. Unreal next.
- **Cheat library** (Scripts tab > Cheat library…; agents: `cheat_library`): ready-made Lua cheats
  for Unreal games (Fly, Fly through walls, Slow motion, Double speed, Fast character, Super jump,
  Moon gravity, Many jumps, Save spot and go back, Show FPS) and your own `.lua` files from your
  Cheats folder; add one to the Scripts tab (or turn it on straight away), or put them in a trainer
  with `export_trainer library=[...]`.
- **Find a value…** (Scanner tab): a guide to finding health, ammo or money: type the number, change
  it in the game, type the new one, until a few places are left (for a bar: say whether it went up or
  down); then add them to the address list. In Unreal games it first lists the player's fields named
  like it (`player.Health = 87.5`), often found without scanning.
- **Map for Unity games** (Unity tab > Scene > **Open map**, which finds the player itself; or
  right-click an object > Map, with this as the player…): the scene's objects from above, in metres,
  with Nearby, pins and the trail; double-click teleports onto the ground there (the game's physics),
  or with Shift at its height. **Game view** in Direct3D 11 games: the game's own picture from above,
  from a camera of MMOD's that draws only when the map asks (right way up, night scenes brightened);
  double-click the picture to go there. Untick Effects for the plain map: no fog, shadows or night,
  lit evenly. The game reads its whole scene in one go (a fraction of a
  second, even with thousands of objects); hidden objects are left out. Lua: `unity.all()`.
- **Free camera** (Unreal tab): photo mode. The game is shown through a camera you fly with WASD,
  Space and Ctrl (Shift: faster; the mouse looks around) while your character holds still; untick
  to get your own view back.
- **Map:** a **Nearby** list beside it (the world's objects nearest to you first, narrowed by the
  Highlight box; double-click one to go next to it), your saved Teleport spots as pins (double-click
  one to go there exactly) and a trail of where you've been.
- **What changed?** (Unreal tab; agents: `unreal_changes`): a snapshot of every number of the player
  and what it holds (inventory, components, controller, stats), then, after you do something in the
  game, the ones that changed by name, before and after. Double-click one to add it to the list.
- **Diagnose this game** (Help menu; agents: `diagnose`): what MMOD can do in the attached game and,
  for what it can't, why: the engine, anti-cheat, its graphics (the map's live view), whether the
  player and its movement were found (fly, character speed), and the engine calls MMOD needs.
- **Trainers:** the ready-made Fly cheats go up with Space and down with Ctrl, as MMOD's own Fly.
- **Lua:** `isKeyDown('Space')` (keys held while the game is in front) and `unreal.flyVertical(direction)`.

## 1.2.1 (2026-12-02)

- **Trainers from the command line:** `mmod-cli export_trainer` (and the agent tool of the same name)
  writes a standalone trainer from `.lua` files (named and given hotkeys by `-- name:` and
  `-- hotkey:` lines) and/or cheats given as Lua, Auto Assembler or kept values.
- Unreal paths into arrays work in Unreal 5 games (e.g. `player.Debug Items[0]`): MMOD read the
  array's flags where Unreal 5 keeps the element type, and said it wasn't an array.
- Fly and up/down also find the movement of players that aren't standard characters but use
  Unreal's character movement under another name.
- The command line keeps objects in list arguments (`cheats=[{...}]`).

## 1.2.0 (2026-12-02)

- **Live game view** (Unreal tab > Map… > Game view): in games drawing with Direct3D 11 the map's
  picture is live, about 30 pictures a second, copied off the graphics card as the game finishes
  each frame, without the game waiting for it. Dragging and zooming move the camera as you go, and
  **Follow** tracks you smoothly. Other games keep the saved pictures as before.
- Game view: fixed a crash when turning it on, black flicker, and the map jumping back after a move.

## 1.1.0 (2026-12-02)

- **Overhead map** (Unreal tab > Map…): the loaded world from above, every actor as a dot (sub-levels
  and streamed areas too) and you as a marker that follows you. Zoom, pan, highlight things by
  name, and double-click a spot to teleport there, onto the ground (found with the engine's own
  line trace; indoors, onto the floor at your level) or, with Shift, at your height.
- **Game view** (in the map): the game's own picture from a camera MMOD puts above you, drawn off
  screen so your view in the game doesn't change. Double-click it to go onto what's there, drag and
  zoom to move the camera, **Follow** keeps it above you as you move, and **Effects** off shows the
  raw map (the surfaces' own colours, without lighting, fog or effects).
- **Fly:** hold Space to go up and Ctrl to go down while flying, in games where flying only follows
  the camera sideways.
- Calls into Unreal games are much faster: the engine's static functions (the console, the map's
  ground trace) no longer look through every object each time.
- Save backups made in the same millisecond no longer overwrite each other.
- Call a function: the return value is shown with the out parameters, and empty lists can be passed.
- **Save backups** (Tools menu): watched save folders are copied automatically after each save (the
  newest 20 kept), and any copy can be put back.
- **All number types** scans (Scanner tab > Value type): a number as every whole-number size, float
  and double at once, each result with its type.
- **Trainers:** Export Trainer > Add a ready-made cheat: a console command (and the one that turns it
  off), Fly, Fly through walls, or Teleport to a saved spot (Unreal games), each with its own hotkey.
- **Lua:** `unreal.console`, `unreal.call`, `unreal.functions`, `unreal.position`, `unreal.teleport`,
  `unreal.moveBy`, `unreal.fly`, and `unity.scene`, `unity.children`, `unity.position`,
  `unity.setPosition`, `unity.setActive`. Trainers can use them in their Lua cheats too.
- **Unity inspector:** in the Scene page, an object's components (the game's own scripts too);
  double-click one to see and change its fields. Agents: `unity_scene` lists them.
- **Fly and through walls** (Unreal tab): the player flies where it looks, and can pass through walls.
  Agents: `unreal_fly` (undo puts it back).
- **Teleport** (Unreal tab > Teleport…, or right-click an object in the Unity Scene page): where it is,
  spots saved per game, Go there and Move by. Agents: `unreal_teleport` (undo moves the player back).
- **Call Unreal functions** (Unreal tab > right-click an object > Call a function…): any Blueprint or
  C++ function of an object, with its parameters filled in and what it gave back. Agents:
  `unreal_functions`, `unreal_call`.
- Calls into the game (Unity and Unreal) also work while the game is minimized, and in games that
  open a text console window.
- **Unreal console** (Unreal tab): run console commands in the game through the engine's own
  ExecuteConsoleCommand (online commands refused), and **In-game console…** to see which keys open
  the game's console or make it if the game left it out (tested on a real game that had). Agents:
  `unreal_console`, `unreal_unlock_console`.
- **Unity scene view** (Unity tab > Scene): the loaded scenes' objects as a tree, like Unity's
  hierarchy, with each one's position and scale. Untick Active to hide an object, double-click a
  position or scale to change it. Mono and IL2CPP games. Agents: `unity_scene` and
  `unity_scene_set` (approved first; undo puts the old value back).
- **Share entries as text:** right-click address list entries > Copy to share gives a short text
  (a readable list plus one `mmod:v1:` line) for a forum post or chat; Paste entries adds them to
  someone else's list, with pointer chains and update signatures, never frozen.
- **Save file editor** (Tools > Edit a save file): find a value in a game's save, save again in the
  game and Reload and narrow to the one that changed, compare two saves, change values and save.
  The original is kept as `<name>.mmod-backup` the first time.
- **Check for updates** (Help menu): asks GitHub which MMOD release is the latest and offers its
  page if it's newer. Checking when MMOD starts is off unless you turn it on; nothing about you is
  sent.
- **Debug symbols:** when a game ships .pdb files next to its EXE or DLLs (many Unreal games do),
  the Memory tab and the decompiler show its function names (`UpdateHealth:` on a function's
  first line, `UpdateHealth+0x1A` when hovering inside it). Only local files are read; nothing is
  downloaded.
- **Group scans:** Scan type > Group of values finds several values near each other in one scan
  (`4:100 4:30 f:1.5`, within 64 bytes by default); next scans follow the first value. Agents:
  `scan_first` with `scan_type` `group`.
- **Graph a value:** right-click a number in the address list > Graph this value over time: the
  last minute, read 10 times a second, with the lowest, highest and current value.
- **Step through code:** in the Memory tab, right-click an instruction > Pause the game here. When
  the game reaches it, the Debugger window shows the code and registers, with Step into (F7), Step
  over (F8) and Run (F9). Uses a hardware breakpoint, so the game's code isn't changed; closing the
  window lets the game carry on. 64-bit and 32-bit games.
- **Cheat Engine tables:** File > Open opens `.CT` files: values, pointers and groups go to the
  address list and Auto Assembler scripts to the Scripts tab (switched off). Entries that start at
  a symbol a script registers work once the script is on. Nothing runs on opening; Cheat Engine's
  Lua, custom types and hotkeys are listed as left out.
- **Inject a DLL** (Tools > Inject a DLL): load a mod DLL into the attached game. Before it loads,
  a warning shows whether the DLL matches the game, who signed it, whether Windows marked it as
  downloaded (and from where), and its SHA-256 with a VirusTotal link to look it up; Inject stays
  off until you tick that you trust it. Games with anti-cheat are refused, and agents, scripts,
  tables and trainers can't load DLLs.

## 1.0.1 (2026-12-01)

- Agents: the **Godot** tab follows them too (Tools > Follow agents in the tabs): `godot_describe`,
  `godot_tree` and `godot:` reads, writes and freezes show the node there.

## 1.0.0 (2026-11-30)

MMOD's first public release. Everything from the 0.x versions (the scanner and address list,
pointer chains that survive restarts and game updates, Unreal, Unity and Godot games by name, the
memory viewer, decompiler, Auto Assembler and Lua scripts, the speedhack, standalone trainers, the
assistant and the command line, for 64-bit and 32-bit games), plus:

- **Getting started** opens with a **Before you start** box: single-player and offline games only (and
  why), back up your saves, and why antivirus may warn about MMOD and its trainers. The Godot tab is
  listed too.
- **Crash reports:** if MMOD crashes, it saves a report (a text file and a small minidump of where
  its threads were) in `%LOCALAPPDATA%\MMOD\Crashes` for a bug report, and says so the next time it
  starts. Nothing is sent anywhere.
- Agents: `godot:` paths work wherever an address does (`watch_access`, `read_memory`, `dissect`, ...),
  not only in `read_value`, `write_value`, `freeze_value` and `add_to_address_list`.
- Releases are built and tested on GitHub, with a SHA-256 checksum for each zip.
- On older Windows versions the speedhack also speeds up the game's wall clock (Windows builds it
  on the same counter); on Windows 11 the wall clock stays at real time.

Checked on a clean Windows 11 (Windows Sandbox, offline) and on real games of each kind:
32-bit and 64-bit Unity (Mono and IL2CPP), Unreal Engine 5 and Godot 4.

## 0.8.0 (2026-11-30)

32-bit games get the rest of MMOD: watching what writes a value, Auto Assembler scripts and the
decompiler. And the Pointer Scanner makes chains that survive game updates by itself.

- **32-bit decompiler:** 32-bit games' code (and 32-bit programs and DLLs opened from disk) is
  decompiled as 32-bit x86, with Unity C# classes laid out with 4-byte pointers.
- **32-bit games: Auto Assembler scripts and code injection** make 32-bit code there (`eax`,
  absolute addresses), as do Lua's `assemble` and the agents' `assemble` and `injection_template`;
  they refused 32-bit games in 0.7.0.
- **Pointer Scanner: Survive game updates** (on by default): chains added from it are also found by the
  game's code, as with **Find it by code too**.
- **32-bit games:** "Find out what writes/accesses this address" (and what runs some code) works in
  32-bit games, and the memory viewer and disassembly read their code as 32-bit code.

Checked on one real 32-bit Unity (IL2CPP) game: the speedhack (the game's clock ran at exactly 2x),
watching what writes a value (the instruction and its callers) and decompiling that function with
its C# names. Auto Assembler scripts and code injection in 32-bit games are tested on MMOD's practice
program only so far.

## 0.7.0 (2026-11-30)

32-bit games, pointer chains that survive game updates, and game functions on structs.

- **Game functions on structs:** a struct's methods (a Vector3's, say) can be called: on a struct
  field, given by its `mono:` path (the method runs on it there, so it can change it), or on a copy
  given as numbers (`3,4`). In MMOD, trainers, Lua (`mono.callOn`) and for agents (`mono_call`).
- **Chains that survive game updates:** an address list entry's **Find it by code too** remembers
  the game code that uses its chain's start (a code signature); when an update moves that start,
  MMOD finds the code again and the chain keeps working. Saved in projects and exported trainers
  (trainer format 7); agents: `add_to_address_list` with `survive_updates`.
- **32-bit games:** pointer chains (address list, trainers, Lua) and the pointer scanner follow
  4-byte pointers there; they read 8 bytes before, so chains didn't work. (Auto Assembler scripts and
  code injection make 64-bit code, so they now refuse 32-bit games instead of crashing them.)
- **32-bit games:** MMOD's helper comes in a 32-bit version too (`x86\MMOD-Helper32.dll`, also
  built into exported trainers), so the speedhack, Unity classes and paths (Mono and IL2CPP) and
  game functions work in 32-bit games.
- **Processes** keeps up by itself: games started after MMOD appear (and closed ones go) while the
  list is shown and as you search, without pressing Refresh; the selection stays put.
- IL2CPP games: a game function that returns a number, true/false or a struct (a Vector3) shows
  what it returned; it showed nonsense (e.g. 6E-10 for 1) in real games.
- MMOD's helper no longer sometimes stays in the game after saying it's leaving (it could
  get stuck stopping its connections; now each one watches for a stop signal).
- Trainers no longer say "Unreal Engine wasn't found" when a Lua cheat in a Unity game happens to
  contain a word like "player".

Checked on real games: a 32-bit IL2CPP game (helper, game functions on objects and structs, strings,
lists, object search and a code pattern), a 64-bit IL2CPP game (game functions and their return
values, struct calls, a code pattern with its offset deliberately broken) and a Mono game (struct
calls on a copy and on a field). The speedhack in 32-bit games is tested on the practice program only.

## 0.6.0 (2026-11-27)

Trainers grow up: cheats with several values, settings to pick from, and cheats that run the
game's own functions.

- **Trainers: one cheat, several values.** Address list entries with the same name become one
  trainer cheat that switches them all together, and each value can be put back to what it was
  when the cheat is switched off (**When off: Put back**). Trainers made by older versions still work.
- **Export Trainer:** select values and press **Combine…** (or **Separate**); **Choices…** gives a cheat
  settings people pick from in the trainer (e.g. Speed: 1.5x, 2x, 5x), and **Player: Can change**
  lets them type their own value.
- **Trainers:** a **Setting** dropdown for the selected cheat's choices and **Change value…** for the
  values people may change, both applied at once, also while the cheat is on.
- **Run a Unity game's own functions** (Mono and IL2CPP): a C# method, static or on an object (a `mono:`
  path to it, its address, or a Unity object's name; virtual methods run its override), on the game's main thread,
  with arguments (numbers, text, a Vector3, or a Unity object by name). In Lua (`mono.call`), for
  agents (`mono_call`, asked for approval like other changes) and in trainers (**Game function…** in
  Export Trainer, with choices for the Setting dropdown, e.g. Give gold: 100 / 1000). Trainers
  carry MMOD's helper for this.
- **Export Trainer remembers:** what you set up there (ticks, names, values, hotkeys, Combine, Choices,
  Put back, Can change, game functions) is kept in the project, so the next export starts from it.
- **Lua in trainers reaches Unity games' C# code:** `mono.read`, `mono.write`, `mono.call` and `mono:`
  paths work in exported trainers (through the helper they carry).
- **Backup pointer chains:** an address list entry can carry several chains to the same value (the
  Pointer Scanner adds selected chains as one entry); the address most of them agree on is used, in
  MMOD and in exported trainers, so one chain breaking doesn't break the entry.
- **Pointer scans for agents:** `pointer_scan` and `pointer_rescan` (with `.mmodptr` files), and
  `add_to_address_list` takes backup chains.
- The decompiler names imported functions in functions the compiler split into several pieces.

Checked on one real Unity (Mono) game: combined cheats, Put back, the Setting dropdown, pointer
chains across restarts, and a static game function with a Unity object by name (an earlier build of
the call code). Calls in IL2CPP games, calls on objects, `mono.*` in trainer Lua and backup chains
are tested on MMOD's practice program only so far.

## 0.5.1 (2026-11-26)

- **Unreal Engine 5.7** games (checked on one): its object list keeps the object 8 bytes into each entry.
- When MMOD can't read an Unreal game, attaching says why.

## 0.5.0 (2026-11-26)

MMOD is now under the **MIT License** (it was Apache 2.0). For single-player and offline games
only, as before.

### New

- **Unreal Engine 4 games** (4.25 to 4.27, checked on 4.27; older Unreal 4 too, checked on a
  2016 game): the Unreal tab, Unreal paths, agents
  and Lua work as for Unreal 5. MMOD names the engine version it found ("Unreal Engine 4.27").
- **Godot 4 games** (checked on a Godot 4.1 game; GDScript): the scene tree with node names and
  classes, and the live values of every node's script variables. `godot:` paths
  (`godot:main/Player.health`) work in read_value, write_value, freeze_value, the address list
  (saved as a pointer chain from the scene tree), the Memory and Dissect tabs and Lua; agents get
  `godot_tree` and `godot_describe`; the **Godot** tab browses the tree, changes values and adds them to the address list.
- **Standalone trainers** (File > Export Trainer): a single-file trainer for people without MMOD.
  Address-list values kept at a value, Auto Assembler and Lua scripts, a hotkey each (any keys,
  punctuation included). The trainer waits for the game, refuses anti-cheat (also anti-cheat that
  loads later), takes in DLLs the game loads later, beeps on each hotkey press, lets people change
  hotkeys themselves (kept between runs), and switches everything off when it closes.
- **Character speed** (Unreal games): "Your character" in the toolbar's Game speed box speeds up
  only the player character; agents `set_game_speed method=character`, Lua
  `unreal.setCharacterSpeed`, and a "Faster character" Lua starter that also works in trainers.
- **Decompiler**: C# methods of Unity games come out with their types and the class's fields;
  references, strings and your own function names; code the IL2CPP linker shared between methods
  is reported as shared.
- **C# source** for Unity Mono games (ILSpy's decompiler).
- **Obfuscated Unity games**: scrambled names get stand-ins that stay the same every session
  (`Class_SDM0EEAA`, `float_TV0A51PW`), work everywhere a name does, and can be renamed (saved with
  the project). Suggest names guesses some from clues. Detects names in other alphabets and, in
  games mostly named like that, generated ASCII (that part is only tested on made-up names so far);
  the first can be switched off for games with real non-English names.
- **Find objects** shows which game object each Unity component is on.

### Fixed

- Closing MMOD's window takes its helper out of the game (it used to stay until the game closed).
- The helper is given longer to leave a busy game before MMOD reports that it's still there.
- Many smaller fixes from code reviews (see the git history).
