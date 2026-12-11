# OptiCraft: Nintendo DSi / DS Edition

Minecraft 1.2.5 running natively on the **Nintendo DSi** and **Nintendo DS / DS Lite** — a port of OptiCraft Heritage, an independent clean-room C++ reimplementation of classic Minecraft.

This port is focused on the Nintendo DSi and Nintendo DS, optimizing the codebase to run smoothly on both consoles while development continues to push performance even further on the consoles.

> **Disclaimer:** This is a fan project and is not affiliated with, endorsed by, or sponsored by Mojang Studios, Microsoft, or Nintendo. No copyrighted Minecraft game files (textures, sounds, or music) are included or distributed; you must provide your own legally purchased copy of **Minecraft Java Edition 1.2.5** to generate the required `assets.pak` file on your PC.

---

## AI Disclosure

This entire port (both the Nintendo DSi and original Nintendo DS builds) was created and optimized with the assistance of AI (**Claude**), directed, tested, and debugged on real **Nintendo DSi** and **Nintendo DS Fat** hardware.

---

## Features & What Works

* **Game Modes & Worlds:** Survival and Creative modes, world generation, saving, and deleting worlds (supports loading Minecraft 1.2.5 worlds from PC).
* **Dimensions:** Full support for the Overworld, **The Nether**, and **The End** on both versions.
* **Performance & Graphics:**
  * Focused on running at a smooth **30 FPS** on both consoles, with an unlockable **60 FPS** experimental option on the Nintendo DSi.
  * Day/night cycle and **dynamic lighting** support.
  * Texture pack (`texturepacks/`) and custom skin support.
* **Dual-Screen Gameplay & Controls:** Uses both screens during gameplay, featuring touch-screen menus, hotbar, inventory (Legacy Crafting and Java inventory), full button remapping, and optional ABXY camera controls.
* **Audio:** Sound effects and music support.
* **Multiplayer:** Local multiplayer between DS and DSi consoles, as well as online multiplayer with **Java 1.2.5 servers** over Wi-Fi on both versions (includes in-game chat). *(Note: A dedicated `no-net` DS ROM is built alongside the Wi-Fi build to maximize available RAM and performance in singleplayer).*
* All Java 1.2.5 features works

---

## World Generation Modes

### OptiCraft:
Terrain: A simplified version of Minecraft Java terrain designed to fit better within the hardware limits of both the Nintendo DS and Nintendo DSi.

### Minecraft Java 1.2.5 Terrain:
 Standard unmodified Java 1.2.5 terrain; currently experimental and Nintendo DSi only due to higher resource and memory demands, it can still experience issues while loading terrain because it is much heavier.

### Minecraft Java Beta 1.7.3 Terrain:
Classic Beta 1.7.3 terrain; also experimental and Nintendo DSi only for the same optimization reasons as Java 1.2.5 terrain, and still prone to terrain-loading issues on DSi due to its heavier workload, though it runs slightly better than the Java 1.2.5 terrain.

**(Planned for Bringing both Java 1.2.5 and Beta 1.7.3 terrain generation to the original Nintendo DS is planned, once the codebase is further optimized to port them)**

---

## Building from Source & Generating `assets.pak`

### Step 1: Prerequisites (One-Time Setup)
1. **OS:** Windows 10/11 (or Linux / macOS with Docker).
2. **Docker Desktop:** Install [Docker Desktop](https://www.docker.com/products/docker-desktop/). On Windows, running `COMPILAR OPTICRAFT.bat` will attempt to install it automatically via `winget` if missing. Open Docker Desktop and wait until it reports **"Engine running"**.
3. **Complete Source Tree:** Extract the entire repository, ensuring `external\zlib` and `external\stb` are present.
4. **Your Legal Copy of Minecraft Java Edition 1.2.5:**
   * The **1.2.5 client `.jar`** (typically located at `%APPDATA%\.minecraft\versions\1.2.5\1.2.5.jar`, or `bin\minecraft.jar` on legacy setups). Any `.jar` filename works.
   * The **`resources` folder** (`%APPDATA%\.minecraft\resources`) containing `sound`, `newsound`, `music`, `newmusic`, and `streaming` (required for in-game sound effects and music).

### Step 2: Add Your Minecraft Files
In the root of the project (next to `COMPILAR OPTICRAFT.bat`), locate the `Java_DS_DSi` folder (if it doesn't exist yet, run the `.bat` once to create it) and copy your files inside:

```text
Java_DS_DSi\1.2.5.jar      <- Your Minecraft 1.2.5 .jar
Java_DS_DSi\resources\     <- Your complete resources folder

*(This folder is ignored by git and never distributed).*
```

### Step 3: Compile (Windows)
Double-click **`COMPILAR OPTICRAFT.bat`**.
* On the first run, it downloads the BlocksDS build image and prepares the asset converter (this takes a few minutes; subsequent builds only recompile modified files).
* If your `.jar` and `resources` folder are found inside `Java_DS_DSi\`, it converts all textures, sounds, and music into:
  ```text
  bin\OptiCraft\assets.pak
  
* It compiles three `.nds` ROMs (without embedded copyrighted data):
  * `bin\OptiCraftDsi.nds` — **Nintendo DSi** (and Nintendo 3DS in DSi mode)
  * `bin\OptiCraftDs.nds` — **Original Nintendo DS** (NTR mode), offline / no-network build (more free RAM for singleplayer)
  * `bin\OptiCraftDsNet.nds` — **Original Nintendo DS** (NTR mode) with Wi-Fi enabled for LAN & online multiplayer

**Additional CLI Build Options (Windows):**
```bat
"COMPILAR OPTICRAFT.bat" dsi     :: Build only the DSi ROM
"COMPILAR OPTICRAFT.bat" ds      :: Build only the DS ROMs
"COMPILAR OPTICRAFT.bat" datos   :: Generate only bin\OptiCraft\assets.pak
"COMPILAR OPTICRAFT.bat" clean   :: Clean previous build artifacts
```

### Building on Linux / macOS (Docker)
From `src/dsi`:
```bash
# Nintendo DSi
docker run --rm -v "$PWD/../..:/repo" -w /repo/src/dsi skylyrac/blocksds:slim-latest \
  bash -lc "make -j4 -f Makefile.game"

# Original Nintendo DS (No-Net / Singleplayer)
docker run --rm -v "$PWD/../..:/repo" -w /repo/src/dsi skylyrac/blocksds:slim-latest \
  bash -lc "make -j4 -f Makefile.game VARIANT_NAME=OptiCraftDs NTR_COMPAT=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DNO_NETWORK -DDSI_SAMPLE_PROFILER=0'"

# Original Nintendo DS (With Wi-Fi Multiplayer)
docker run --rm -v "$PWD/../..:/repo" -w /repo/src/dsi skylyrac/blocksds:slim-latest \
  bash -lc "make -j4 -f Makefile.game VARIANT_NAME=OptiCraftDsNet NTR_COMPAT=1 NTR_NET=1 OPT=-Os EXTRA_DEFINES='-DDSI_NTR_BUILD=1 -DDSI_SAMPLE_PROFILER=0'"
```

To generate `assets.pak` from the repository root:
```bash
docker build -t opticraft-assets:2 tools/assets
docker run --rm -v "$PWD:/repo" -w /repo opticraft-assets:2 python scripts/build_assets.py \
  --jar /repo/Java_DS_DSi/1.2.5.jar --resources /repo/Java_DS_DSi/resources \
  --work /repo/build_assets --out /repo/bin/OptiCraft/assets.pak
```

---

## SD Card Installation & Playing

1. **Copy Game Data (`assets.pak`):**
   Copy the generated `bin\OptiCraft` folder to the **root** of your SD card:
   * **Original Nintendo DS:** `sd:/OptiCraft/assets.pak`
   * **Nintendo DSi:** `sd:/OptiCraft/assets.pak`
   > **Note:** The DSi build checks `sd:/OptiCraftDSi` first and falls back to `sd:/OptiCraft` if not found. Using `OptiCraftDSi` keeps worlds, settings, and logs isolated if you also have the 3DS port on the same SD card.
2. **Copy the ROM:**
   Place the `.nds` ROM wherever your launcher looks for games:
   * **DSi (TWiLight Menu++, Unlaunch, Memory Pit...):** `OptiCraftDsi.nds`
   * **Original DS (Slot-1 Flashcart with DLDI):** `OptiCraftDs.nds` (or `OptiCraftDsNet.nds` for multiplayer)
3. **Optional Extras:**
   * Copy PC Minecraft 1.2.5 worlds into `/OptiCraft/saves/` (or `/OptiCraftDSi/saves/`).
   * Place custom texture packs in `/OptiCraft/texturepacks/` (or `/OptiCraftDSi/texturepacks/`).
4. **Launch:** Start the ROM from your homebrew menu. Worlds (`saves/`), configuration files, and `debug.log` are saved automatically inside the active game folder. If `assets.pak` is missing, the ROM will display the exact path where it expects the file.

---

## Controls

*(Note: Controls can be remapped in the Options menu)*

| Input | Action (In-Game) |
| :--- | :--- |
| **D-Pad** | Move / Walk |
| **Touch Screen** | Camera look, hotbar, inventory & menus |
| **ABXY** | Action buttons / Optional camera look mode |
| **L / R** | Place / Use & Break / Attack |
| **START** | Pause menu |
| **SELECT** | Sneak / Debug options |
| **B + D-Pad Up** | Open multiplayer chat |

---

## Troubleshooting & Bug Reports

* **"Docker is not running":** Open Docker Desktop and wait until it says `"Engine running"`.
* **"Missing `external\zlib`":** Ensure the full repository archive was extracted.
* **`[SIN DATOS]` warning during build:** Your `1.2.5.jar` was not found in `Java_DS_DSi\` (the ROMs will still compile, but `assets.pak` won't be generated).
* **No sound or music in-game:** Ensure the `resources` folder was placed inside `Java_DS_DSi\` before building `assets.pak`.

If you encounter a crash or bug in-game, please open an Issue with a screenshot and attach the **`debug.log`** file located inside `/OptiCraft/` (or `/OptiCraftDSi/`) on your SD card.

---

## Clean-Room Implementation

OptiCraft Heritage is developed as an independent clean-room implementation in C/C++, engineered around its own runtime, memory policies, and console-specific rendering backends. It does not contain proprietary source code or copyrighted assets from Mojang Studios or Microsoft.

---

## Credits

* **OptiJuegos:** Creator of [OptiCraft Heritage], the clean-room C++ engine this project is based on.
*  **Claude (by Anthropic)**: wrote the code of the DS/DSi Port (this Port wouldn't exist without Claude)
* **Danielpro9:** project lead and "creator" of both the **Nintendo DSi** and **Nintendo DS** ports, tested on real Nintendo hardware.
* **JohanGCX**, creator of https://github.com/JohanGCX/EaglercraftDS-1.7.3 , and I use the bottom screen style as it looks in-game.
* **atomik07/yetanothervocaloidfan (Friend)**:A Tested early builds of the Nintendo DSi port on real DSi hardware.
* **BlocksDS, libnds & DSWiFi:** Nintendo DS / DSi homebrew toolchain and libraries.
