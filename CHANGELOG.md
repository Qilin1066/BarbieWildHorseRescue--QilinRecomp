# Changelog

All notable changes to this project are recorded here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses [Semantic Versioning](https://semver.org/). While the recompiler is being built, a minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays the game. Past entries are never rewritten.

## [Unreleased]

- Loading pages are paced by the work they have to do, no longer by the screen's frames (with the frame rate set to "the game's own" they stay as on the console).
- Simple controls (Controls page): one press puts the whole game on the left hand alone, the right hand alone, on a keyboard or a controller, or on the keyboard and the mouse.
- A button that stays down (Controls page): one press holds it, the next lets it go, for hands that tire.
- At the keyboard, the screen shows which key is A, B, X and Y: for the first minutes of the first start, and for as long as you like from the Controls page.
- Dutch: the disc has the game's whole text in Dutch, and it can be chosen now (Game page). At the first start the game takes the computer's language.
- The makers' films before the title screen can be left out (Game page).
- The game takes saves copied from an Xbox. It said they were damaged.
- Where a save really is damaged, the game now says that earlier states are kept, and where to find them.
- Your saves as one file: the launcher's More page (and `--export-saves`) packs all of them into a .zip, to keep or to take to another computer, and takes such a file in again. The saves it replaces are kept first.
- Every start backs the saves up where something changed, the last 30 times. The launcher's More page, or `--restore-saves`, goes back to one of them.
- Mods: a folder in the data folder's `mods`, laid out as the disc is, has its files read in place of the disc's. The Game page lists them, each with a switch.
- The field of view can be set (Game page).
- Riding without the HUD, for screenshots and videos (Game page).
- The settings menu is in Dutch too.
- "21:9 ultrawide" is 21:9 exactly. It was a hair wider.
- On wide pictures the title's name keeps its shape, and the counter of hearts stays in line with the others at the left edge. It stood nearer the middle. The counter of presents no longer jumps to the middle while a gate asks its question, and the loading pages keep their shape.
- On wide pictures the rings of the sun's glare lie on one line with the sun again.
- The frame rate counter's (F3) slowest moments are those of the last 20 seconds at any frame rate.
- On a graphics card that can't keep up with 60 frames a second, the automatic render resolution goes down a step by itself, and back up if that brought nothing (Display page; it can be switched off).
- Render resolutions of 5x and 6x the original (up to 2880 lines), for large screens and the smoothest edges.
- Window size (Display page): the picture at a whole multiple of the original's size.
- On a laptop: 60 frames a second at most while it runs on its battery (Display page; off until you turn it on).
- The menu says how many pictures of a texture pack were found, and when a pack or a mod is still in its archive, or a mod has no file the disc knows.
- Buttons in the menu open the folders of the mods, the textures and the screenshots.
- "Copy details for a report" also has the system's version, the processor's threads, the memory, the size drawn at and the kind of controllers.
- Texture packs can have DDS pictures (DXT1, DXT3, DXT5, BC7 and 32-bit) beside PNGs, and the log says when pictures are there whose names no texture has.
- The mouse's buttons can be set as controls.
- A dead zone for the triggers (Controls page), for a controller whose trigger no longer rests at nothing.
- Gentler steering with the keyboard (Controls page): a key can turn the reins over up to half a second instead of all at once.
- Steering by tilting the controller, one with motion sensors, or the phone itself (Controls page).
- Two players at one keyboard (Controls page): the arrows and the keys beside them, or the number pad, are controller 2.
- A controller's Share or Capture button saves a screenshot, where no control and no mute is on it.
- After a crash the next start says so, and the report is kept in the data folder (`crash-report.txt`), also where the game was started without the launcher.
- A wireless controller whose battery is nearly empty says so on the screen, once.
- With several controllers, any of them can be made controller 1 from the Controls page, a fifth one too, and each can be shaken to tell which is which.
- A controller whose buttons aren't known is named on the Controls page, with a button that lets it play.
- Nintendo controllers: A, B, X and Y can count by their letters instead of by their places (Controls page).
- A window surface lost in the moment the graphics card is chosen no longer ends the start of the game.
- The game says so when it puts back a save that was cut off by a crash or a power cut, and when an earlier save you chose is in place, or couldn't be.
- The boxes that come before the game's window opens, or as it stops, are in German, French, Spanish, Italian and Dutch too.
- This update builds the whole game once more, as at the first start; your saves and settings stay as they are.
- The launcher says where the unpacked disc and the compiled files go as you choose your disc, and lets you pick another folder there.
- Linux and Steam Deck: the downloads read Nintendo's Switch 2 controllers by USB cable (they need the system's libusb, and leave to open the controller, which the `steam-devices` rules give).
- Setting the game up in Recomp Launcher, or with `--setup`, says before the disc is unpacked, not minutes later, that Vulkan 1.3 or room on the drive is missing. A folder with too long a path is named as the reason when a build fails.
- Recomp Launcher no longer asks for another disc when the drive is too full to unpack the one you chose: it says so.
- Linux: started by a program that is an AppImage, the launcher no longer takes that program's libraries for a missing graphics driver.
- Reports leave out your account name in Windows' short form (`ALICES~1`), where the home folder is reached by a link, and where the name has accents, too.
- When the game froze and Windows closed it, the launcher says so.
- "This download is incomplete" is said only when a file is gone. A file that an antivirus holds for a moment is waited for.
- The launcher starts faster from FAT and exFAT drives (many USB sticks and cards): the game's files are no longer read whole each time.
- Files that Finder or Explorer leave in the download's folder no longer have the game built again.
- Linux: the game is compiled for one C library version (2.35) instead of your system's own. It keeps starting after Bazzite, Silverblue or SteamOS go back to an earlier image, and inside a Flatpak's or Steam's container.
- Linux on ARM: the game is compiled for every 64-bit ARM processor, no longer for what the compiler takes yours to be. On some, such as the Snapdragon 8 Gen 2, that could end a game with "illegal instruction".
- Windows: in a data folder with a very long path (some 145 characters and more) every save after the first was refused. They are written.
- A save cut off by a full disk, a crash or a power cut: the last whole one is put back. A damaged save could be left in its place.
- Android offers to keep your saves when the app is uninstalled.
- A short lack of memory while the compiled shaders are saved no longer ends the game.
- NVIDIA cards: a crash that could follow when the graphics card stopped and was started again is mended.
- FSR 3 and its frame generation: the first pictures after turning them on show the game alone, nothing left over from what the graphics card's memory held before.
- A stick or a button that hangs as the settings menu is closed no longer holds back the other controls.
- The full screen takes the refresh rate of the monitor it is on, also after it was moved to another one.
- Windows: texture packs can load PNG files from folders with very long paths.
- Mute: a switch on the Game page, and a key or a spare controller button of your choice for it.
- Night mode (Game page): quiet sounds louder and loud ones quieter.
- Try the controllers (Controls page): each controller's sticks, triggers, buttons and battery. The menu leaves the controllers alone meanwhile, so that every button can be tried; hold B for a second to close it.
- Quick choices (Display page): Light, Balanced or Best, and Least delay.
- The frame rate counter (F3) says what holds the picture rate back when it falls behind: the graphics card or the processor.
- Phones and tablets: move the buttons on the screen to where your thumbs are.
- Android: the phone's own motor can play the game's rumble while no controller is connected, and can be felt at each press. Both are off until you turn them on.
- Phones and tablets: fewer pictures between the game's own while the device is hot or saves its battery.
- The settings menu, standing open, takes far fewer pictures from the graphics card while nothing changes.
- The game no longer writes the graphics driver's compiled shaders in the middle of play, but while the settings menu is open, or when you quit; the window closes at once.
- Texture packs: PNG textures load faster. Screenshots and dumped textures are smaller files.
- A guide for when something goes wrong: docs/troubleshooting.md.
- Android: with another app's window or a floating panel in front, a touch on the game makes it go on. It took no control for as long as the other window was there.
- Android: the phone's status and navigation bars no longer lie over the game.
- Android: coming back to the game from another app shows the picture again on phones whose graphics driver reports the old window in an unusual way. The game could end there.
- Android: changing the system's bold text setting, or a SIM card, while the game is open no longer starts the game anew.
- Android and iPad: when the system runs short of memory, the game gives back what texture packs keep after drawing and the textures it no longer draws.
- When the graphics driver stops, the log says the reason the driver gives, where it gives one.
- A graphics driver that has no answer for the window's size while the screen changes mode is asked again for up to ten seconds. It ended the game.
- Windows: switching full screen or the screen in the settings menu no longer freezes the game, and a graphics driver that asks something of the window while the game draws is answered.
- When one of the game's own checks fails, the message names the check and what the game said of it.
- Sound: when the system changes to another playback device (a Bluetooth headset connecting), the game no longer stands still until that one is open.
- Steam Deck: in game mode the full screen box in the menu is the desktop's setting only, F11 leaves the game over the whole screen, and the screen's refresh rate is left to game mode.
- A message the game writes for the console's debugger goes into the log. It ended the game.
- The first press of Enter, or of a controller's A, does what the menu's highlighted button says, in its questions too, and a key held since the game answers nothing. It did nothing where a mouse or the program itself had opened the question. The same goes for the launcher.
- Alt+Enter with the settings menu open switches full screen and nothing else. It also pressed the menu's highlighted button.
- Launcher 48: moving the files folder, or unpacked discs, to another place no longer loses the rest of a file the drive couldn't read to its end. Such a file stays where it is, and the launcher names it.

## [0.22.0] - 2026-12-27

- The settings menu and the hint at the start call a controller's buttons by the names on your controller: View and Menu, Create and Options, Cross or Circle, instead of an Xbox 360 controller's.
- Android: the app speaks German, French, Spanish and Italian as well as English: your phone's language, or the one chosen for the app in Android's settings.
- Phones and tablets: play without a controller. Touch the screen and a controller is drawn on it: the left stick is wherever your left thumb lands, the buttons and the right stick are under the other. Their size, how solid they are, a left-handed layout and turning them off are in the settings menu, which a finger now scrolls and presses.
- Phones and tablets: half the traffic to memory for each picture of the films and menus. The depth of a finished picture, which the next one throws away, is no longer written out; where it is wanted after all it is drawn again. The picture is the same.
- Windows: less work for the processor before each picture. The game watched the clock for the last 2 thousandths of a second, an eighth of the time at 60 pictures a second; now only for as long as this computer needs to be on time. (The original frame rate keeps the whole of it.)
- Laptops and handhelds: while the game waits for its next picture the processor can rest. A clock woke it a thousand times a second.
- The settings menu, its notices and its questions speak German, French, Spanish and Italian as well as English: your system's language, or the one you choose under "The menu's language" on the Game page. If a wording reads wrong in your language, tell us and it is corrected.
- Long texts and buttons in the settings menu stay inside the window, on small screens too.
- Phones and tablets: the settings menu leaves out what only a computer has (full screen, function keys, muting for another window) and stays clear of a camera's cutout.
- When the graphics driver stops or is updated while you play, the game waits for the graphics card and goes on where it was. It ended, and what wasn't saved was lost. (Not on a Mac or iPad.)
- A save that can't be written (a full drive, a folder that can't be written to) is told on the screen, with the reason and what to do.
- The first time you start the game, its language is your system's, if your disc has it. It was always English. A language you have chosen stays.
- Phones and tablets: on a new installation the settings menu opens, with the game paused, when another app comes to the front (a call's screen, the notifications). "Pause when another app is in front" in the menu turns this on or off.
- Phones and tablets: the hint at the start and the list of keys name what a phone has (Back, a controller's Back + Start) instead of F1 and F11.
- Steam Deck: in game mode the game starts full screen. Its small window was enlarged and blurred.
- Android: another game's disc image is refused after its first bytes, with its name. It was copied whole first.
- Android: "Remove the game from this device" frees the space of the disc's copy and the build. Your saves stay.
- Mac: the game's picture is shown in its window. The window could stay black, with the game running and heard behind it.
- Less work for the processor on the trails: drawing takes a tenth less of the game's main thread, and music and filtered sounds are mixed in about two thirds of the time. The picture and the sound are the same to the byte.
- Sound: on a Bluetooth headset whose microphone is in use, and other devices of a low sample rate, music and voices no longer have a harsh hiss or ringing over them. Every other device sounds exactly as before.
- Music or speech the game asks for while an area loads is read next. It could wait until the whole load was over, and the music could stop on a slow drive.
- The earlier saves in the menu (About, "At the next start"): after your computer's clock was set back, the newest copy is the first in the list, and each choice gives back the state it stands for.
- The earlier saves in the menu: saves made a few seconds apart, one after another, become choices of their own. All of them were one choice, the state before the first.
- An earlier state of a save is given back whole. A file of it could come from an older copy or be left out.
- The launcher's download line and building time are wholly in German, French, Spanish and Italian. The time left was in English.
- The launcher calls a disc image damaged only when it is. A full drive or a folder that can't be written to is named for what it is.
- Windows: a download or update in the launcher that breaks off goes on where it stopped. It began again from the start.
- The launcher finishes an update that was cut off (a power cut, say) the next time you start it, and its leftover folder of over 1 GB is removed. A "Play ..." file to start is always there.
- The launcher's Update button finishes. 0.21.0 and 0.21.1 still stay at "Unpacking and installing..." when updating to this version, though it is in place by then: end the launcher (on Windows with Task Manager, or restart the computer) and start it again.
- The launcher waits longer for an antivirus that is still reading the game it has just built, and tries once more when one is in the way, where the build used to fail.
- The launcher says so when its folder is on a drive that was taken out during a build, or when the drive with the temporary files is the full one.
- Linux, Steam Deck, Mac and Android: on a device busy with other programs the game's work goes first, as it already did on Windows. On Android the system is also told how much time the game's pictures need, so that it gives them fast enough processor cores.
- Building leaves less on the disk: the recompiled code goes once the game is built (not on a Mac), and on Linux no second copy of it stays in your home folder.
- "Room on the disk" in the launcher also shows the download itself and what updates that didn't finish left beside it, which can be removed there.
- The launcher's line on which file to choose is in German, French, Spanish and Italian too.
- The first picture comes about a second sooner: the game no longer spends half a second of every start measuring the processor's speed, and its memory for the graphics card is made while it goes on.
- The game takes about 400 MB less memory where the graphics card has 8 GB or more.
- Windows: the game starts a little sooner.
- Windows: the launcher finds a disc's files in a very deep folder, on a network drive too.
- Windows: when another program has several saves in use, the message names them. Of more than three it names two and says how many more there are. A save in a very deep folder is waited for too.
- Windows: a disc image can be unpacked into a very deep folder (paths of more than 260 characters). It was refused.
- Windows: the game no longer keeps one core of the processor busy as long as it runs, so a laptop stays cooler and its battery lasts longer.
- Windows: a file with half a character in its name (rare) no longer ends the program when it lies beside the game's files.
- Linux: building the game takes less time and much less room. The game is built again once after this update.
- Linux, Mac, iPad and Android: waiting for the next frame takes less of the processor.
- Mac, iPad and iPhone: textures seen from far away have the detail the game asks for, and FSR 3's sharper textures work. Metal ignored both.
- Android: a phone that goes off or restarts just after the game was built or copied no longer leaves half a game that counts as ready. The app sees that it isn't whole and offers to build it.
- Android: when memory is short and Android ends a part of the build, that part is started again, up to twice, instead of the whole build stopping. After that the app says that memory ran out.
- Android: a build that was cut off while the compiler was being unpacked is told of when you next open the app.
- Android: Play pressed right after leaving the game waits until it has ended. The new game could be closed together with the last one.
- Android: plain messages, with what to do, when the game has to be built first, when an SD card or USB drive is taken out during a copy, and when the phone doesn't give the app its storage. In that case the app asked for the game again; it now says that your game is still there.
- Android: a saves file that was cut off while it was copied is always refused, and your saves stay as they are. One cut exactly between two files was taken for whole, and the saves after the cut were gone from the game.
- RecompLauncher shows a whole disc image that matches Redump's record of the USA disc as verified.
- A `gamecontrollerdb.txt` saved in Windows' Notepad is read in full. One saved as "Unicode" gave no layouts, one saved as "UTF-8 with BOM" lost its first.
- The screen may turn off, as in other programs, once the game has been paused and untouched for a minute: its menu is open. The game kept it lit, on a phone until the battery was empty. The game and its sound wait where they were.
- Android: the phone's screen is asked for the rate of the game's pictures where the frame rate is the game's own, 60 or held to a limit of yours. A 90 Hz screen can then show each for the same time, and one at 120 Hz needn't refresh twice for each.
- Android: while the phone's battery saver is on, or Android's battery mode is chosen for this game, no more than 60 pictures a second are shown, whatever the frame rate setting says. The menu says so.

## [0.21.1] - 2026-12-25

- Windows: a save that another program (a virus scanner, a cloud folder, a backup) has open is no longer taken for lost or damaged. The game waits up to two seconds for it. If it stays in use, a message on the screen says so, and the save isn't written over or deleted until the game has read it.
- Android: the game stays in landscape, either way up. Held upright, it turned with the phone and was a strip across the middle of the screen.
- Android: after a call or a look at another app the game goes on where it was. Its clocks and sounds had run on meanwhile, and the controller went on rumbling.
- Android and iPad: changes made in the settings menu are kept when you leave the app with the menu open and the system ends it.
- Android: when the game is closed it gets up to five seconds to finish what it is writing. After one second a save or the settings still being written could be cut off.
- Linux: the launcher builds the game properly where it was started from another program's AppImage or in a shell with a developer's compiler settings (NixOS, say), and says plainly when the system's security rules (SELinux, AppArmor) refuse a program. On Bazzite and Silverblue its advice on Vulkan drivers names the right command.
- Messages about other releases of the disc say plainly that they aren't officially supported.

## [0.21.0] - 2026-12-25

- The launcher is new (40): the big files can go to another folder or drive, split disc images are joined, the window speaks German, French, Spanish and Italian, and a stopped download goes on where it was. The first start after this update compiles the game once in full.
- Saves: an earlier state of a save can be put back from the settings menu (Game, "Saves"), from the history kept beside it; it happens at the next start, and the save as it is now is kept too.
- Saves: a copy for the save history that a power cut left unfinished is no longer lost when it can't be published at once.
- Android: "Back up saves" and "Restore saves" in the app write the saves to a zip where you choose, and read one.
- Android: a build goes on while you use another app or the screen is off, says when it is done, can be stopped, and goes on where it was; after an update of the app only what changed is compiled. A compiler Android ends for want of memory is run again alone.
- Android: the free space a copy or a build needs is checked before it begins; files from cloud folders are waited for, and one that comes through cut short is named; the app says why the game ended, which Vulkan version the device has, and has an icon.
- Disc input: what is wrong with a disc is said in the launcher's other languages too, and two extracted discs in one folder are both named.
- Windows: the game opens files deeper than 260 characters where Windows' long paths are on.
- Pause: the game can pause by itself when you leave its window or controller 1 goes away (Game page, off by default), and pauses when the computer has slept (on by default).
- Controllers: Back and Start together open the settings menu without the game seeing either press; Start or Back alone reaches the game up to 0.15 seconds later than before.
- Controls: a key or button tapped between two frames on a slow computer is no longer missed.
- Controllers (Linux): the log says when a controller is there but the account may not read it, and what allows it.
- Graphics: a second graphics card can be chosen in the settings menu (Display, from the next start).
- Graphics: with too little graphics memory the render resolution goes down, or the option that needs it is turned off, and the menu says which and why; it ended the game in places.
- Graphics: a graphics card that doesn't answer for 30 seconds ends the game with a message that names the driver and other programs' overlays, instead of a frozen window for ever.
- Graphics: the pipeline cache is checked before the driver reads it, kept for each graphics card, and written only when it changed.
- Graphics: the picture's edge is exact at every window size; FSR 1 and FSR 3 stay in the picture's own values, without fringes at its borders.
- Graphics: surfaces that ask for a depth offset get it in every case; the offset was undefined after some draws and could flicker.
- Graphics (NVIDIA on Windows): the game no longer ends with a driver's crash when it is closed a few seconds after it was started.
- Start: when a start never showed a picture, the next one leaves other programs' Vulkan overlays out; `QILIN_VULKAN_LAYERS=off` does so always and `=on` never.
- Start: the note about the settings key shows at the first start only.
- Screenshots: F12, or the button on the Display page, saves the picture to `screenshots` in the data folder.
- Settings: "Open the data folder" and "Copy details for a report" on the Game page.
- Settings: changes are written without holding up the game, not written when nothing changed, and an edit made by hand while the game runs is kept beside the file.
- Settings: "Sound output" and "Sound device" no longer say "from the next start": they work at once.
- Sound: the sound kept ready follows the device's own needs, grows by itself when the device runs dry and comes down again, and comes back in without a click.
- Quitting: Ctrl+C, closing the console window, and the computer shutting down end the game as its close button does, with everything written.
- Quitting (Windows): signing out, restarting or shutting down while the game runs waits for its save and settings to be written, up to five seconds.
- Saves: a save or a settings file marked read-only (copied from a disc, an archive or another PC) can be written again; every later save failed.
- Graphics: a card whose memory another program has filled gets three seconds to take a frame's work before the game gives up; it ended at the first refusal.
- Memory: when the computer has no memory for the game for a moment it waits up to two seconds for some, and says so in a window if none comes.
- Screenshots: a full disk leaves no half-written picture, and the game goes on when the system can't start the thread that writes them.
- Errors: a stop in the game or its driver, too little memory and a failed thread are said in a window with the reason, and files being written are finished first.
- Display: brightness, contrast, gamma and saturation, and a colour blindness aid that moves apart the colours that are easily confused. Everything is as before until you change it.
- Display: the screen the game is on can be chosen in the settings menu, where there is more than one; and the size of the menu's own text.
- Frame rate: a limit of your own (30 to 1000) with the display's rate and Unlimited; and, off by default, full screen at a multiple of 60 Hz for the 60 frame rates.
- Sound: mono, a balance between the two sides, and how much sound is kept ready ("Sound latency").
- Controllers: "Try it" beside the rumble's strength.
- Graphics: with low latency on, the game waits for each frame to reach the screen where the graphics card can tell, so none queue behind it; `QILIN_NO_PRESENT_WAIT=1` turns that off.
- Graphics: when the graphics card chosen isn't the one that draws, the menu says why; the log says in plain words when there is no graphics driver and the processor draws, slowly.
- Settings: a settings file that a power cut left empty or full of zeros is replaced by the last good one, and the damaged one kept beside it.
- Settings: a second damaged settings file is kept beside the first one's copy (`wildhorserescue.ini.damaged.1` and on), and so is the copy of a file with lines that couldn't be read (`.bak`, `.bak.1`): the newer one replaced the older.
- A crash waits for the settings being written as for a save, two seconds at most for both, and can no longer hang there.
- Pause: the pause after the computer has slept works on Linux too.
- Disc input: the list of files to choose from shows the first part of a split image (`.001`).
- Building the game: the size of a jump table is read from the jump behind its comparison, and a function listed for the game right behind such a table is no longer missed.
- Downloads: the instructions cover the Steam Deck, drives formatted as FAT, and Windows 11's Smart App Control.
- Log: the computer, the driver's version and the settings that aren't the defaults; and, when the game draws nothing for 15 seconds, what each of its threads waits for.
- Recompiler: `cpuid`, `leave`, `xlat` and `cmpxchg8b` count as writing their registers, and a few x87 results (the sign of zero, NaN in `fprem`, tiny numbers in `fxam`) are the processor's own. The game is built again once.
- Building from source: `tools/build-wildhorse.sh` compiles as many files at once as the memory holds.
- Frame rate: above 60 Hz the game now runs at the display's rate. It held itself to 60 frames a second whatever the setting (so at 120 or 144 Hz frames were shown twice); "Original" and "60" keep the 60 limit. Button holds (held and released times) count by the time that passed, not a 60th of a second a frame, so at 120 Hz and above they no longer reach their thresholds early. The performance overlay shows the game's step.
- Testing: qilin_run takes `--refresh HZ`, `--dump-ms MS` and `--until-ms MS` for headless and virtual-time runs at other refresh rates, logs each scripted press with its frame and time, takes `ms:` times in `QILIN_POKE` and `QILIN_DUMP_RAM` (several dumps), and `QILIN_WATCH` names the game function that writes a word; `QILIN_DUMP_RAM` no longer stops the run (it wrote 4 GB). `tools/tests/routes.py` runs the yard, a trail and The Races at several rates and picture shapes.
- Sound: no clicks when the volume changes, when the game is muted in the background or when the settings menu opens; room reverb changes and switches off smoothly; 3D sounds no longer click as they move around you or when they start, and a restarted sound no longer replays the end of the last one; sound devices running at high sample rates no longer crackle. Time: after the PC sleeps the game no longer jumps ahead, and the console's clock uses your time zone with its daylight-saving rules, so save dates are right all year.
- Renderer: a covered or hidden window no longer slows the game to a crawl; a screen changing mode, another program going full screen, moving the window to another monitor or switching HDR on no longer end the game; running out of graphics memory falls back to slower memory instead of stopping; a damaged pipeline cache or library no longer crashes the driver at every start, and the library survives a crash; new pipelines are made on several threads; captures and CPU frame reads see the latest picture; MoltenVK gets only what it supports. Direct3D: textures not drawn lately are freed (memory no longer grows for the whole session), texture pack replacements keep the game's mip range and their decoded copies are bounded, the HUD's placement of arena draws is right, CPU writes to a relocked frame buffer are kept, drawn surfaces are hashed far less often, the vblank clock leaves out the PC's sleep, the sound device and layout change at once, and auto resolution is right with Stretch.
- Saves are now safer. They are synced to the disk after each save. When the disk is full, the old save is kept whole and the game's own "disk full" message appears; previously the save was left empty. Files that antivirus or cloud sync hold for a moment no longer make saves fail. The five-copy save history no longer fills up with copies of the same save, and it recovers a copy cut short by a crash. After a crash, the report says which part of the game it was in, and pending saves are finished first. The window comes back where you left it. The mouse pointer hides while you play. Alt+keypad Enter toggles full screen. On Android, Back opens the menu instead of quitting. Controllers keep rumbling past a minute, stop rumbling if the game stops on an error, and can be added with your own gamecontrollerdb.txt. The press that closes the menu no longer also reaches the game. The settings menu works with a controller alone (B closes it, L1/R1 change page), scales to narrow and high-DPI windows, is easier to read, and can reset each page to its defaults. The menu also keeps drawing after you move the window to a monitor with a different colour format. The settings file accepts ';' comments.
- Sound: the mixer runs above the game's threads, so a busy PC no longer starves the sound device (crackles) or holds the game's sound calls behind a mixer that was waiting for the processor. Direct3D: the polygon offset the game can set through its own render states (slope scale, offset and the point, wireframe and solid enables) is drawn, not only the z-bias, so surfaces lifted off another no longer fight with it; flat shading and texture-coordinate wrapping, still not drawn, are reported in the log when a draw uses them.
- Loading: while one of the game's threads waits for a file read, its other threads (the movie and sound streaming, the drawing) go on running, as on the console, instead of all waiting for the disk. Sound: a sound device being opened again (after it was unplugged, or the sound service stopped) no longer holds up the game's sound calls. Texture packs: the pack folder is read in the background, so a large pack no longer stalls a frame at the start or on a reload.
- Loading and saving: a second file call made while another thread is reading (two loading threads, or the sound streaming beside a scene load) waits for it without holding up the game's other threads, and a save's write no longer stops them either. Sound: choosing another sound device or speaker layout in the settings menu no longer holds up the game's sound calls (or the menu) while the device opens. Texture packs: quitting or reloading while a large pack folder is still being read no longer waits for the whole folder.
- Disc input: split disc images (NAME.1.iso, NAME.001) are read whichever part you choose, and a missing part is named; archives, compressed images, other consoles' discs and a PC drive's video-only copy are named for what they are, with what to do; a copy cut short says how much of it is there. Extraction checks the room and path lengths first, writes default.xbe last so a stopped extraction isn't mistaken for a whole disc, cleans up after stopped extractions and retries when a virus scanner holds a file. Choosing a folder inside the extracted disc points at the right one. The source build scripts take a disc image or default.xbe, refuse mistyped options, give identify's own reason, cope with a trailing backslash, a moved project folder and git's ownership check. The Android app can import a disc image, compiles several files at once, keeps the screen on while it works, finds the disc one folder down, and says what was wrong with a disc or a full device. The recompiler lifts faster, and float-to-integer conversions in the game's code no longer call into the C library.
- Loading: the hard disk's settings area and a cache partition's format no longer hold up the game's other threads while the disk works, and a format that can't remove an old file (one another program holds) now fails and says which file, instead of reporting an empty partition with the file still in it. Diagnostics: the long-frame log says how often file calls waited for the I/O lock and for the processor, and the run ends with those totals and how the game's asynchronous reads are completed.

## [0.20.2] - 2026-12-21

- Expand Xbox disc inputs and graphics settings.
- Redact local profile paths in crash reports and GPU captures.

## [0.20.1] - 2026-12-18

- Sound: after the program stands still (a sleep, a debugger, a long hitch) the mixer takes up where it was, with at most a second caught up, instead of mixing the whole time away in one burst and pushing the game's sound clock ahead; the APU's sample counter is read under the mixer's lock
- Sound: Play with DSBPLAY_FROMSTART goes back to the start of the buffer's play region, not its first byte; SetMixBinVolumes on a buffer on the default speakers (front left and right) changes their volumes (they were dropped and the sound played on at full level), and GetVoiceProperties reports an explicitly empty mix bin list as empty
- Sound: play-cursor notifications fire only at positions the cursor went over: not those past a play region's end when the voice stops there, nor those outside a loop region at every loop
- Sound: SetBufferData pointing inside a buffer's own memory (a Lock pointer) keeps that memory, which was handed to the next buffer created and zeroed under the first one's sound
- Sound: with no sound device the log says "no sound device (muted)", not 5.1 or stereo; a WAV capture says it is stereo
- Kernel: MoveFile (FileRenameInformation) renames and replaces files on the hard disk, as the game's file cache does when it moves `tempcopy.___` into place (it stopped the game); renames to another drive, into the same folder's child, over an open file or without DELETE access get NT's statuses
- Kernel: the time zone is the computer's (the Xbox's settings' bias, so save times show in local time; UTC in virtual time)
- Kernel: a thread preempted by a higher-priority one goes back to the front of its queue with the rest of its quantum, as NT does (it went to the back with a fresh one)
- Kernel: NtFreeVirtualMemory away from an allocation's base gives STATUS_FREE_VM_NOT_AT_BASE, and releases a region given the size first asked for (rounded to pages); NtQueryVirtualMemory reports the page at 0 as free, not part of the game's image; MmCreateKernelStack's top is page-aligned for a size that isn't whole pages
- Kernel: user-mode alertable waits pushed with other bytes above the processor mode stay alertable (their APCs were held to the wait's end); NtQuerySymbolicLinkObject gives STATUS_BUFFER_TOO_SMALL for a short buffer and STATUS_OBJECT_TYPE_MISMATCH for another object's handle; RtlAnsiStringToUnicodeString sets the length needed when the buffer is short
- Controller: a stick or trigger read as a button lets go a little below where it pressed (no flicker held at the threshold)
- wildhorserescue.ini: a `[controller]` line swaps buttons as the menu does, so `a = b` alone no longer leaves one button unbound and another pressing two controls; `anisotropy` takes only 1, 2, 4, 8 or 16, as the menu offers
- `qilin identify` finds the disc's folders beside a file of the same name in another case (Linux and macOS); `qilin anchors` writes a pattern whose address follows every byte with its trailing `|`; a kernel thunk table with no end is refused (tested)
- Android: "Save troubleshooting log" saves the game's own log (now written to the data folder, with the run before's) as well as the build's; an imported disc is identified from its default.xbe before the whole of it is copied; the processor is told from the installed app's libraries, not the Java runtime's `os.arch`
- Linux and macOS READMEs name F3 (the frame times)
- Scripts: `Play Wild Horse Rescue.bat` needs Git only for `-Pull`, finds a Visual Studio with the C++ compiler and uses Visual Studio 2026's generator when that's the one; `Analyse game.bat` starts when its remembered path file is empty and remembers a relative `-Game` as a full path; the packaging no longer ships an empty README when its template is missing; `xdk_ret_bytes.py` reads Windows PowerShell's UTF-16 output and refuses an empty symbol list instead of writing an empty table; `verify_decoder.py` fails on an empty listing; `difftest.py --test` fails when no lifted function matches
- Tests: the qilin tool's tests check its exit status as well as its output (a command that printed its summary and then failed passed); the PowerShell syntax test runs Windows PowerShell 5.1, as players do, where it's installed
- CI: the Android emulator action is pinned to a commit; the Linux kit's CMake from PyPI is checked against its wheels' SHA-256s; the macOS and iOS jobs run on the release's runner (macOS 26) on every push, not only for a tag
- Tests: `qilin_menu_preview`'s ctest run draws and presents in a hidden window (`--hidden`), so running the tests never puts a window on the desktop or takes the focus
- Scripts: `tools/build-wildhorse.sh` and the packaging and check scripts clear `CDPATH`, so with it set a relative `cd` no longer goes to a folder of that name elsewhere or prints the folder into a path (`$(cd ... && pwd)` held it twice); a new test, `qilin_shell_syntax_test`, parses every shell script with sh and bash (bash alone for bash scripts)
- Kernel: a thread suspended while waiting takes nothing it waits on (a sync event set meanwhile went to it and was lost to the other waiters); it gets it when resumed
- Android build: `build-android-apk.sh` takes SDL from a local checkout when CMake was given one (`FETCHCONTENT_SOURCE_DIR_SDL3`), as the licence step already did; `tools/fsr3_sdk.py` downloads DXC again when its extraction was cut short instead of using it broken
- Kernel: NtYieldExecution (SwitchToThread) gives way to a ready thread of lower priority too, as the console's does: a thread spinning on it for such a thread's work was told "no yield" each time and the work never ran
- Kernel: an alertable wait on an object that is already signalled returns it, with a queued APC left for the next alertable wait, as NT's waits do (it returned WAIT_IO_COMPLETION)
- Kernel: NtQueryDirectoryFile refuses a buffer too small for an entry before resetting its event or queuing its APC, and on a short buffer gives the name's length as written; RtlTimeToTimeFields reads a time before 1601 (an unset or damaged FILETIME) as 1601-01-01 instead of stopping the game
- `Analyse game.bat`: works from a network share; needs Git only for `-Pull`; finds a Visual Studio with the C++ compiler (and says to add it when the one installed has none) and uses Visual Studio 2026's generator when that's the one; cancelling the file picker ends quietly; `-AnyBuild` analyses another release (it stopped at the first step with exit code 4, now said plainly)
- CI: the Android workflow's token is read-only except in the release job, a release tag must match CMakeLists.txt's version as in the other downloads, and the Gradle cache follows the Gradle version; ctest runs of one named test fail when no test matches; the x87 transcendental check fails on a driver that stops early; verify_decoder.py picks the newest LLVM by number
- **The launcher no longer rebuilds the game at every start** (Windows and Linux downloads): `game.txt`'s list of old files to tidy away named `work/built-with.txt`, the launcher's own record of the build, so it was deleted before being checked
- Sound: play-cursor notifications follow Stop, Play and SetCurrentPosition made between mix blocks: a Stop signalled every position past the cursor (not just the stop's), a jump every position between, and the first block after a Play none at all
- Sound: the 60 ms cushion ahead of the sound device is put back when the game's sound starts and after the settings menu closes, so the first sounds after it don't crackle
- Sound: SetNotificationPositions on a playing buffer gets the original's DSERR_INVALIDCALL instead of stopping the game; GetVoiceProperties reads a pitch past the mixer's range at its end, not wrapped
- Two sound devices with the same name (two of the same headset) are listed apart in the settings menu ("Name", "Name (2)") and either can be chosen; only the first could be
- `qilin_menu_preview --data-dir` takes a folder named outside the Windows code page
- `qilin_run` refuses options that would be ignored or replaced without a word: `--press ""` (an empty script), an option given twice, two scripts for one controller port, `--frames 0` and `--dump-every` without `--dump-frames`
- `aspect` in wildhorserescue.ini outside 4:3 to 4:1 is named in the log and left at its default, as the file's comment says (1:1 was read, shown in the menu and drawn at 4:3)
- A texture pack picture larger than the graphics card makes (over 4096 pixels on a Raspberry Pi 4) is said in the log once and the game's own texture drawn, instead of the game stopping with a Vulkan error
- Wayland: a window larger than the graphics card's largest picture no longer makes the swapchain again every frame (a stutter at such sizes)
- F11 and Alt+Enter switch full screen with the settings menu open, as its Full screen entry says (the menu took the keys and nothing happened)
- The menu's Full screen box saves full screen only when the switch worked; a refused switch is said in the log instead of being kept for the next start
- Rumble comes back after the game's window is in front again, after the settings menu closes and after it's turned on again in the menu, as the game left it (the motors stayed off until the game happened to change them)
- Temporary files left in the data folder by a crash or a power cut in the middle of writing the settings or the pipeline cache are removed at the next start
- The Controls page shows keys as the keyboard's layout names them (on an AZERTY keyboard the key labelled Z shows as Z, not W); the settings file keeps the same names as before
- A shader setup the renderer can't build (combiner output mappings 5 and 7, an alpha test function outside D3D's) stops with a message naming it instead of an unexplained exception
- FSR 3: a start of its upscaler that failed for lack of memory is taken up again next time without writing through an unmapped buffer (a crash) or leaking a sampler each try
- LoadVertexShader loads a program at the slot it's given (it took the slot number for a word offset), and a slot near the 32-bit limit can no longer wrap past the bounds check
- The CPU's copies of the frame buffer check the buffer lies inside the game's memory, as the other surface copies do
- NtOpenSymbolicLinkObject finds a drive letter named under ObDosDevicesDirectory() ("D:" with its root), as NtOpenFile does
- A request for 0 bytes of contiguous memory no longer logs an out-of-memory line
- A settings file that is there but can't be read (another user's, held by another program, a cloud copy not yet downloaded) is no longer replaced with the defaults when the menu closes: the menu says the changes weren't saved, and the file keeps every setting it had
- A settings file with a line that can't be read (a hand edit such as `vsync = of`) is kept as `wildhorserescue.ini.bak` before the menu writes it again without that line
- A settings file saved as UTF-16 (Notepad's "Unicode") or with old Mac line ends is read, instead of every line being ignored
- `qilin identify --allow-disc-image` on a folder holding the right disc image says to choose that image (the Windows launcher takes it), instead of sending the player off to extract it with another tool
- `qilin identify` and `qilin info --json` always write valid JSON: a name that isn't UTF-8 (a Linux file name in another encoding, a damaged XBE header's) has U+FFFD in its place, so the launcher can read the answer
- `qilin lift --out` to a place that can't be a folder says so (it said "internal error"), and a generated file or `insns -o` listing cut short by a full disk is an error instead of a later compiler failure
- `qilin identify` reports the first wrong argument (a mistyped option was reported as the folder after it), and `qilin --help` lists the exit codes
- "Play Wild Horse Rescue.bat" starts the game when the project's folder has [ or ] in its path (Windows PowerShell took the game's log files and folder for wildcards: the build finished and the game never started)
- Building from a clone on Windows checks that the chosen folder holds the whole disc (default.xbe, Packages and Video) before the long build, stops if any of the game's functions didn't recompile (as the Linux and macOS script does) instead of building a game that stops when one is reached, and remembers the disc folder as soon as it's chosen, so a failed build doesn't ask for it again
- tools/build-wildhorse.sh finds default.xbe, Packages and Video whatever their case (an extraction may write DEFAULT.XBE), and when qilin can't read default.xbe it shows why instead of calling it another release
- The macOS app asks for macOS 14.5 or later, which it needs for Apple's compiler (it opened on 13.3 and failed at the build)
- macOS, Linux and Android: the game's threads get a 16 MB stack, as on Windows (they had the system's default: 512 KB on macOS, about 1 MB on Android, which the game's deepest calls can outgrow and crash on)
- Linux and macOS: a crash from a stack overflow is now said in run-errors.log (the crash handler runs on a stack of its own), as on Windows
- A stop the port reports (a part of the game it doesn't do yet) first finishes writing the files the game wrote and the save history's copies, so a save the game had just begun rewriting isn't lost with its backup
- A save that can't be written because the disk is full is reported to the game as a full disk, not as "access denied"
- File reads and writes given a semaphore, mutant or thread handle for their event are refused as the Xbox kernel refuses them (STATUS_OBJECT_TYPE_MISMATCH), instead of resetting and signalling that object as if it were an event
- XcSHAUpdate and XcHMAC (the game's save signatures) hash the game's memory where it is, and a length past the end of the address space stops with a message naming it instead of an out-of-memory exception
- Docs: README says the game plays on Android too, counts four test programs (and docs/runtime.md lists `x87`), and gives qilin's exit codes; docs/platforms.md's table of `qilin identify` answers matches the code (the release picked by its SHA-256, a changed `default.xbe`, the European release, an unknown `--build`) and names the runner release tags use

## [0.20.0] - 2026-12-17

- `qilin identify` names the release with `build.hpp`'s `select_build`: the USA build by its `default.xbe`'s SHA-256 (it went by the title ID and timestamp, leaving a changed `default.xbe` to `qilin_run`); a Europe disc as an unchecked release, with its SHA-256, timestamp, title ID and regions, and that it can't be built yet (exit 3); the USA certificate on another SHA-256 as changed or damaged. Its JSON adds `"build"` and `"checked"`. `qilin_run` runs the `default.xbe` the game was lifted from (the lift records its SHA-256 in `gen/build.cpp`, `kBuildSha256`), not only the USA one.
- Licences: XbSymbolDatabase is compiled into the download's `qilin` now. Its library is MIT, but its signature database files are marked ODbL-1.0, whose text upstream doesn't ship: `third_party/xbsymboldatabase/ODbL-1.0.txt` is added, and every download carries `LICENSES/XbSymbolDatabase` with `LICENSE.txt`, `ODbL-1.0.txt` and a README saying what is included (it said "None of its code is included"). The Windows, Linux and macOS checks and the Android packager look for them.
- README, "Your disc": the releases (USA supported, Europe unchecked), what identify says about each, what to report, and the shared save folder (same title ID; whether another release takes USA saves depends on its signature key).
- Groundwork for the European release: `build.hpp` describes each release (the USA build pinned by its SHA-256, Europe unchecked, known by its certificate), picked by hash, then title ID, region and timestamp. `qilin lift` runs XbSymbolDatabase's scan itself (now vendored in `third_party/xbsymboldatabase`) instead of reading the committed `xdk_symbols.inc`, finds every code address `game.hpp` records by its XDK symbol or a byte pattern (`recomp/src/anchors.inc`, made by the new `qilin anchors`), derives `.text`'s regions and the libraries' ranges from them, and writes what it found into `gen/build.cpp`, from which the runtime takes its XDK symbols, D3D's globals (the device pointer, render-state, texture-stage and stream tables) and the addresses it hooks. On the USA build every finding is checked against the recorded value; an unchecked build stops with what wasn't found and what the runtime still knows only by the USA addresses. `qilin xdk-symbols <game>` prints the scan. XGraphics' library range now ends at its section's end (`0x1A4508`, eight bytes of zero fill past `0x1A4500`).
- The intro no longer logs "frame 1241 took 9229 ms" and "frame 1788 took 3196 ms": those were its two movies, shown through the video overlay without a Swap, counted as one frame each. A movie's pictures are now frames of their own in the long-frame log (over 150 ms) and in `QILIN_PROFILE`.
- The window opens at three quarters of the screen's usable area each way (it opened at 90%: 2985x1289 on a 3440x1440 screen, nearly all of it).
- Movies keep their own 4:3 shape on a wide window, with bars at the sides, instead of being stretched across it (the letterboxed intro became about 3.6:1 on a 21:9 screen); the game's own pictures are still widened as before.
- The Windows download takes the Xbox disc image (.iso or .xiso) as well as the extracted folder: the launcher has the download's `qilin extract` unpack it once, into its data folder (`qilin identify --allow-disc-image`, as The Simpsons: Road Rage's)
- `qilin identify` names what a wrong choice is: an Xbox disc image is read for its default.xbe (another game or release named, the right one told to be extracted), and another game's message says whether it is an extracted disc or an image, with its version; another release's gives its ID. The README's new "Your disc" section says which disc works, what to choose and what the check says
- A settings file that can't be written (a full disk, the file held by a sync client or a virus scanner) is said on screen when the menu closes, not only on a console the launcher doesn't show, so the player knows the changes last only until the game closes
- Settings menu: "Quit the game" asks first ("Keep playing" is focused; Esc or the controller's cancel button keeps playing). It sits beside Close, where a controller press or a slip of the mouse lands, and used to quit at once, losing what the game hadn't saved
- A texture drawn from a picture the game rendered earlier (a render or depth target) can no longer be drawn from freed GPU memory: the renderer kept its texture bindings for a target after the target was given back and destroyed, and a new one that happened to get the same handle used them (wrong textures, or a crash with VK_ERROR_DEVICE_LOST)
- The settings menu and the frame-time overlay are no longer rewritten while the GPU still draws them: their buffers were a ring as long as the window's images (two with vsync on), not the three frames the renderer keeps in flight, which with vsync turned off and the GPU behind could garble the menu or crash
- A Vulkan failure that stops the game names the error (`VK_ERROR_DEVICE_LOST`, `VK_ERROR_OUT_OF_DEVICE_MEMORY`, ...) and says what to try (update the driver, lower the render resolution), not only a bare number such as -4
- With FSR 3 upscaling (Quality, Balanced, Performance), depth-offset decals such as projected shadows sit on their surfaces as at native resolution: the offset no longer grows by the upscale factor (up to twice in Performance mode)
- When the game asks for a disc file the game folder lacks, the log now says to extract the whole disc again (every file and folder, not only default.xbe), as the game shows only its disc-error screen
- RtlCopyString ends the copy with a NUL where the buffer has room, as the Xbox kernel does, so code that reads the copy as a C string no longer runs on into stale bytes
- run-errors.log no longer fills with disc reads that ran at an ordinary disk's speed: a read is logged as slow only past 3 ms plus its bytes' time at 50 MB/s
- On widescreen pictures the stable yard's "Talk" prompt stays in the right-hand column with the other prompts, its text inside its box, instead of being pulled towards the middle beside the stamina bar
- Alt+Enter switches full screen without also pressing Start (Return's default control)
- Closing the window while the settings menu is open keeps that visit's changes
- Starting once with --fullscreen no longer makes full screen the saved setting for every later start
- On widescreen pictures the minigames' menu keeps its buttons inside their frames and the description inside its panel, instead of tearing them apart
- With no sound device the log says so once instead of every second
- If the game's window can't be opened (no Vulkan 1.3 driver, a broken display) it says so and stops, instead of running on unseen with no way to close it
- A disc or data folder given as a relative path (or default.xbe started from its own folder) works: the game's open of the disc's root no longer fails
- A second copy of the game on the same data folder says the game is already running and stops, instead of the two writing over each other's saves and settings
- Binding a key on the Controls page takes it off a control it was written on by hand in another case ("space" and "Space")
- "Back to the defaults" on the Controls page cancels a key or button binding still waiting, instead of the next press landing on top of the defaults
- Fix "Analyse game.bat" failing, and asking for the game every time, when the project folder or the game's path contains [ or ]
- The launcher: a build that fails because the drive filled up says so, naming the drive and its free space (it said only "failed (exit code 1)", with "No space left on device" in build.log), and its text wraps only between words (a file type such as `.wbfs` was split as "(." and "wbfs").
- Windows: the data folder's `.lock` file is no longer left behind after the game closes. It is deleted when it is let go, by the game or by Windows however the game ends, as in Billy Hatcher; a player took the one left there for a sign the game hadn't closed properly.
- Android: every release now has an APK (`-android.apk`) that builds the game on the phone from your own disc, with no PC needed. It's signed with the same key every release, so updates install over it; the earlier preview APK must be uninstalled first. The game is now linked without OpenGL ES (it draws with Vulkan), which the phone's build was missing and couldn't finish without. CI builds the APK and runs its on-device toolchain (the recompiler, zig's compiler and the link with the runtime) in an Android emulator before each release.

## [0.19.6] - 2026-12-16

- Choose which controller button, trigger or stick direction presses each control in the settings menu's Controls page, saved in the new [controller] section of wildhorserescue.ini; Back to the defaults resets keys and buttons
- The build's version and platform are now the first line of every log and crash report
- Take controller and keyboard input in the settings menu every time it is opened, not only the first time
- Stop F3 from being bound to a game control: it always toggles the frame-time overlay, so each press also rewrote the settings file
- Keep controller rumble running for as long as the game asks, instead of stopping after 250 ms
- Read wildhorserescue.ini's sections, names and values whatever their case
- List every graphics device in the log by number, and tell the player what to do when the graphics fail to start or the command line is wrong
- Start Play sooner: the launcher remembers fingerprints of the game's files instead of reading them all again on every start
- Keep Windows builds going when an antivirus or the search indexer briefly holds a file, and start correctly from frontends that pass `\\?\` paths or extra arguments of their own
- Clear away folders left by an interrupted update at the next start, and replace the unpacked copy of a changed disc image instead of keeping both

## [0.19.5] - 2026-12-15

- Include the runtime and player-kit fixes integrated on main since the last release candidate.

## [0.19.3] - 2026-12-14

- Fix Windows launchers reporting a complete player kit as incomplete
- Handle long Windows launcher input and tool paths
- Fix Windows launcher reopening player kit files
- Keep the active Android game intact until its replacement is ready
- Recover Android on-device builds and serialize game imports
- Keep settings navigation in focus and consume picture preview presses
- Route Escape to active settings widgets and reset menu state between visits
- Track settings shortcuts in event order and honor binding deadlines
- Keep settings menus usable after resizing, reopening and controller changes
- Allocate enough sampled-image descriptors for the Vulkan settings menu
- Cancel queued texture dumps when their destination changes
- Preserve PNGs through failed replacement and report blocked texture dumps
- Bound texture dump memory while PNG writes are pending
- Keep texture-pack workers running after load or mip allocation failures
- Avoid a duplicate surface when loading RGBA textures
- Protect existing texture dumps and validate replacement PNGs
- Read saved disc paths consistently across launcher modes
- Validate RecompLauncher options and route disc inputs
- Preserve current launcher files during legacy cleanup
- Verify object cache files and compiler inputs
- Validate and preserve shared disc extraction caches
- Validate installed games against the actual input bytes
- Preserve installed games when launcher publication fails
- Handle long save names, invalid paths and temporary Windows locks
- Harden controller input and reduce frame timing overhead

## [0.19.2] - 2026-12-14

### Fixed

- Fixed Windows launchers reporting a complete player kit as incomplete when opening the icon object or another file with an extended-length path.

## [0.19.1] - 2026-12-13

### Added

- **AMD FSR 3** (FidelityFX Super Resolution 3.1.6, from AMD's FidelityFX SDK v2.4.0, MIT): temporal anti-aliasing and upscaling of the 3D scene, the HUD drawn whole after it (`antialiasing = fsr3`, `fsr3_mode = native | quality | balanced | performance`, and the settings menu's Anti-aliasing list; off by default), and frame generation (`fsr3_frame_generation = on`, in a window: a frame made between each two). The scene is drawn with AMD's sub-pixel jitter, and smaller in the upscaling modes (1.5, 1.7 or 2 times). Motion vectors come from Direct3D's own transforms: the depth buffer is reprojected by the fixed-function pipeline's view and projection (which also give the lens), and each 3D draw whose position constants (its world × view × projection) differ from last frame's at the same draw is drawn again into the motion image with both frames' (`host/scene_motion.hpp`, `nv2a::motion_vertex_program`, `gfx/fsr3/`). The shaders are AMD's HLSL compiled once with DXC by `tools/fsr3_sdk.py` (pinned files and SHA-256s; the `.inc` files are committed). See `docs/graphics.md`, "FSR 3".
- A test run, as GBTGhoulies and The Simpsons: Road Rage have it: if the data folder has `selftest.txt` when the game starts, its lines are played, each `SECONDS what`: `key NAME [held SECONDS]` holds a key (SDL's name, as in the settings file), `capture` is F9, `quit` ends the run. Seconds count from the first frame on the runtime's clock (so with `--virtual-time` the steps land the same way every run), leaving out the frames a capture spans. The file is renamed `selftest.ran` first, so it runs once, and the run gets a hard disk of its own (`selftest-disk` in the data folder, emptied each time), so it starts the same way every time and leaves the player's saves alone. It lets a build be tried on a player's machine without them playing it, and with `QILIN_PROFILE=1` it is the benchmark the sister projects measure with.
- Crash reports, from ApbArcade--QilinRecomp (Toy Commander's and Metropolis Street Racer's) and Ridge Racer 7: a crash in native code (not a fault in guest memory, which already stops the run naming the guest address) leaves a line on stderr, the launcher's `run.log`, before the system ends the program as it would have. On Windows it gives the exception's code, the module and the offset in it (`qilin_run.exe+0x…`, which the build's PDB turns into a function), the address an access violation read or wrote, and the thread; elsewhere the signal and the address. An exception nobody caught prints its message (a `std::terminate` handler). Every guest thread keeps 64 KB of its stack for that line, so a stack overflow is reported too: before, it ended the program with nothing said (`recomp/runtime/host/crash.cpp`).
- `QILIN_DRAW_STATS=1` also prints the game thread's CPU time per frame (its work, not its waits) every 300 frames, as GBTGhoulies has it.

### Fixed

- A run in a window that ends itself (`--frames`, a test run's `quit`) no longer hangs, not responding, with vsync on: it was torn down from the game's thread, and destroying the swapchain and the window waited on the host's first thread, which owns the window and was parked for the guest's processor. It now ends there (`d3d.cpp`, `stop_run`).
- A lost Vulkan device ends the run at once with its message, rather than hanging in exit's destructors (which wait on the render thread and the GPU).

## [0.19.0] - 2026-12-10

### Added

- Sound and controls options, as BillyHatcher--QilinRecomp has them: mute while another window has the focus (`mute_unfocused` in `[sound]`; the Game page), the rumble's strength (0–100%, `rumble_strength`) and a round dead zone for the sticks (0–50%, `stick_deadzone`; the rest of the travel stretched to the full range, 0 the default: the game's own only) on the Controls page. `qilin_platform_tests` checks the dead zone and the strength on a virtual pad, the settings tests the file.
- F1 → Display → HUD placement: Original or Custom, with horizontal and vertical insets of 0–25%, saved in `wildhorserescue.ini` (`hud_placement`, `hud_inset_x`, `hud_inset_y`), as The Simpsons: Road Rage has it. Custom moves the in-game HUD's corners (the yard's button prompts, text and boxes together), each corner's pieces together, to the insets asked for from the screen's edges (0: against them), at their own shape; messages in the middle third keep their places, and the menus, in their own 4:3 viewport, their layout. Checked headless at 64:27 with 10% insets: the yard's prompts move in from the right and top edges at their size, every menu frame is unchanged. It works at every aspect ratio and with the HUD at the edges, in the middle 4:3 or stretched (`hud::corner_placement`, `host/hud_placement.hpp`).

### Changed

- Launcher 16 (`tools/player-kit/launcher/`): the same launcher folder as every sister project, the union of their copies (Toy Commander's several games per download, Wii Play's Dolphin disc images, Road Rage's image extraction, shader preparation, disc library scan and crash report, Metropolis Street Racer's bounded file reads and safer program swaps, and the shared JSON, version and command parser tests). Each game-specific feature is a `game.txt` key, off by default, so nothing changes for this game's players beyond the shared fixes; ADOPTING.md lists the keys.
- Texture uploads convert paired ARGB and XRGB texels, copy linear ABGR rows in bulk and expand large P8 palettes once before their lookups.
- Swizzled texture uploads build Morton offsets incrementally. P8 textures resolve their palette during decoding, skipping a second pass over the RGBA buffer.
- Forward byte searches and comparisons (`REPNE SCASB` and `REPE CMPSB`) scan guest RAM in native page-bounded batches. The guest keeps the original cursor, count and flags at the first match, difference or end of the scan.
- **A render thread** (Windows and Linux; `QILIN_RENDER_THREAD=0` turns it off), from GBTGhoulies (its 0.51.0 and after): the renderer's Vulkan work (recording, submitting, waiting for the GPU, presenting) runs on a thread of its own, the game's thread translating its Direct3D calls and going on with the next frame, at most one ahead (`gfx::make_threaded`, `docs/graphics.md`). The menu's overlay draws a copy of each frame's ImGui draw lists. The renderer tests run again through it (`qilin_gfx_tests_threaded`). The yard script in virtual time (6,000 frames, every 300th dumped) gives byte-identical frames with and without it.
- Three submissions in flight to the GPU, not two (`QILIN_GPU_SLOTS=2` for two): in GBTGhoulies, with two the GPU idled between submits and uncapped frame times swung. `QILIN_GPU_STATS=1` adds the GPU's busy time a frame, by timestamps.
- The process runs at above-normal priority on Windows (`QILIN_PRIORITY=normal` keeps it normal), and the render thread above that, so a busy machine's other programs don't stall the game's threads.
- Calls into the runtime's replacements of the game's libraries find theirs in a small per-thread cache before the tree of them.
- Packed SSE arithmetic (`addps`, `subps`, `mulps`, `divps`, `minps`, `maxps`) is lifted to one host vector instruction on x86-64, where it was four scalar operations each tested for a NaN; a NaN in a lane still takes the scalar path, so every result's bits are as before (`qilin_tests` checks the two against each other over 200,000 operand sets, NaNs, infinities and denormals among them). ARM64 keeps the scalar path. Takes effect when the game is lifted again: lifted again with it, the yard script's dumped frames are byte-identical with the build before.
- A draw's state is translated again only when something it is made from has changed (`translate_state`, `StateInputs` in `host/d3d.cpp`, GBTGhoulies' design on this game's draw path): the vertex program chosen, the combiners and their uniforms, blending, depth, stencil, culling and the scissor are the draw before's when the state tables, the device's shader, light and viewport words, the stages' texture formats, the primitive, the vertex inputs and program memory are as they were. The textures are still bound at every draw and the vertex uniforms (and the HUD's placement) made. `QILIN_CHECK_STATE_CACHE=1` translates each such draw afresh too and reports any difference: none in 1.64 million draws checked over three runs (the yard script in virtual time, 6,000 frames: 57% of its draws kept; the same riding on to 8,400 frames: 49%; a mini-game in real time, 7,200 frames: 74%); the yard script's dumped frames are byte-identical with it.
- The rest of the draw path, from GBTGhoulies: a vertex program's words are gathered and hashed again only after a load changed program memory (they were at every draw), and program and constant loads are compared and copied whole; the vertex arena's runs are found through a flat open-addressing index before their map; an indexed draw's lowest and highest index are found eight at a time (SSE2, NEON); colours become floats by a table; the render thread's batch shares a run of draws' unchanged pixel uniforms and copies only the vertex uniforms each program reads.

### Fixed

- Full screen switched with F11 or Alt+Enter is remembered for the next start (it was saved only if the settings menu was closed afterwards), and controllers are the game's only while its window has the focus: with another window in front the pads read as idle and their motors rest. From The Simpsons: Road Rage and GBTGhoulies (their 39354e4 and 3228796).
- `CopyRects` with overlapping destination rectangles applies them in order: one copy command for all of them let the GPU write them in any order. From GBTGhoulies 0.50.1 (The Simpsons: Road Rage's cc8d00f).
- Vertex-arena sweeps under allocation pressure are bounded to one a frame (from GBTGhoulies 0.50.2): with the arena full, every draw that needed space scanned the whole cache, so a frame cost grew with the square of its draws. Freed space still waits for the GPU before reuse; draws without room use their normal fallback. `qilin_d3d_vertex_cache_tests` drives the real cache.

## [0.18.2] - 2026-12-08

### Fixed

- Keep compiler cache entries separate when source paths, compiler arguments, or environment overrides differ.
- Preserve complete launcher records during concurrent writes. Keep both streams when child output and errors share a log.
- Validate update names and sizes, honor cancellation before unpacking, and preserve files when a new launcher name is already in use.

## [0.18.1] - 2026-12-07

- Ported matching Road Rage runtime fixes for guest stack/TLS cleanup, abandoned mutexes, dispatcher errors, file access, and pitched color target coherence and aliases.
- Audio gains span short mix blocks, ADPCM rewrites refresh decoded samples, unchanged filter/rate conversions are reused, and stale speaker catch-ups are discarded without dropping capture frames.

### Changed

- Updated the project code and documentation notices to all rights reserved.

## [0.18.0] - 2026-12-04

### Added

- **Texture packs**, from The Simpsons: Road Rage (Ridge Racer 7's `texture_packs.*` class with Billy Hatcher's name hash), named as there: PNG files named `<width>x<height>_<hash>.png` in `textures/load` in the data folder (or folders in it) are drawn in their textures' place, at any size, mipmapped where the original is; `dump_textures` saves every texture drawn, so named, to `textures/dump`, once. The hash is of the texels, the texture's Format and Size words and its palette, a file format that stays the same everywhere. PNG files are read and written on a thread of their own, so a frame never waits for them (the original shows until its replacement is ready); Reload in the menu reads the folder again, and turning packs off puts the game's own textures back. 2D textures only, not cube, volume or linear ones, nor the game's render targets; a texture that keeps changing (a movie) isn't dumped frame by frame; a bad file is said in the log, never fatal. `wildhorserescue.ini`'s `texture_packs` (on) and `dump_textures` (off), on the menu's Display page (`docs/graphics.md`); on the iPad the `textures` folder is in the app's Documents data folder.
- **F9 captures for a bug report**, as in The Simpsons: Road Rage and GBTGhoulies: the next 12 frames as shown (the first four also at the render resolution), the draws in them with their details and the render targets they sample, the settings file as it was at F9 and the game's output so far (the files it goes to: the launcher's `run.log` and `run-errors.log`), packed into `captures/<date-time>.tar` in the data folder; a banner says where for six seconds and it is printed, the F1 help names F9, and F9 can no longer be bound to a control. `QILIN_CAPTURE=N` makes one from swap N in runs without a window. `gfx/capture.*` and its test in `qilin_gfx_tests` are Simpsons'; the settings and the output in the archive are new here.
- **The iPad (and iPhone), from a Mac: "Play on iPad" in the macOS download's app**, as Toy Commander has it. The app now carries an iOS kit (`Contents/Resources/ios-kit`: the runtime built for iPadOS and iOS 16 or later with SDL3 and MoltenVK v1.4.2 linked in statically, the runtime's headers, the flags for the lifted code, and Toy Commander's Xcode project), and with it the launcher offers to build the game for an iPad from the player's disc folder with Apple's Xcode, sign it with their Apple ID, install it and copy the disc folder into the app's Documents. The runtime's iPadOS side is all behind `QILIN_IOS`, the desktops unchanged: SDL's `main` and the game on a 16 MB stack of its own, guest threads on 16 MB stacks; MoltenVK given to volk (compiled with `VOLK_NAMESPACE`: volk and the Vulkan headers at `vulkan-sdk-1.4.363.0` are fetched for this build only) and a surface from SDL's Metal view; guest RAM as a Mach memory entry mapped at its three addresses, since an app has no shared memory object to map three times; the disc folder found in Documents, with a plain message when none or more than one is there; the data folder and the log in `Documents/qilin/wildhorserescue`, which the Files app shows; the game parked in the background (no GPU work is allowed there), its sound paused and the time away taken off its clocks; a stop shown in a message, at the next start where it happened on a thread that can't show one; the settings menu inside the safe area, without the full-screen switch. A controller is needed (no touch controls). CI's new `ios-kit` job builds the kit for a device and for the Simulator, builds the app from each with the kit's Xcode project, and runs it in an iPad Simulator in its self test (the no-game-data message, the guest's memory mapped at its three addresses, MoltenVK's device made by the game's renderer, 60 frames presented); `check-macos.sh` checks the kit inside the app. The iPad: `docs/platforms.md` ("The iPad"). Begun earlier and finished here: the earlier version waited for the foreground, and under the settings menu, with host sleeps on the drawing thread, which on this game would have kept the window's events from ever being read again (they are read by the host's first thread, which needs the guest's processor), and showed stops from threads that can't show a message.
- `qilin_run --dump-every N`: with `--dump-frames`, only every Nth frame is written (a long run's pictures without filling the disk). From The Simpsons: Road Rage.
- **A sound device setting** (the settings menu's Game page, `device` under `[sound]`): the playback device by name, or the system's default, which is followed when it changes. From the next start. From GBTGhoulies 0.43.0.

### Changed

- **x87 operations' common cases inlined**: `fadd`, `fsub`, `fmul`, `fdiv` and `fsqrt` have their usual cases (24-bit precision with 24-bit operands and a finite result; 53 or 64 bits with no NaN) always inlined and the rest out of line, with the same results; a bit test replaces `std::isfinite` (a call into the C runtime under MSVC); `fld32`, `fst32` and the other small helpers are always inlined; and `sin`, `cos` and `tan` remember their slow path's last 64 results per thread. MSVC had been calling them out of line at thousands of sites. From The Simpsons: Road Rage (5409be9, where its race's game thread took 30% fewer cycles). Here the yard's game thread took about 1% fewer (19.5 and 20.1 G cycles before, 19.4 and 19.9 G after, side by side; `fmul`, `fadd`, `fld32` and the division, 12% of the thread's samples, now inside the lifted code's), and `qilin_run.exe` grew from 16.2 to 17.9 MB; the frames are byte-identical.
- **The audio library is The Simpsons: Road Rage's**: the mix's saturation, limiter and resampler weights made cheaper, the resampler reading a window of decoded frames with no allocation a block, and the engine's own `exp`, `pow`, `log2` and `cos` (`audio_math.cpp`) in place of the C library's, so the sound is the same on every platform; a `--dump-audio` file whose writing fails says why and stops, the game playing on. The yard script's `--dump-audio` (6,300 frames) is sample-for-sample the same as before.
- **The renderer is The Simpsons: Road Rage's** (its rounds 5 to 10 of cheaper drawing, on the renderer this project gave it; `docs/graphics.md`, "The renderer"): texture descriptor sets kept across frames and the uniforms in a set of their own, the topology set at the draw, vertex planes (draws keep their vertex-buffer bindings: 5% of the yard's draws bind them), the vertex block compared and copied only where its program reads, the last pipeline and samplers found without a search, new pipelines built on a worker while the game runs (`QILIN_SYNC_PIPELINES=1` for the old way) and the pipeline cache saved on a thread of its own, one- and two-channel textures kept packed, texture decoding a row at a time, a present pass made for the picture's settings, and a present path that survives a lost surface, a stuck acquire and a suboptimal swapchain. `QILIN_DRAW_STATS=1` and `QILIN_GPU_STATS=1` print the draws' binds and the GPU's work. In the yard the renderer's own time fell from 3.1% of the game thread to 1.3% and the driver's from 4.6% to 3.2% (about 2% fewer cycles on the thread); the frames are byte-identical. The iPad's `park` is kept.
- **Textures and vertex runs are compared with guest memory only after the game could have written them** (The Simpsons: Road Rage's write tracking, with this build's addresses). Every one in use was compared once a frame. Now the game's own Direct3D calls say when that memory can change: texture and surface locks (they reach `D3D_BlockOnResource`: no lock site in the game passes the flag that skips it), the game's own waits before it writes a resource (`D3DResource_BlockUntilNotBusy`), vertex buffer locks, destroys, `D3DResource_Register` (an XPR bundle read into the memory) and `CopyRects`' CPU copies are write events, stamped on the 4 KB pages they cover, and a texture or vertex run is compared again only when its memory carries a newer stamp. Memory a destroyed resource had, memory locked by a thread that doesn't draw, and everything once a second thread draws are still compared once a frame. A texture locked and written again within a frame is now seen at once (it was compared once a frame only: GBTGhoulies' lock counting, finding A8). `QILIN_CHECK_TRACKING=1` compares everything as well and stops at a change the tracking missed; `QILIN_TRACE_LOCKS=1` logs each write event with the game's return addresses (`docs/graphics.md`, "What the CPU writes").
- **The fixed-function vertex program is built only when its key is new**: it was built, with its vector of instructions, for every draw and thrown away when the shader was known (7% of The Simpsons: Road Rage's game thread). From The Simpsons: Road Rage.
- **Indirect calls through a hash of the function table**: lifted code's indirect calls and jumps (the engine's virtual calls) looked their target up by a binary search of the 6,772 functions, about 13 dependent, badly predicted steps; `qilin lift` now also writes an open-addressed hash of the same entries into `table.cpp` (Fibonacci hashing, linear probing, at most half full), with `gen::lookup` and `gen::dispatch`, and `rt::call` and `is_lifted` use it too. From The Simpsons: Road Rage. A lift from before this change must be made again (`table.cpp` has no `gen::lookup`).
- **MMX operations as SSE2 or NEON instructions** (`rt::mmx`): one host vector instruction where there is one, the lane-by-lane versions kept as the definition (`rt::mmx::scalar`) and used on any other host; a test checks each vector form against its definition at the edges of every lane and on 200,000 random pairs. Microsoft's XMV decoder, which plays this game's movies, and WMADEC run on them. From The Simpsons: Road Rage (GBTGhoulies 0.43.0, where Bink ran three times as fast).
- **Decommitted pages are kept for the next commit** (up to 64 MB, with no access): a decommit handed the host's pages back and the next commit took fresh ones, each costing a fault and a zeroing when first touched, in the frame that loads a scene (GBTGhoulies measured 50 ms in one). With its host test. From The Simpsons: Road Rage (GBTGhoulies 0.43.0).
- **The kernel's priority boost**: a thread whose wait something satisfies runs at its base priority plus the signaller's increment (KeSetEvent's, 1 for NtSetEvent's, a critical section's hand-over and an I/O's completion, 1 for a mutant's), up to 15, and loses one step at the end of each quantum it runs; a ready thread of the same or (boosted) higher priority takes the processor at a quantum's end. A thread woken by another of its own priority ran only when that one's quantum ended. DirectSound's events don't boost (this build's increment wasn't read). From The Simpsons: Road Rage, where loading had run one read per quantum.
- **PNG frames are compressed, and can be written on a thread of their own**: the writer deflates (adaptive row filters, LZ77 with Huffman codes, a stored block where that saves nothing), so a `--dump-frames` frame is a fraction of its old size, and `write_png_later` / `finish_png_writes` write pictures on a worker thread in order (an F9 capture's frames). GBTGhoulies' 0.49.0 writer, as The Simpsons: Road Rage has it, with its test in `qilin_gfx_tests`.
- **The players' launcher is launcher 6** (copied from Toy Commander's): Play on iPad builds an app that asks for entitlements again without them when a free team can't sign them, and says what that may cost; this game's iPad app asks for none, so nothing changes for it.
- **Texture memory and frame read-back, as GBTGhoulies' renderer.** Textures' memory comes out of shared 16 MB blocks instead of one allocation from the driver each (GBTGhoulies measured 0.3 to 0.4 ms saved per new texture on Windows), and a frame read back for `--dump-frames` is copied out of cached host memory in one pass (a 3200x1440 frame took 2 s to read from write-combined memory on a GTX 1080 Ti). `Renderer::read_front_buffer_full` and the sampler's `min_level` (D3DTSS_MAXMIPLEVEL) come with the file. From GBTGhoulies 0.42 to 0.49.
- **CI and the download workflows are bounded and don't pile up**: every job has a time limit (90 minutes; a hung download or test held a runner for six hours), a newer push to a branch cancels the run under way for it (never a release tag's), `ci.yml` asks only for read access, and the downloads of LLVM-MinGW, MoltenVK and the licence files are retried like Zig's.
- **The build stops with a sentence on a 32-bit host**, and `QILIN_MSVC_MP` (default 6) caps how many lifted files Visual Studio compiles at once: an unbounded `/MP` took about a gigabyte per processor thread (The Simpsons: Road Rage's measurement). `tools/build-wildhorse.ps1` and `tools/analyse-game.ps1` are parsed as a test (`qilin_powershell_syntax_test`, MKDD's), so a syntax error in them is found by CI and not by a player.
- The differential test runs on Windows too, with a Clang that makes DLLs (`python -m ziglang c++` behind a `.bat` wrapper as `--cxx`): `resource` is optional, the library is a `.dll` built without `-fPIC`, the workers' thread stack fits Python on Windows, and `--build-jobs` caps the parallel compiles of the lifted code. The portable part of The Simpsons: Road Rage's c2ab060.
- **x87 constants read at lift time**: an x87 operand at a fixed address in a read-only section of the executable (the maths' constants in `.rdata`, 1,818 of them) is read by `qilin lift` and folded into the code, with its load and checks. The lifted code is 0.5% smaller (MSVC x64); frames identical. From The Simpsons: Road Rage.
- **Read-only data is mapped read-only**: the executable's preloaded sections that are neither writable nor code (`.rdata`, `DOLBY`), from which `qilin lift` folds constants, can't be written once loaded; a write there stops the run with `the game wrote to read-only data at <address>` instead of going on out of step (`docs/runtime.md`, Read-only data). From The Simpsons: Road Rage.
- **Lifted code keeps the guest's registers in locals across calls** (The Simpsons: Road Rage's rounds 3 and 5): the x87 stack lives in locals wherever its depth is known at lift time; a call or an exit stores only the registers written since the last one and the code after it loads only those read next; a direct call whose callee can't touch a register (or the x87 stack) leaves it in the caller's locals (`qilin lift` summarises what each function can reach, by proof); and `jbe`, `jl`, `jg` and the like compute their condition where the flags are made (`a < b`, not `sf != of`). fsincos and fptan of a NaN or an infinity push their NaN results, as the hardware does. The lifted code is 22% smaller (MSVC x64: 14.6 to 11.4 MB of code) and the yard's game thread took about a tenth fewer cycles (medians of runs side by side, frames 5,400 to 6,300: 20.3 G to 18.1 G); frames identical.
- **Small leaf functions run in their callers** (The Simpsons: Road Rage's): a function of at most 12 instructions with no calls and no x87 state is also lifted as an always-inlined copy that its direct callers run in place (380 of them, at 3,448 call sites), the return address still pushed and checked; `qilin lift --inline n` sets the size (0: none). The yard's game thread took about 3% fewer cycles (18.1 G to 17.6 G, medians of six runs); frames identical.
- **x87 tags kept relative to TOP, and esp computed after proven calls** (The Simpsons: Road Rage's): calls and returns in x87 code no longer rotate the tag word by a run-time amount, TOP and the tags are written back only when a push, a pop or a tag change happened since the last call, and after a direct call to a function whose effect on esp is proven (2,030 of them) esp is computed instead of read back. The lifted code is 6% smaller (11.4 to 10.7 MB, MSVC x64); no measurable speed change in the yard; frames identical.
- **x87 fast paths without needless tests, and memory displacements folded** (The Simpsons: Road Rage's 0.2.5 round): the four x87 operations skip the tests on operands the lifter proved narrow, convert float memory operands on the host and round through a float conversion; a register plus a small positive displacement is added in 64 bits, so the host folds it into the access; where that passes 4 GB, guest RAM's first 64 KB, mapped once more just past 4 GB, makes it land where the x86's wrapped sum does. Clang x86-64 builds pass byte and word register merges through an empty `asm` (its X86FixupBWInsts pass could zero a register's upper bits in `mov al, [eax...]`). The lifted code is 15% smaller again (10.7 to 9.1 MB) and the yard's game thread about 8% cheaper (17.6 G to 16.2 G). With the four entries above, the lifter work from The Simpsons: Road Rage takes the yard's game thread from 20.3 G cycles to 16.2 G (20% fewer), the lifted code from 14.7 MB to 9.1 MB and `qilin_run.exe` from 18.0 MB to 13.6 MB; frames identical.

### Fixed

- **The back buffer always drew with the device's depth buffer**, whatever depth surface the game set with it: a null one (no depth test, as the console has none to test against) or another surface was ignored. The renderer has taken a depth for the back buffer since GBTGhoulies' renderer fixes came over; this is the Direct3D half (`apply_target`). From The Simpsons: Road Rage (GBTGhoulies 0.49.0).
- **A pixel shader with no final combiner of its own had no fog and no specular sum.** This build's fog flush writes the default final combiner both without a pixel shader and when the shader has none (the device's +0x784 is 0: 0x1708E0 and 0x17094E test the handle at +0x780 and then that flag); only the first case was modelled. From The Simpsons: Road Rage (GBTGhoulies 0.49.0), with this build's offsets.
- **`D3DVSDT_FLOAT2H` read as seven floats**: the NV2A's "3W" format (type 2, size 7) is three floats, read as (x, y, 0, w). From The Simpsons: Road Rage (GBTGhoulies 0.49.0).
- **`FlushEx` with flags on a stream that wasn't playing**: flag 4 held it, and nothing then flushed it (silent for good); others flushed it. This build's original leaves a stream whose voice isn't running alone when flags are given (0x1A8C9E) and flushes it when none are; so does the runtime now. From GBTGhoulies 0.42.0, checked against this build's code.
- **The settings menu, once opened, could not be closed, nor the window** (found while porting to the iPad, by reading the code): the window's events are read by the host's first thread, which needs the guest's processor to run, and this game draws from another (the title's main thread), whose loop under the menu waited with host sleeps and so kept the processor: no key, button or close reached the menu again. Its pauses are now the guest's kind (`guest_pause` in `d3d.cpp`, the iPad's fix made the desktops' too), which hand the processor to the events' thread. The game's other threads run meanwhile, as they do between frames; its clocks still lose the time the menu was open.
- **Sound that stopped for good when the playback device went away** (headphones unplugged, a driver restarting, no device at the start): the output is opened again once a second while the game mixes, every SDL call is checked, and a device that stops taking samples for a second is treated the same way. Before, the first failure left the run silent until the game was started again. From GBTGhoulies 0.44.0 (`platform/audio_out.cpp`, now the same file as GBTGhoulies' and The Simpsons: Road Rage's).
- **A controller left rumbling**: rumble is now asked for 250 ms at a time and renewed while the game holds it (it was asked for 65 seconds, so a stall or a crash left the pad buzzing), and the motors are stopped when rumble is switched off in the settings, when the settings menu opens (the game is paused) and on every way out of the game. From GBTGhoulies 0.44.0.
- **A fifth controller ignored for the rest of the run**: one plugged in while all four ports were taken now takes the port of the next controller unplugged. From GBTGhoulies 0.46.0.
- **A settings file that could not be read was replaced with the defaults.** A `wildhorserescue.ini` that is there but can't be opened (locked by an editor or a backup, no permission) is now left as it is, with a message, and the run uses the defaults; only a missing file is written. A file an editor saved with a byte-order mark no longer fails on its first line. The settings and the Vulkan pipeline cache are written through a checked, flushed and synced temporary file that replaces the old one only when complete (`platform/file_store.cpp`), so a full disk, a crash or a power cut leaves the file that was there. From GBTGhoulies 0.44.0 and 0.46.0, in The Simpsons: Road Rage's form, with its `qilin_platform_tests` (file replacement, rumble, a fifth controller, sound through an outage).
- **Leaving the game without shutting the renderer down**: closing the window, the menu's Quit, `--frames` and a renderer that can't start ended the process with the Direct3D device never destroyed, so the pipeline cache was saved or not by chance and the window could go before its Vulkan surface. Every way out now stops the controllers' motors, joins the mixer and destroys the device first (`host::shutdown_player`). From GBTGhoulies 0.45.0 and 0.47.0, in The Simpsons: Road Rage's form.
- **A file name from the game could reach outside the disc or the data folder.** Only a `..` component was refused; one holding a `/`, a `:` (a drive, or an NTFS stream), a NUL, a run of dots or, on Windows, a device name (`CON`, `NUL`, `COM1`) was handed to the host as it was, so `bundles/../../x` left the game's folder. Such a name is now refused with STATUS_OBJECT_NAME_INVALID, as FATX and the disc's file system would never hold it. A host file whose name is outside Windows' code page no longer stops a directory listing or a disc look-up (the names are read as UTF-8, not through `path::string()`). From GBTGhoulies 0.49.0, with its tests.
- **Saves written without a check, and no way back from a bad one.** A write, a flush or a close that failed was reported to the game as success; now each is checked, the game is told (STATUS_ACCESS_DENIED), and a handle whose write failed fails every write, flush and its close after it. Before a file on the save partition (E:) is first truncated, written, resized or deleted through a handle, the copy there is kept in `save-history/partition1/<its path>/` beside the partitions (`1.bin` the newest of five), written through the checked replacement; if the copy can't be kept the change is refused and the save stays as it was. A format keeps its header only once the partition is emptied. Negative file offsets and information structures shorter than their class are refused instead of being passed to the host. From GBTGhoulies 0.44.0 to 0.46.0, in The Simpsons: Road Rage's form, with its tests.
- **A directory search whose mask matched nothing reported "no more files"** when the directory wasn't empty; it is "no such file" (what XAPI's FindFirstFile turns into ERROR_FILE_NOT_FOUND), as for an empty directory. From The Simpsons: Road Rage.
- **RtlNtStatusToDosError stopped the run on four statuses the kernel returns** for a call made wrongly (a buffer too short, a handle of another type, a mutant released by a thread that doesn't own it, a thread resumed past its limit): they are in its table now. From The Simpsons: Road Rage.
- **Kernel timers and waits with an absolute or extreme due time.** `KeSetTimer` took a positive due time (a system time, 100 ns since 1601) as ticks of the interrupt clock, which counts from the start of the run, so an absolute timer fired centuries late; it is converted now. A relative time of INT64_MIN, or a wait long enough to overflow the host clock's range, wrapped into the past; every step saturates and such a wait is one without end. A periodic timer that fell behind (the host stalled) fired once per missed period back to back; the missed expirations run together into one and the timer keeps its phase. The interrupt time's start is read before the clock, not in an order the compiler chose. From GBTGhoulies 0.45.0 (`host/time.hpp`), with its tests.
- **Virtual memory at its edges.** `NtAllocateVirtualMemory` answered success when the commit after a new reservation failed, leaving the game with memory it couldn't use and a reservation nobody owned; the reservation is now taken back and the call fails. A range ending past 4 GB wrapped in 32 bits; it is refused. A reservation at a fixed base rounded the base down to 64 KB without covering the end of the range asked for. `NtFreeVirtualMemory` with MEM_DECOMMIT now gives the caller the page-aligned range it decommitted, and a size of 0 is the whole reservation only from its base. From GBTGhoulies 0.46.0, with its tests.
- **The final combiner's arithmetic.** `V1R0_SUM` is the signed sum of its two inputs (they were clamped to 0..1 before being added, so a negative term could not cancel), the final combiner's inputs are not clamped before its own arithmetic (the sum may pass 1 until then), and the alpha of `V1R0_SUM` and `EF_PROD` is 0, as on the NV2A. From GBTGhoulies 0.48.1.
- **Vertex programs: LOG of 0 or infinity, and LIT with no highlight.** LOG's mantissa was 0/0 or infinity/infinity (NaN) for those operands; it is 1, as the hardware's. LIT took `pow(0, power)`, which SPIR-V leaves undefined (NaN on some GPUs), when N.H was 0; there is no specular term unless it is above 0. From GBTGhoulies 0.49.0.
- **A swapchain semaphore used again too soon.** An image acquired early with one submission slot's semaphore and presented from the other, after a flush in between, left that semaphore's wait still queued when its slot acquired again (Vulkan's VUID-vkAcquireNextImageKHR-semaphore-01779; possible with vsync and low latency together). Acquire semaphores now come from their own pool and go back to it only when the submission that waited on them has finished. From GBTGhoulies 0.42.2.
- **Two passes into the same image with nothing ordering them.** A pass that ended and one that began on an attachment whose layout didn't change had no barrier between them (dynamic rendering has no implicit dependency), so the second could start before the first's writes were done. From GBTGhoulies 0.48.2.
- **A draw's data in the wrong submission after the descriptor pool filled.** When a draw's texture set was the one that made the pool roll over to the other submission slot, its vertices, indices and uniforms had already been put in the first slot's ring; they are uploaded after the roll-over now. From GBTGhoulies 0.48.1, with its test (a small pool, `Config::descriptor_sets`).
- **A damaged pipeline cache was never replaced.** When the driver refused `vulkan_pipelines.cache` the renderer went on with no cache at all, and so never saved one: every later start compiled every pipeline again. It now starts an empty cache and saves it over the file; a header that claims more bytes than the file has is not handed to the driver. From The Simpsons: Road Rage.
- **Integer scaling one pixel too narrow.** The picture's width was worked out from the aspect as 1333/1000, so twice 640x480 came out 1279 wide and one column in each run of texels was blended. It is taken from the aspect itself, rounded. From The Simpsons: Road Rage.
- **fsin, fcos, fsincos and fptan of a NaN or an infinity.** The range test was `fabs(x) < 2^63`, false for a NaN, so the lifted code took a NaN (and an infinity) for an operand out of range: C2 set, the operand left, and `fsincos` and `fptan` not pushing, which left the x87 stack one short of the hardware's. Only a finite operand of magnitude 2^63 or more is out of range; a NaN or an infinity is an invalid operation whose NaN results are written and pushed (`rt::x87_trig_in_range`, so the game's code changes when it is next built). From The Simpsons: Road Rage, whose differential test found it.
- **pmaddwd's sum overflowed a signed integer** when both products were 0x8000 x 0x8000 (undefined behaviour in C++, though compilers wrapped it): the two products are added unsigned, as the CPU wraps. From GBTGhoulies.
- **The differential test's reference in three places where Unicorn differs from the hardware** (`tools/difftest/difftest.py`): SSE add, sub, mul and div with a NaN in both operands return the destination's NaN, quietened, as Intel and the lifted code do (Unicorn gives the source's); fsin, fcos and fsincos of an infinity give the indefinite NaN with C2 clear, fsincos pushing a second (Unicorn treats it as out of range), which the trig fix above needs; and an 80-bit value beyond a double's range is an infinity instead of an `OverflowError` that stopped the worker. From GBTGhoulies 0.49.0 and The Simpsons: Road Rage. Not run here: it needs the game's executable.
- **The x87 check scripts take a compiler command with options and run on Windows** (`tools/check/x87/rounding.py`, `transcendental.py`: "zig c++" split with `shlex`, the driver an `.exe` there). GBTGhoulies' copies.
- **The sound mix could differ between ARM and x86-64.** The audio library was compiled with fused multiply-adds allowed: the project's `-ffp-contract=off` is an interface option of `qilin_runtime`, which `qilin_audio` doesn't link, so GCC and Clang on AArch64 fused the resampler's and the filters' sums. It is given to the library itself now, with a pragma in `voice.cpp` for Clang. From The Simpsons: Road Rage. (A local called `far` there is renamed: it is a macro once a Windows header reaches the file, which broke GBTGhoulies' Windows build in its 0.44.)
- **D3DTSS_ALPHAKILL and D3DTSS_MAXMIPLEVEL were ignored.** A stage with alpha kill enabled now discards a pixel whose texel there has alpha 0, and a stage's maximum mip level is the sampler's most detailed level, as on the console. Both are read from the texture-stage table at the indices this Direct3D build uses (7 and 0xB). From GBTGhoulies 0.48.1 and 0.49.0.

## [0.17.1] - 2026-11-29

### Added

- The launcher supports controller navigation. Use the D-pad or left stick to move and A/Cross to select Play, build options, or updates.

### Fixed
- **Saving the settings on Windows with a user name outside the code page** (Japanese or Cyrillic on an English Windows, many accented names elsewhere): the settings file's temporary name went through `path.string()`, which can't hold such a name, so saving them stopped the program (at the first start too, which writes the defaults); it is now formed as a path. The pipeline library beside the pipeline cache is found from its UTF-8 name (it was read in the code page, a mangled folder), `--dump-frames` and `--dump-audio` open their files by their UTF-16 names (`qilin::open_file`, `path.hpp`), and messages and the menu name the settings file in UTF-8. `qilin_settings_tests` saves and reads back the settings and a log in a data folder named in Japanese and accented letters, through `LOCALAPPDATA` (`XDG_DATA_HOME` on Linux, `HOME` on macOS). Linux and macOS behave as before.

## [0.17.0] - 2026-11-28

### Added
- **Downloads for Windows, Linux (x86-64 and ARM64, the Raspberry Pi 4 and 5) and macOS (universal)**, with one launcher, `Play Wild Horse Rescue`: unzip (or open the disk image), double-click it, choose the folder the disc was extracted into (or drag it onto the window), and the first start builds the game from it; then Play. The launcher is Toy Commander's (ToyCommander--QilinRecomp's `tools/player-kit/launcher`, launcher 3), copied unchanged as GBTGhoulies--QilinRecomp has it: it says straight away whether the folder is the supported release, builds with its own job pool and an object cache, keeps the working game when a build fails, updates from GitHub Releases, and adds a desktop shortcut or menu entry. Everything about this game is in the download's `kit/game.txt` (`tools/player-kit/games.sh`): the folder as the input (the runtime reads the disc's files from it while the game runs), one step (`qilin lift` of the folder), `compile_memory_mb=1300` (the largest lifted file, 4.3 MB, took about 1,160 MB with zig's Clang), the folder as the game's argument, and releases tagged `vX.Y.Z` here. Windows bundles LLVM-MinGW, Linux zig 0.17.1 (glibc 2.35 or later), and macOS uses Apple's clang from the Command Line Tools, with MoltenVK v1.4.2 in the app. Built by `.github/workflows/player-kit.yml`, `player-kit-linux.yml` and `player-kit-macos.yml` on every push, and attached to the `vX.Y.Z` release: `BarbieWildHorseRescue--QilinRecomp-<version>-windows-x64.zip`, `-linux-x86_64.tar.gz`, `-linux-arm64.tar.gz` and `-macos.dmg`. CI checks each one unpacked (`tools/player-kit/smoke-linux.sh`, `check-macos.sh` on Apple silicon and Intel): the layout and `kit/files.txt`, the bundled compiler building and linking a program against the kit as the launcher does, and the recompiler's `identify`. `docs/platforms.md` describes them.
- **`qilin identify <folder> --json [--build <title>]`**, the launchers' contract (`recomp/src/identify.cpp`): one JSON object and exit 0 for the USA release (VU-042: the certificate's title ID 5655002A and the XBE's timestamp, 26 September 2003), 3 for another game (named from its certificate) or another release of this one (its regions and build date), 2 for what can't be used (no folder, a disc image not yet extracted, whether chosen itself or lying in the folder, another file, no `default.xbe` (with the folder inside that has one, if any), an unreadable XBE, or a missing `Packages` or `Video` folder), each with a plain sentence for the player. Nothing is written. `qilin_tests` covers each case on a synthetic XBE, folder and disc image.
- Dear ImGui's SDL_Renderer backend (`imgui_impl_sdlrenderer3`, the launcher's) from the vendored v1.93.0 commit, and XbSymbolDatabase's licence in `third_party/` (the downloads carry it, for the XDK names in `xdk_symbols.inc`).

### Changed
- **The Windows download's `Play Wild Horse Rescue.bat` and `kit\play.ps1` are gone**: `Play Wild Horse Rescue.exe` replaces them, and builds the game in `work\`. Unzipped over an old download, it removes what that left (`Play Wild Horse Rescue.bat`, the top-level `WildHorseRescue.exe` with its `.previous` copy and logs, `kit\play.ps1`, Ninja and its files, `work\built-with.txt`: `game.txt`'s `old_files`) and keeps the disc folder it remembered (`work\disc-folder.txt`, `old_input_file`).
- The kit's `kit.ninja` is now `build-flags.txt`, as the launcher reads it, and `libwildhorse_kit.a` takes the start-up and dispatch as a library of their own (`wildhorse_kit_main`).
- `qilin`, `qilin_run`, the XBE and disc readers and the settings' data folder take UTF-8 paths, with Windows' command line and `LOCALAPPDATA` read as UTF-16 (`recomp/runtime/command_line.hpp`, `path.hpp`, from `tools/check/`): a disc folder or user name outside the code page works.
- SDL3 is fetched with its renderer and dialogs (the launcher's window and folder chooser), and C++ module scanning is off, so zig's Clang (the Linux download's compiler) builds the project.
- The Windows launcher check (`tools/check/launcher_check.ps1`, `launcher_stub.cpp`) is replaced by the launcher's own tests, `qilin_launcher_*_test` and `qilin_launcher_build_test`, in `ctest` everywhere.
- README rewritten to the layout shared by the QilinRecomp projects: what works and how to build and play it, without the development history.

### Fixed
- The launcher's file hashes resolve a relative path against PowerShell's current folder, as `Get-FileHash` did; .NET alone resolves against the process's folder.

## [0.16.1] - 2026-11-25

### Fixed
- NtWriteFile resolves FILE_WRITE_TO_END_OF_FILE to the actual end of the file and advances the file position from there. Invalid offsets and failed writes leave the maintained position unchanged.
- NtFlushBuffersFile returns an I/O error when the host stream cannot flush, instead of reporting success. A preceding read reaching EOF remains harmless.

### Tests
- Added append and maintained-position checks through the kernel's real I/O entry points, plus isolated stream tests for append, invalid offsets and injected flush failures.

## [0.16.0] - 2026-11-22

### Fixed
- Reused DirectSound-owned buffers clear every requested byte, including trailing bytes of sizes not divisible by four. Explicit, idempotent mixer shutdown joins the worker and finalises capture output before controlled frame/window exits and `QILIN_EXIT_AFTER_ENTRY` termination.
- Zero-frame audio processing no longer forms references into empty sample buffers. Route gain priming is retained; zero-frame submix feeds return without touching samples. UndefinedBehaviorSanitizer reproduced the original failure in the existing audio suite.
- Guest RAM mapping installs its fault handler once. Repeated installation previously captured the Linux/macOS handler as its own predecessor, causing recursion when forwarding a non-guest fault. Windows no longer accumulates duplicate vectored handlers.
- Windows kit rebuilds use content identity for runtime, headers, compiler, lifter and launcher. Changed inputs invalidate Ninja output despite preserved old timestamps; runtime-only changes relink without recompiling guest objects. `-Rebuild` cleans generated outputs. Replacement is staged, retains the previous executable, and leaves the working copy/stamp intact on failure.
- The launcher starts the game directly, preserving literal shell metacharacters in disc paths, records the disc after a successful build, and writes stderr to `run-errors.log` beside `run.log`. The supported build is still validated using Barbie's own SHA-256 check.

### Tests
- Added real native DirectSound allocation/reuse tests with synthetic RAM, inspecting new physical reservations through the allocator's public API. No Ghoulies-only XDK entry points are assumed. Signal forwarding is checked after two mappings in isolated POSIX children.
- Windows CI requires the real-Ninja launcher regression, including stale timestamps, compiler/header/disc changes, forced rebuild, locked-install recovery and native child arguments. Linux CI requires the Vulkan renderer test rather than accepting a skip.
- [Validation record](docs/validation-0.16.md). No complete real-disc playthrough is claimed.

## [0.15.0] - 2026-11-22

Faster guest memory, and a build script for Linux and macOS.

### Changed
- Lifted code no longer bounds-checks each guest memory access. Every guest address lies inside the 4 GB reservation, so an access to memory that isn't mapped faults; a fault handler (signals on Linux and macOS, a vectored exception handler on Windows) turns it into the same stop a checked access gave, naming the guest address. Faults outside guest memory go to whatever handled them before. `-DQILIN_CHECKED_MEMORY=ON` restores the per-access checks; it governs `qilin_run` and the player kit alike.
- The documentation's open questions are answered and its stale passages brought up to date.

### Added
- `tools/build-wildhorse.sh`: on Linux and macOS, checks your disc folder, lifts your own `default.xbe`, builds `qilin_run` and, with `--run`, starts it. It works from a clone of this repository; there is no prebuilt download for these systems, since lifting needs a C++ compiler on the player's machine and the Windows kit is the only one that bundles one.

## [0.14.0] - 2026-11-22

Every trail runs.

### Added
- `QILIN_DUMP_RAM=frame,file` and `QILIN_POKE=frame:addr=value,...`: write guest memory to a file, or words into it, at a frame of a scripted run (`docs/runtime.md`). With them all nine trails were reached from the yard without playing the stables' tutorial (the game's array of unlocked trails at `0x266000`, and the stables' trail triggers widened): Forest Trail 1 to 3, Snowy Mountains Trail 1 to 3 and Shoreline Trail 1 to 3 each load and are ridden for about 3,000 frames without a stop or anything the runtime reports.

## [0.13.0] - 2026-11-22

The enhancements act on this game, and there is a Windows download.

### Added
- **Widescreen** (Hor+, 4:3 to 4:1): after the engine builds its projection (`0xF2E60`) its x is squeezed by 4:3 over the picture's shape about the viewport's centre, so every camera keeps its vertical view and sees more at the sides; the engine's visibility test reads the same matrix, so it widens too. 4:3 is untouched (the yard script's frames identical). Checked at 16:9 and 32:9 in the menus, the dressing room and the yard. `docs/graphics.md` has how the engine keeps its camera.
- **The HUD and menus on wide pictures** follow the HUD setting (edges, middle or stretched): the menus' pre-transformed buttons and text are placed as the in-game HUD is, and a row of tiles across the whole frame (the menus' backdrops) is left whole.
- **The language setting** chooses the disc's German, French, Spanish or Italian text, which this US build never loads: the setting goes in where the game sets its language (`0x321C0`). The German loading screen isn't on the US disc, so the US one stands in. Voices stay English.
- **The Windows download** (`tools/player-kit`, built by CI on every push): unpack, double-click `Play Wild Horse Rescue.bat`, choose your extracted disc; it recompiles your own `default.xbe` with the bundled compiler. From a clone, `Play Wild Horse Rescue.bat` and `Update Wild Horse Rescue.bat` build with Visual Studio (`tools/build-wildhorse.ps1`). From GBTGhoulies'.
- The lifter's hooks for these: `Conventions::before_entry` and `after_return` call native code on entry to, or at the returns of, a named function (`host/game_hooks.cpp`), with a unit test.
- DirectSound: buffers created with their own memory (`dwBufferBytes`) get zeroed guest memory instead of stopping the runtime.

### Changed
- **The frame rate**: the game times its frames itself (the time-stamp counter, by the clock rate it measures at start-up), so the frame-rate settings need only the pacing; the sister game's frame clock, which this game doesn't have, is gone, as is `SetPixelShaderConstant` (not in this build). No sister-build address is left in `d3d.cpp`. Time under the settings menu is taken off the counter, so the game's step doesn't jump when it closes. The frame-rate counter calls "Original" the game's own rate.
- Render resolution (up to 4×) and anisotropic filtering checked in the stables and yard: nothing of this game's needed changing.

### Fixed
- The language setting was never passed to the runtime.

## [0.12.1] - 2026-11-22

### Fixed
- **The differential test could carry state from one trial to the next**: a trial that sent the original to a random address let it run on through data, and Unicorn doesn't report every store such code makes, so the two memories could differ afterwards. A float-heavy run (108,258 trials) had one mismatch from it, in a two-instruction getter, which didn't recur alone. Now nothing outside the code pages is executable in either emulator: such a trial faults where the lifted code traps. The default run: 40,632 trials, 0 mismatches, and over three times faster.

## [0.12.0] - 2026-11-22

The differential test: every lifted function checked against the original x86, and no mismatch left.

### Added
- **`tools/difftest`**, the sister project's differential test, with this build's settings: its code pages, the C runtime's range, the shared epilogues that pop a caller's word, the 17 C runtime helpers that take their operands on the x87 stack, and the helper that returns to its caller's caller. Over all 6,772 lifted functions: 40,632 trials, 0 mismatches; 4,264 functions completed matching trials, the rest faulted in both versions on random pointers. `docs/recompiler-core.md` has the run and how to repeat it.
- `qilin lift` writes `secondary.txt` and `tail_only.txt` beside the generated code: the entries inside another lifted function, and the targets only ever jumped to. The difftest uses them to tell code that runs in another function's frame.

### Fixed
- **The C runtime's `exp` trapped on an argument out of range**, found by the test. The x87 maths' range check (`0x148D06`) jumps to glue that drops its own return address and returns to its caller's caller; the lifted caller saw its callee come back somewhere other than the call site. The lifter takes a new reviewed convention, `returns_past_caller`: a call to such a helper accepts that return when esp is where the caller's own `ret` would leave it, and the caller returns too. With a unit test.

### Changed
- The difftest's harness has the reference's clock for `rdtsc` (it trapped there); Unicorn's `fprem` is replaced by the exact remainder (it was wrong for operands far apart in exponent; the lifted code was right); the transcendental reference rounds its operands to double, as the lifted registers hold them (`fldln2` then `fyl2x` differed by one bit); the check for x87 values past double's exponent range covers the function under test, not only the C runtime (random doubles near 1e-154 square out of range); NaN against NaN in an x87 register counts as matching, as in xmm lanes; a buffer overrun onto the return address counts as faulting in both versions once the original's first fetch outside the code is at that address. A mismatch report lists the x87 values the trial passed in.

## [0.11.0] - 2026-11-22

Everything the game is known to call is in: specular and two-sided lighting, DirectSound's 3D positioning, the last four library functions; and the analysis is as complete as it gets without the differential test.

### Added
- **Specular and two-sided fixed-function lighting** (both stopped the runtime). Read from this build's lighting set-up: each light's colours times the material's, front and back (the back material at device +0xF34, with `BACKAMBIENT` and the back sources); a directional light's half vector towards (0, 0, −1), as the console's runtime writes it (Microsoft's PC documentation has +z); the local viewer only with lights on. The specular power is applied exactly, where the GPU uses a curve the runtime fits to it. Two-sided lighting lights the back with the normal reversed into oB0/oB1, and the pixel stage takes those on the winding `FRONTFACE` doesn't name (a new `two_sided` combiner setting, from `gl_FrontFacing`, with a renderer test); with a vertex program that doesn't write the back colours it stops.
- **DirectSound's 3D positioning** (3D sounds played unpositioned). The library's own 3D calculator, its full-HRTF installer and the functions it installs, and the head-related filter lookup are lifted (34 functions of pure computation); the native DirectSound keeps the library's listener, I3DL2 listener, 3D voice blocks and voice data in guest memory in its layout, from its own templates, writes them as its setters do, and at a commit runs the calculator and applies the voice data (this build's volume calculation is the sister's formula). The speaker setting comes from XAPI's `XAudioGetSpeakerConfig`, as the library's `DirectSoundCreate` asks it. In the yard the ambient and ground sounds are positioned.
- Natives for `D3DDevice_KickPushBuffer` (nothing to start), `D3DDevice_PersistDisplay` (S_OK: nothing to keep, no reboot follows), `XMountMUA` and `XUnmountMU` (an empty slot's answer: no memory unit is ever reported).

### Changed
- Jump-table recognition takes `[ebp + table]` byte index tables (SS-relative by default, flat on the Xbox) and bounds pushed and popped into a register. The lifted regions have no unknown bytes left; heuristic tables went from 9 to 4 (Direct3D's format switches, unbounded in the code itself), every target as before. `docs/code-analysis.md` classifies what stays dynamic: the 73 unresolved indirect jumps are all run-time targets, and two stubs in library code are named and unlikely to be reached.

### Checked
- With virtual time, runs through the dressing room and stables gave the same frames as before each change, and a run from power-on to the title screen gave 2,400 frames identical to v0.10.0's.

## [0.10.0] - 2026-11-21

Repeatable runs: virtual time.

### Added
- **`qilin_run --virtual-time`**: the runtime's time moves only as the game runs (to the next wake-up when every thread waits, and a little for each loop iteration and `rdtsc`), not by the host's clock, so a run with the same presses goes the same way every time, frame for frame, however fast the host is. Two runs from power-on to the title screen gave 2,400 identical frames. One clock (`host/clock.*`) now behind every reader of time: the scheduler (whose clock thread's work is done by the idle processor in virtual time), the kernel's tick count and system time, `rdtsc`, the vblanks, DirectSound. Without the option nothing changes. `docs/runtime.md` has the design.
- With it, a script rides out into the stable yard, walks to the stable hand and talks to her (`docs/runtime.md`, "Press scripts", has the presses).
- `QILIN_TRACE_DETAIL` also prints stage 0's texture transform and the vertex format.

## [0.9.1] - 2026-11-21

All four mini-games play through to their results screens; lit scenes are no longer twice as bright.

### Fixed
- **Fixed-function lighting doubled every lit colour**: the generated program put the second operand of its ADDs in the B slot, where the translator reads ADD's from C (`a + c`). Each light's ambient colour was replaced by whatever was in `r0`, and the last step, colour + emissive, became `r0 + r0`. The outdoor ground (lit with the vertex colour and a near-white ambient, then doubled by its texture stage) came out white in Seagull Beach and lime in Silver Valley.
- **Zero times infinity in vertex programs**: RCP and RSQ of 0 are infinite, and the NV2A's 0 × ∞ is 0 where a PC GPU's is NaN, so a zero normal normalised was NaN instead of (0, 0, 0). RCP and RSQ now give the largest float in place of infinity, with a renderer test.
- `QILIN_TRACE_DETAIL` printed stale vertices for draws whose vertices come from the vertex cache; it now leaves those out (run with `QILIN_NO_VERTEX_CACHE=1` to see them).

### Added
- `QILIN_TRACE_DETAIL` also prints each draw's lighting (states, material, enabled lights, the normal matrix's scale) and fog states; `QILIN_DUMP_TEXTURES=DIR` writes every texture as it's uploaded, decoded on the CPU.

## [0.9.0] - 2026-11-21

Into the game: from power-on through the menus, the New Adventure movie, the stable yard, the dressing room and the stables, and through the Mini-Games lobby into a race, drawn in 3D with lighting, with no stop in any of it.

### Added
- `qilin_run --press SCRIPT`: controller presses on port 1 by frame shown (`FRAME:BUTTONS[/FRAMES],...`, e.g. `2300:start/10,2700:a/10`), for runs with no one at the controls. With it the game goes from the title screen through the main menu, the New Adventure movie and loading, into the stables yard and the dressing room, the stables (choosing a horse) and riding round the yard; and through the Mini-Games lobby into a race (Silver Valley Gallop), three laps against Christie. Thumbsticks (`lu ld ll lr`, `ru rd rl rr`) as well as buttons.
- **Fixed-function lighting**: directional, point and spot lights, the four colour sources (the material's or the vertex's colours with `D3DRS_COLORVERTEX`), global ambient, attenuation and range, the spot cone, normals through the inverse transpose of world × view, `D3DRS_NORMALIZENORMALS`; generated into the fixed-function vertex program. Specular and two-sided lighting still stop the runtime.

### Fixed
- **Threads started with a zeroed x87 control word**: `qilin_run` set the first thread's (`0x027F`) only after the scheduler had copied its registers as the start of every later thread and of DPCs, so those ran with every floating-point exception unmasked and single-precision rounding. The C runtime's `floor`/`ceil` then raised an inexact-result exception on the main thread as the menu opened. (The sister project's runner has the same order.)
- **Depth testing was off for the whole game**: Direct3D's default state sets `D3DRS_ZENABLE` to whether the device has an automatic depth buffer, which this build reads from the device's `+0x1A10`; the layer, written for another XDK build, never filled it. Barbie was painted over by the room in the dressing room.
- **The frame buffers flip as this build does it**: its `Swap` (`0x174600`) keeps each surface object in its role (back, front) and moves the memory along, where the layer (after the sister's build) moved the roles. The game keeps the back buffer's surface and sets it as its render target every frame, which then pointed at the front buffer.
- **Function discovery lost a real function behind a false one**: a data word seeded a function in the middle of an instruction of the real one at `0x800C0`, which the mini-games call through a pointer; the run stopped there with no lifted code. Immediate pointers are now always kept as seeds, and an accepted one evicts weakly-evidenced functions whose entries its own instructions step over. One function changes; the game region's unknown bytes go from 67 to 23 (`docs/recompiler-core.md`).
- The performance overlay and `QILIN_FPS` read the sister game's time step at its address; they no longer do (this game's isn't located).

## [0.8.0] - 2026-11-21

Pictures: Direct3D over Vulkan, the window and the settings menu. The game runs from power-on through its logos and intro movie (with sound) to its title screen, "Press START to begin", and stays there, animated.

### Added
- **Direct3D natively** (`recomp/runtime/host/d3d.cpp`, from GBTGhoulies--QilinRecomp v0.41.3) over the Vulkan renderer, with the window, controllers through it and the settings menu wired into `qilin_run` (`--headless`, `--fullscreen`, `--dump-frames`, `--frames`, `--gpu`). The game draws its start-up screens: the legal notice and the three publishers' and developer's logos, then the intro movie.
- Every address the layer took from the sister build and that hasn't been found in this one stops the runtime if reached, naming it; replacements are registered by name, each one's argument size checked against this build's code (`xdk_ret_bytes.inc`, `tools/gen/xdk_ret_bytes.py`).
- Direct3D's resource code (textures, surfaces, locks, descriptions), its default state, its shader-object builders, its material and light state and their helpers, lifted: about 40 functions found in this build.
- What this game needs that the sister game didn't: `Swap` with `D3DSWAP_COPY` and this XDK's default flags; fixed-function texture transforms; normals in unlit draws; a stage reading a texture with none set.
- **The intro movie plays**: Microsoft's XMV decoder (the XMV section) is lifted whole, reading the disc through XAPI, decoding into Direct3D surfaces and playing its sound through a DirectSound stream; its pictures reach the screen through the video overlay (`UpdateOverlay`, `EnableOverlay`, `GetOverlayUpdateStatus`: YUY2 to RGB, scaled, colour-keyed), its timing through `GetDisplayFieldStatus` and `GetDisplayMode`.
- The lifter: the MMX comparisons, averages, minimum and maximum, saturating additions and subtractions and `pmulhuw`, and `bswap`, with unit tests. The CFG: a jump through a register the function loads only with its own labels (hand-written code's local subroutines, `mov ebx, label; jmp sub` … `jmp ebx`) becomes a switch over those labels; a function at the first byte of a code section can be found by an immediate pointer to it.
- The front end's needs: palettes (`SetPalette`, `D3DPalette_Lock2`), `SetShaderConstantMode`, `D3DResource_BlockUntilNotBusy`.
- DirectSound: `DirectSoundCreateStream`, this build's stream vtables, `Pause(2)` and `SynchPlayback` (streams started together).
- User-mode APCs: `NtQueueApcThread`, delivered when a thread waits alertably in user mode (the engine's loader thread runs on them); reads and writes with an event or a completion routine; XAPI's `NtUserIoApcDispatcher`; `MmSetAddressProtect`.
- `docs/graphics.md`: what bringing the sister project's Direct3D layer to this XDK build has established (the device object's layout is the same, the state tables moved together, the functions are in another order and not all identical), the helpers identified so far, and the plan.

### Changed
- Direct3D's object creation (`0x174900`) and its two capability queries (`D3D_GetDeviceCaps`, `D3DDevice_GetDeviceCaps`) are lifted: pure functions.

### Not yet
- Fixed-function lighting stops the runtime when a lit draw comes; the frame rate and picture shape settings have no effect until the engine's frame clock and projection are found.

## [0.7.0] - 2026-11-21

DirectSound: the engine's sound system starts on the native mixer, and the run reaches Direct3D.

### Added
- DirectSound natively (`recomp/runtime/host/dsound.cpp`, from GBTGhoulies--QilinRecomp v0.41.3) over the audio engine, its functions found by name in this XDK build, each one's argument size checked against this build's code. `qilin_run` gains `--mute`, `--dump-audio` and `--audio-channels`.
- What this game uses that the sister game didn't: play-cursor notifications (`SetNotificationPositions`: events signalled as the cursor passes each offset, or when the buffer stops), `GetCaps`, `GetSpeakerConfig`, `DirectSoundUseFullHRTF`, and DirectSound's own 3D calls (`SetPosition`, `SetVelocity`, `SetMinDistance`, `SetMaxDistance`, `SetRolloffCurve`, the listener's `SetAllParameters`).

### Not yet
- **3D positioning is recorded, not applied:** 3D sounds will play unpositioned (the runtime says so once). The sister project lifts the library's own 3D calculator; the same is to do here.
- Nothing has been heard: the run stops in the engine's display start-up, before any sound plays.
- `IDirectSound_DownloadEffectsImage` gives a null effect description, which this game asks for and never reads.

## [0.6.0] - 2026-11-21

The game runs through start-up into its engine, up to the sound system: the stop is now `DirectSoundCreate`, by name.

### Added
- The XDK library functions named (`recomp/runtime/host/xdk_symbols.inc`, 322 symbols of XDK 5558, by XbSymbolDatabase): the runtime's stops and the list of what lifted code calls in the replaced libraries now read as names (`docs/code-analysis.md`: 48 Direct3D functions, 27 DirectSound, 6 XMV, 2 memory-unit calls).
- The controller library natively (`recomp/runtime/host/xinput.cpp`, from GBTGhoulies--QilinRecomp, found by name in this build): `XInitDevices`, `XGetDevices`, `XGetDeviceChanges`, `XInputOpen`, `XInputClose`, `XInputGetState`, `XInputSetState`. Memory units, microphones and headphones, which the engine also asks about, are reported as not plugged in. No window yet, so every port is empty.
- Kernel: `RtlTimeToTimeFields` and `RtlTimeFieldsToTime` (tested), the settings' whole user section (`ExQueryNonVolatileSetting` index `0xFF`), named events and mutants (creating one that exists opens it), and the Win32 error for a write-protected volume.
- The replaced libraries' seven static initializers are lifted, so the C runtime's start-up runs its tables whole.

## [0.5.0] - 2026-11-21

Every function lifts, the lifted game compiles, and it starts: XAPI's entry point runs natively and creates the title's main thread, which runs to its first call into a hardware library.

### Added
- The regions of `.text` (`recomp/src/build.hpp`, evidence in the new `docs/code-analysis.md`): the game, XAPI, Blitz Games' engine ("Babel"), the C runtime with the rest of XAPI, and the exception-handling funclets. The game and the engine are lifted whole; the libraries function by function from the entry point.
- The C runtime's conventions and the four functions replaced natively (`game.hpp`; `recomp/runtime/host/game_native.cpp` registers three of them), and the runtime's time-stamp counter (`tsc.cpp`).
- Lifter: the one-operand 8-bit multiply, `xlat`, `sfence`, `fstp m80` and `fprem` (`rt::fprem`, tested).
- `qilin_run` keeps its first thread after the entry point returns, as the host's housekeeping thread, so the threads the entry point created run on (`QILIN_EXIT_AFTER_ENTRY=1` ends the process there instead, for the test programs).

### Changed
- **6,621 functions lift, all of them**; the game region is 99.992% accounted for (67 unknown bytes), the engine and the funclets 100%.
- Function discovery: reading a segment register (`mov`, `push`) marks data decoded as code; gaps are seeded again after validation drops a false seed.
- The game's facts apply only to the supported build: an executable read with `--any-build` gets none of them.

### Fixed
- **Every controller works the F1 menu**, not only the first one SDL lists (which can be a virtual pad or a wheel's base): Dear ImGui's SDL3 backend is set to read them all, as in the other QilinRecomp projects.

## [0.4.0] - 2026-11-21

The first analysis: the tools have read the game.

### Added
- `docs/xbe-analysis.md`: the executable's identity, memory layout, sections with their plans, XDK libraries (5558), kernel imports against what the runtime provides, the first function discovery (7,659 functions, 97.958% of `.text` accounted for), function alignment by range, the first lift (5,844 of 5,899 functions in `.text`) with the failures by reason, and what the disc holds.
- The supported build's SHA-256 (`recomp/src/build.hpp`): the tools and `qilin_run` now refuse any other executable unless given `--any-build`. A test checks the refusal.

### Changed
- `.data1` and `sig` are data sections to the loader (they were swept as code).
- The settings menu's languages are the console languages the disc has tables for: English, German, French, Spanish, Italian (Japanese is refused again in the settings file).

### Fixed
- `qilin lift` never ended when a secondary entry inside a lifted function failed to lift: it was tried again for ever. Each is tried once and reported. (The sister project's code has the same loop; there every such entry lifts.)

## [0.3.0] - 2026-11-21

The kernel, and programs that run: an Xbox executable goes through the lifter to a native program over the native kernel. Still nothing from the game: every check is on test programs.

### Added
- The runtime's kernel-level host side, from GBTGhoulies--QilinRecomp v0.41.3 (`docs/runtime.md`): the replacement registry, guest RAM, the kernel (80 exports: memory, critical sections, timers, DPCs, settings, sections, strings, SHA-1), the scheduler (guest threads on host threads), and the I/O manager over an extracted disc and a data folder, with its tests.
- `qilin_run` (`recomp/runtime/host/run.cpp`): loads the executable, sets up what the console's kernel does before a title runs, and calls the XBE's **entry point**, lifted. No address of the game is needed to start it (the sister project's calls its game's start-up functions by address). It refuses an executable that is not the supported build, once that is recorded.
- End-to-end tests in CI (`recomp/tests/make_test_xbe.cpp`, `qilin_add_program`): three hand-assembled Xbox programs written as XBE files, lifted, built and run as the game will be: one calls the kernel and computes, one reads a file from the disc, one calls a kernel function the runtime lacks and must be stopped by name.
- `tools/gen/xdk_symbols.py` (XbSymbolDatabase names for the game's XDK libraries); `recomp/runtime/host/xdk_symbols.inc` is empty until it has been run on the game.

### Changed
- What the runtime may know of the supported build (its name, SHA-256 and code regions) is `recomp/src/build.hpp`; `game.hpp` keeps the tools' part. Finding `default.xbe` in an image, a folder or a file is `recomp/src/game_file.*`, shared by the tools and the runtime.
- The window, sound output and audio engine brought up to the sister project's v0.41.3 (its sound log).

## [0.2.1] - 2026-11-21

### Changed
- The repository is now **BarbieWildHorseRescue--QilinRecomp** (the owner renamed all the QilinRecomp repositories on 2026-11-21: `<Game>--QilinRecomp`). The documents, the CMake project and the links to the sister projects use the new names; earlier entries below keep the names of their day (BeatTheBeat-QilinRecomp is now RhythmHeavenFever--QilinRecomp).

## [0.2.0] - 2026-11-21

The console-level half of the runtime, from the sister project, and the settings menu on a test card. Still nothing from the game: no copy of it has been available.

### Added
- The renderer (`recomp/runtime/gfx/`): Vulkan 1.3 through volk, NV2A vertex programs and pixel combiners as generated SPIR-V, textures, the present pass with whole-multiple, fit and fill scaling, sharp or smooth pixels, AMD FSR 1, SMAA, the CRT look, vsync and low-latency pacing, render-resolution scaling, anisotropic filtering, the pipeline cache. From GBTGhoulies-QilinRecomp v0.41.2, unchanged; its tests run on Mesa's software driver in CI.
- The audio engine (`recomp/runtime/audio/`): PCM and Xbox ADPCM voices, the 48 kHz mixer, reverb. Unchanged, with its tests.
- The platform layer (`recomp/runtime/platform/`): the window, controllers and the keyboard, sound output, through SDL3; and the settings file, `wildhorserescue.ini`, key for key the sister project's.
- The settings menu (`recomp/runtime/ui/`, Dear ImGui): the same menu as the other recomps, item for item GBTGhoulies-QilinRecomp's, under this game's name.
- `qilin_menu_preview`: the window, the present pass and the menu over a test card, reading and writing the real settings file, so the menu and the picture settings can be tried before the game runs. CI runs it for 30 frames with the menu open on a virtual display.
- Tests for the settings file: what is written reads back the same, every key and control is there, unreadable lines are named and left at their defaults.
- `platform::default_data_folder()`: `<per-user data>/qilin/wildhorserescue`.

### Changed (from the sister project's code)
- The language setting accepts every console language (1 to 6) and the menu lists them: which the disc has is not known yet. The list is cut to the disc's before the menu reaches a player.
- The frame-rate setting's first choice reads "Original (the console's)": whether the game runs at 30 or 60 is not known yet.
- The `[console] widescreen` key (a setting of that project's v0.36) is not read.

### Fixed (from the sister project's code)
- `channels = 4` (or any refused number from 0 to 6) was reported as left at its default but kept. It is now left at its default.

## [0.1.0] - 2026-11-21

The start of the project: the tools that read the game. Nothing runs yet, and the tools have not read the game yet: no copy of it was available, so every check is on synthetic files.

### Added
- **Licence: GPL-3.0** (`LICENSE`), as in all the QilinRecomp projects.
- The project's requirements, scope and roadmap, the same as the other Qilin recomps' and applied to this game (`docs/roadmap-and-design-targets.md`), with the settings menu's layout, the naming rules (`docs/naming.md`) and the prior art (`docs/prior-art.md`).
- The recompiler core of GBTGhoulies-QilinRecomp v0.41.1, the sister project on the same console (`docs/recompiler-core.md`): the XBE loader, the Zydis decoder (vendored, v4.1.1), function discovery and control flow with jump-table sizes proven, byte coverage, the lifter (integer, scalar SSE, x87 with precision control, string operations, calls, C++ exception frames), and the runtime headers lifted code compiles against.
- `recomp/src/game.hpp`: the one place for what the analysis establishes about the supported build (its SHA-256, the regions of `.text`, what is lifted, replaced or native, function alignment, conventions). Every table is empty: nothing is carried over from the other game. With nothing recorded the tools take the whole of `.text` as one lifted region and assume no alignment.
- A reader for Xbox disc images (`recomp/src/xiso.*`): the game partition at its offset in a full-disc dump or at the start of the file, the volume descriptor, the directory trees, every table validated. `qilin disc` lists an image and `qilin extract` copies files out of it; every other command takes the game as an image, an extracted folder or `default.xbe`.
- `qilin info` prints the executable's SHA-256 and whether it is the supported build; once the hash is recorded, another build is refused (exit 4) unless `--any-build` is given.
- `qilin imports`: the kernel imports by name (nxdk's export list, CC0); an ordinal the kernel doesn't export is an error.
- `qilin align`: where directly-called functions start, modulo 16, per code section.
- `Analyse game.bat` (Windows): builds `qilin` and writes the first analysis of your copy to `analysis-out\`.
- Tests without game files: the unit tests, the disc reader on well-formed and malformed images, and the `qilin` tool run on the synthetic XBE.
- CI on six configurations (Linux x64 with GCC 14 and Clang 19, Linux ARM64, macOS ARM64 and x64, Windows x64), warnings as errors, compiler messages as annotations.

### Changed (from the sister project's code)
- The coverage unit test pins the exact accounting of the synthetic `.text`; before, its region didn't fit the section and no unknown byte was ever counted.

[0.1.0]: https://github.com/Qilin1066/BarbieWildHorseRescue--QilinRecomp/commits/main

