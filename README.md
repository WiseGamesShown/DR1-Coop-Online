# DR1 Coop

Two-player online co-op for **Dead Rising** (Steam, 2016 PC release). Each player runs their own game; the host's game
runs the world and the story.

[Download the latest release](../../releases/latest).

**You need:** the 2016 Steam version of Dead Rising on both PCs (not the Deluxe Remaster), and the same version of the mod.

**Languages:** English, Japanese, French, German, Italian, Spanish and Russian

![Two players in a convertible next to the convicts' jeep in Leisure Park](.github/images/convicts.webp)

## Features

- The same zombies, psychopaths, survivors, clock and story on both screens
- Better than DR2! Your partner is a second Frank with his own level, PP, skills, clothes, even keeps his items!
- Out of health = downed. Your partner revives you by using food on you (60 seconds)
- Doors open when both players are at them, so you are always in the same area
- Ride together: passenger seat in cars, back seat on the motorcycle
- Your own story progress is kept when you join someone else's game and save
- Steam (no port forwarding) or Direct IP, encrypted with a password

![Two players fighting Larry in the meat processing area](.github/images/larry.webp)

![Shooting the XM3 prototype tank with the mounted machine gun](.github/images/tank.webp)

## Install

1. In Steam: right-click Dead Rising > Manage > Browse local files.
2. Copy `dinput8.dll`, `DRCoop.dll` and `DRCoop.ini` from the zip into that folder.
3. Optional: [DeadRisingEx](https://github.com/grimdoomer/DeadRisingEx) by grimdoomer adds performance and fixes. Put
   `DeadRisingEx.dll` in the same folder.

To uninstall, delete the three files.

## Set up

Before you start the game, both players open `DRCoop.ini` in the game folder with Notepad and change a few lines:

1. The player who hosts sets `Mode=host`. The player who joins sets `Mode=client`.
2. Make up a password and both type the same one after `Password=`. It won't connect without one.
3. To play over Steam, leave `Transport=steam` as it is. That's all, save the file and you're ready.

To play over Direct IP instead, both set `Transport=udp`. The host forwards UDP port 27420 in their router, and the guest
types the host's IP address after `HostAddress=`.

## Play

1. The host starts the game and loads a save or starts a new game.
2. The guest starts their game, opens the Steam overlay and clicks Join Game on the host. With Direct IP the guest just
   waits at the main menu for the host to load.
3. The guest receives the host's save progress and it loads the story progress to all save slots (this is not
   permanent).
4. The guest loads any save (his own character, the host's story).

Press HOME to toggle ping at the bottom left of your screen.

## Save Backup

The mod copies each of your save files once from `Steam\userdata\<your Steam account number>\427190\remote` (your Steam
Cloud saves) into `DRCoop-backups` in the game folder. As a guest, only your level, PP, skills and items are saved; your
own story progress stays. More in the zip's `README.txt`.

## Questions

- **More than two players?** No.
- **Can I bring my own character?** Yes. The guest keeps his own level, PP, skills, items and clothes. The story comes from
  the host.
- **Can I still play alone without removing the mod?** Yes, with `Mode=off`.
- **Does it work with other mods?** Only DeadRisingEx has been tested.

## Known issues

- The guest can't reliably lead a survivor by the hand. Carrying one works for both players
- Infinity Mode is still experimental and needs some fixes (play at your own risk)

## Credits

- DR1 Coop by WiseGamesShown and Claude Code
- [DeadRisingEx](https://github.com/grimdoomer/DeadRisingEx) by grimdoomer: what we know of the game's structures started
  there. Not included
- Ideas from [coop-anything](https://github.com/cranebeaker/coop-anything) by cranebeaker and
  [universal-modder](https://github.com/rehan-remade/universal-modder) by rehan-remade

Free for any use ([The Unlicense](LICENSE)). To build it yourself, see [BUILDING.md](BUILDING.md).

Not affiliated with Capcom. You need your own copy of Dead Rising.
