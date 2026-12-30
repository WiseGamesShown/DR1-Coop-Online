|DR1 Coop - two-player online co-op for Dead Rising (Steam, 2016 release)|
=========================================================================

[INSTALL]

  1. In steam: right-click Dead Rising > Manage > Browse local files. (or navigate to your Dead Rising folder by other means)
  2. Copy dinput8.dll, DRCoop.dll and DRCoop.ini into the Dead Rising folder.
  3. (Optional) download DeadRisingEx https://github.com/grimdoomer/DeadRisingEx and place DeadRisingEx.dll in the Dead Rising folder (adds performance and fixes)

[SET UP (DRCoop.ini)]
 
  - Host sets Mode=host, guest sets Mode=client
  - Both players need the same Password=
  - Connection, pick one:
      Steam (recommended): set Transport=steam
      Direct IP: Transport=udp. The host forwards UDP port 27420 (default port, can be changed)
  - HostAddress= host's IP address. (if choosing to play by Direct IP)	

[PLAY]

  -Host launches their game and loads a save (or creates a new game)
  -Guest opens steam overlay and clicks join game on the host.
  -If guest is joining over Direct IP, they simply wait on the main menu
  -The host's story progress will be sent and applied to all guest's save slots (non-permanent, see below)
  -Guest can load their save/continue their game and will load in accordingly to the host's game!
  
[SAVES]

 - When the host first loads his game, his story progress will be loaded onto all guest's save slots (this is not permanent)
 - A copy of your current saves will be made on first time run of the mod and saved in DRCoop-backups in the Dead Rising folder. If you wish to
  restore these saves, the location they go to is Steam\userdata\<your Steam account number>\427190\remote
 - Want separate saves for different people? The mod already backs up your original saves (see above), but only once, so saves you
  make after that aren't in it. Before starting over with someone new, copy the files in the remote folder above somewhere safe, and
  turn off Steam Cloud for Dead Rising (right-click the game > Properties > General) or Steam may put your old saves back.
 - Level, PP, skills and items will save/load as a guest, but it will NOT overwrite your story progress.
  
[UNINSTALL]

 - Delete dinput8.dll, DRCoop.dll, DRCoop.ini

[CREDITS]

  DR1 Coop by WiseGamesShown and Claude Code (Fable 5.2 and Opus 5.5). 
  Free for any use (The Unlicense, public domain).
  Thanks to DeadRisingEx by grimdoomer for SDK
  github repos coop-anything by cranebeaker and universal-modder by rehan-remade.
  Not affiliated with Capcom. You need your own copy of Dead Rising (2016 PC release).
