![32Silicon: 32-bit and 64-bit Intel Mac apps and games, running on Apple silicon](docs/images/banner.png)

**[Join the 32Silicon community on Discord](https://discord.gg/eprRswCCpw)** to talk about games, get help and share what works for you.

<table><tr><td width="50%" valign="top">

https://github.com/user-attachments/assets/60123841-60ab-4ec4-a121-61405b6508ca

</td><td width="50%" valign="top">

https://github.com/user-attachments/assets/48f2bf1e-6b5d-4edc-9bb0-d7d4d61653d2

**Gameplay demo**

</td></tr></table>

<p align="center"><img src="docs/images/window.png" width="720" alt="32Silicon showing a Steam library as a carousel, with Portal 2 in the middle"></p>

In 2019, macOS stopped running 32-bit programs, and a large part of Mac gaming history stopped with it. Rosetta, which 64-bit Intel programs need on Apple silicon, is on its way out too. **32Silicon runs both on today's Macs.** It takes the Intel Mac version you already own, from Steam or from an old disk, and runs it on Apple silicon without Rosetta, without Wine and without changing the program itself.

Website and compatibility database: https://jacksondam.com/32Silicon/

- **For any program.** 32Silicon rebuilds the 32-bit side of macOS instead of adapting one game at a time.
- **32-bit and 64-bit.** 64-bit Intel apps run without Rosetta too. This is new in 0.6.0 and at an early stage, and Blender 2.79, CotEditor 3.8.9, HandBrake 1.3.3 and VLC 2.2.8 work.
- **Native-feeling performance.** The program's code is translated to arm64 while it runs, and its OpenGL is drawn with Metal. Nothing depends on Rosetta, which Apple is winding down.
The translation layer is so efficient that high-refresh and 4K gaming is possible in many titles and performance is excellent on M1 and A18 Pro systems.
- **Works with Steam.** Patched games start from Steam as before, with your saves, and **Restore** undoes the patch.

[Install](#install), [Speed](#speed), [What runs](#what-runs), [How it works](#how-it-works), [Other ways to run old games](#other-ways-to-run-old-games), [Known limits](#known-limits)

## Install

You need a Mac with Apple silicon (provisional Intel support) and macOS 14 or later. So far 32Silicon has been built and tested on macOS 27 only; reports from older versions are welcome.

### Download the app

1. Download [32Silicon.app.zip](https://github.com/JacksonDam/32Silicon/releases/latest/download/32Silicon.app.zip) from the [latest release](https://github.com/JacksonDam/32Silicon/releases/latest), unzip it and move 32Silicon to your Applications folder.
2. The app is not yet notarized, so you will need to allow it to run the first time: open it once, then go to **System Settings → Privacy & Security**, scroll down and click **Open Anyway**.

### Or build it yourself

An app that you build on your own Mac opens without that step. You need about 1 GB of free space.

```
git clone https://github.com/JacksonDam/32Silicon.git
cd 32Silicon
./install.sh
```

`install.sh` checks your Mac, installs Apple's Command Line Tools if they are missing, downloads the open-source libraries it needs, builds 32Silicon and puts it in your Applications folder. The first build takes about 5 minutes on an M4. `./install.sh --check` only tells you what is missing. [SECURITY.md](SECURITY.md) lists everything it changes on your Mac.

### Use it

Open 32Silicon:

- **Steam Games** shows the Intel Mac games in your Steam library as a carousel. Go to one and press **Patch**, or press **Patch All**. Steam must be running when you play.
- **Apps** takes any 32-bit or 64-bit Intel app, or a `.zip` or `.dmg` that contains one, tells you whether it uses functions that 32Silicon does not have, and makes a copy that opens like any other app.
- **Installers** unpacks old installer packages that refuse to run on this Mac.

After you get a new version of 32Silicon, press **Update All** to give it to the games and apps you already have.

If a program does not work, choose **Save Diagnostics…** in the 32Silicon menu and attach the file to an issue. Nothing is sent by itself.

## Speed

![Bar charts of frame rate, memory and processor use](docs/images/charts.png)

- **Large games:** 3.6 to 3.8 times the frame rate of the fastest alternative that ran, with 1.7 to 4.5 times less processor time for each frame.
- **PopCap games:** 32Silicon holds each game's limit, 100 frames per second or 30 in Feeding Frenzy. It uses 1.4 to 1.8 times less processor time than PopSilicon with Rosetta, and 3.6 times less in Plants vs. Zombies, where PopSilicon falls to 31 frames per second.
- **Where others are ahead:** the rewritten PvZ-Portable needs about half the processor time of 32Silicon. The Windows version of Portal 2 needs less than half the memory. Chuzzle and Plants vs. Zombies need about 20% more memory than with PopSilicon.

Two Windows versions are missing from the charts. DiRT 3 needed several seconds for each frame of its race under Wine on this Mac, and the copy protection of GRID 2 does not start there.

## What runs

About 150 games are known to play, and almost 30 apps work. We tested about half of the games, and users reported the rest. The [compatibility database](https://jacksondam.com/32Silicon/compatibility/) lists them all with notes, and also what does not work yet. Among them are:

| | |
|---|---|
| **Valve** | Portal, Portal 2, Half-Life, Blue Shift, Opposing Force, Half-Life: Source, Half-Life Deathmatch: Source, Half-Life 2, Episode One, Episode Two, Lost Coast, Half-Life 2: Deathmatch, Counter-Strike, Condition Zero and its Deleted Scenes, Counter-Strike: Source, Day of Defeat, Day of Defeat: Source, Deathmatch Classic, Left 4 Dead, Left 4 Dead 2, Ricochet, Team Fortress Classic, Team Fortress 2 |
| **Feral Interactive** | Batman: Arkham Asylum, Borderlands: Game of the Year Edition, Deus Ex: Human Revolution – Director's Cut, DiRT 3, DiRT Showdown, GRID 2, LEGO Batman 2: DC Super Heroes, LEGO Star Wars: The Complete Saga, LEGO The Hobbit, LEGO The Lord of the Rings, Mafia II, Mini Ninjas, Rayman Origins, XCOM: Enemy Unknown |
| **Aspyr** | BioShock Infinite, Call of Duty 4: Modern Warfare, Doom 3, Duke Nukem Forever, Enemy Territory: QUAKE Wars, Prey, Sid Meier's Civilization IV |
| **PopCap** | Bejeweled 2, Bejeweled 3, Bookworm Deluxe, Chuzzle Deluxe, Feeding Frenzy, Peggle, Peggle Nights, Plants vs. Zombies, Zuma Deluxe, Zuma's Revenge |
| **Other games** | Age of Empires III, Age of Wonders III, Amnesia: The Dark Descent, Braid, Garry's Mod, Halo: Combat Evolved, Killing Floor, Max Payne 3, Minecraft: Story Mode, Spec Ops: The Line, Surgeon Simulator 2013, The Walking Dead, Victoria 2 |
| **Apps** | Adium 1.4, Blender 2.63, DOSBox 0.74, Firefox 45, GarageBand '06, iMovie HD 6, Keynote '09, Numbers '09, Pages '09, QuickTime Player 7, ScummVM, TextWrangler 3.5.3, VLC 1.1 |
| **64-bit apps** | Blender 2.79, CotEditor 3.8.9, HandBrake 1.3.3, VLC 2.2.8 |

The same game from Steam, the Mac App Store or a disc can behave differently. The database says where that is known.

Speed is measured with 16 of these games: Portal, Portal 2, BioShock Infinite, DiRT 3, GRID 2, Surgeon Simulator 2013 and the ten by PopCap.

Four of Valve's games need an older build, because the current one does not start on any Mac. In Steam, open the game's Properties and choose this under Betas, then patch the game:

- `previous_build` for Counter-Strike: Source, Day of Defeat: Source and Half-Life Deathmatch: Source
- `steam_legacy` for Half-Life 2: Deathmatch

After patching, Steam's Play button starts them.

Many more should run, because they use the same parts of macOS, but most old Mac programs have not been tried with 32Silicon.

## How it works

![Diagram: a 32-bit program, the parts of 32Silicon, and macOS below](docs/images/how-it-works.png)

A 32-bit program needs two things that macOS no longer has: something that runs its code, and 32-bit versions of the system libraries it calls.

- **Code.** A translator turns i386 code, including x87, MMX and SSE, into arm64 while the program runs. An interpreter does what the translator leaves out. Both are checked against 900,000 random instruction sequences, whose correct results were recorded with Rosetta.
- **System functions.** 32Silicon supplies about 18,900 functions of the 10.6 system. Most exist in macOS today and only need their numbers, structures, objects and callbacks converted. The rest, such as QuickTime, QuickDraw, the Carbon toolbox and the Sound Manager, are written again from Apple's public documentation.
- **Graphics.** OpenGL is drawn with Metal by 32Silicon's own implementation.
- **64-bit programs.** macOS still has the 64-bit system libraries that these programs call, so they mainly need a translator for their code. It is a separate one for x86-64, checked against 1.3 million results recorded with Rosetta.
- **Checking.** More than 700 test programs also ran on a real Mac OS X 10.7.5, and 95% of the results they print are the same. Every other result has [a reason](docs/lion.md).

32Silicon is written under [clean-room rules](docs/clean-room.md): Apple's code must not be disassembled, and what it does is learned from documentation and from running programs.

## Other ways to run old games

![Diagram: what 32Silicon, a Rosetta wrapper, a game-specific launcher, a recompilation, a rewrite, Wine and AArchX each put between a program and the Mac](docs/images/other-ways.png)

Each has its strengths:

| | Good at | Costs |
|---|---|---|
| **32Silicon** | Original Mac programs, 32-bit and 64-bit, many of them, no Rosetta | A function that is missing or behaves differently can break a program; 64-bit support is new |
| **Rosetta wrapper**, such as [PopSilicon](https://github.com/JacksonDam/PopSilicon) | Runs the game’s code exactly as an Intel Mac would | Needs Rosetta; each game needs work of its own |
| **[mac32](https://github.com/Shagulka/mac32)** by Boris Khesin | Original Mac programs of many kinds, such as Portal 2, Counter-Strike 1.6 and Telltale's games; other projects build on it | Needs Rosetta; some programs only work partly so far |
| **[Valve32](https://github.com/vakesz/Valve32-MacOS)** by Gabor Pinkova, based on mac32 | Counter-Strike, Half-Life, Portal and other games by Valve, installed and started from one app | Needs Rosetta; only for Valve's games |
| **Game-specific launcher**, such as [DiRT 3 Launcher](https://github.com/PipeKnight/dirt3-apple-silicon-launcher) | Extras for that game, such as modern controllers | Needs Rosetta; one game |
| **Recompilation**, such as [bioshock-infinite-recomp](https://github.com/bmbowdish/bioshock-infinite-recomp) and [portal2-recomp](https://github.com/yoshisuga/portal2-recomp) | Native code, can go to other devices such as the iPhone | This approach needs the user to reobtain recomps for each game and recomps are not always well optimised despite being native code |
| **Rewrite**, such as [PvZ-Portable](https://github.com/wszqkzqk/PvZ-Portable) | Native, open to changes, runs almost anywhere | Some rewrites may not have full parity with the original game |
| **Wine**, with DXMT or Apple's Game Porting Toolkit | Windows programs, a much larger library | Needs Rosetta and the Windows version, and used the most processor time in our tests |
| **[AArchX](https://github.com/mont127/AArchX)** | Original Mac programs, 32-bit and 64-bit, no Rosetta | Fewer old games so far: in our test of version 1.0.7, 14 of the 16 games above did not get as far as playing, and the other two were not tested to the end |

## Known limits

- PowerPC programs do not run. Support for 64-bit Intel apps is at an early stage: it needs Apple silicon and macOS 13 or later, and some apps do not work yet.
- Programs that need their own kernel extension, such as some copy protection, do not run.
- Controller support is hit and miss.
- Online play on servers with Valve's anti-cheat (VAC) has not been tried. For most of Valve's games, 32Silicon only changes the script that starts the game, not its program or libraries. Valve hasn't said how VAC treats translated games, and a VAC ban is permanent. To stay off protected servers, add `-insecure` to the game's launch options in Steam.
- 32Silicon also builds on Intel Macs, where it runs the program's code directly on the processor. That version is tested far less.
- You need your own copy of every program. 32Silicon contains none and does not remove the ownership check of Steam games.

## Documentation

[docs](docs/README.md) explains the parts in detail. Good places to start:

- [Running programs from Terminal, and every setting](docs/running.md)
- [Building, testing and the tools](docs/tools.md)
- [Architecture](docs/architecture.md) and [performance](docs/performance.md)
- [Fixes for bugs in particular games](docs/game-fixes.md)

## Licence

[MIT](LICENSE.md). The projects that the build downloads keep their own licences, listed in [THIRD-PARTY.md](THIRD-PARTY.md). To report a security problem, see [SECURITY.md](SECURITY.md).

32Silicon is not made or endorsed by Apple, Valve or the makers of the programs named here.
