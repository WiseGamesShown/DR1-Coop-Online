# Building

You need Windows and Visual Studio 2022 or its Build Tools, with "Desktop development with C++". Nothing is downloaded.

Run `build.bat`. The mod is then in `dist\`: copy those files into the Dead Rising game folder.

`build.bat dev` builds the mod with its test tools into `dist-dev\`. They stay off until you add a `[Test]` section to
`DRCoop.ini`, for example with `DebugKeys=1`.

| Folder | What |
|---|---|
| `src\loader` | `dinput8.dll`: passes DirectInput through, checks the game build, loads the mod |
| `src\drcoop` | `DRCoop.dll`: the mod |
| `src\net` | encryption, session, reliable messages, UDP and Steam P2P |
| `install` | the settings file and the readme that go with it |

The mod works only with the Steam build "Master Oct  6 2016 23:23:44". Comments that point to `notes`, `tools` or `tests`
mean our own working files, which are not in this repository.
