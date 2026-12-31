# Slender Online

Mod voor **Slender: The Eight Pages** (Unity 3.5.5f3, 32-bit, Windows): een eigen rustige launcher
plus een mod-laag die het spel geschikt maakt voor moderne schermen en framerates, zonder de
bestanden van het spel aan te raken.

- **Geen multiplayer.** Slender: The Eight Pages is een singleplayer-spel. In afwijking van de
  standaard GamesDev-afspraak (LAN + Steam) heeft Peter aangegeven dat dit spel geen multiplayer
  nodig heeft; `twofly.json` houdt `lan:false` / `steam:false`.
- **Geen originele spelbestanden in deze repo.** Spelers gebruiken hun eigen, legaal verkregen
  kopie van het spel.

## Wat het doet

- **Launcher** (`slender_launcher.exe`, GUI, DPI-bewust): kies resolutie (1280x720 t/m 3840x2160,
  incl. ultrawide 3440x1440 en 3840x1600), weergavemodus (windowed / borderless / fullscreen) en
  framerate (monitor-refresh / 60 / 100 / 144 / off); één PLAY-knop (Enter). De opties staan in
  `Documenten\My Games\Slender\config\launcher.ini`. Unity's "Slender Configuration"-dialoog wordt
  altijd overgeslagen.
- **Beeld**: de gekozen resolutie wordt een echte backbuffer/venster, niet uitgerekt. Windows
  DPI-schaling maakt het beeld niet wazig (het spelproces is PerMonitorV2). **Borderless** is een
  echt randloos venster over de monitor (`WS_POPUP`, geen titelbalk, rect = monitor). **Fullscreen**
  is een echte D3D9-exclusieve mode met automatisch herstel van de desktopresolutie.
- **Framerate**: standaard begrensd op de refresh rate van de monitor waar het venster op staat
  (QPC-pacer); de spelsnelheid verandert niet.
- **Versienummer**: klein rechtsonder in het hoofdmenu (`SLENDER MOD V0.3.2`).
- **State**: alles in `Documenten\My Games\Slender\` (`config\launcher.ini`,
  `config\playerprefs.txt`, `logs\`, `cache\`, `saves\`). Niets naast de exe, niets in het register.
- **Self-update**: de launcher kijkt bij het starten naar de nieuwste release van
  `patatties/slender-online`, verifieert SHA-256 van de downloads en werkt de mod en zichzelf bij.
  Offline of uitgesteld (Options → Defer updates): gewoon starten.
- **VFS (v0.3.0+)**: in de repack (`Slender.exe`) staan de vanilla-bestanden ruw in de exe; alleen
  de loader-subset (±23 MB) gaat naar `%TEMP%\Slender-online`. De DLL serveert de rest
  (`sharedassets0.assets`, 100,7 MB) rechtstreeks uit de exe via de VFS-hooks. De launcher geeft de
  exe door met `--vfs-exe <pad>`. Zonder die optie (de losse mod-route via TwoFly) leest de game
  gewoon uit de vanilla-map.

## Gebruiken

1. Start `launcher\slender_launcher.exe` uit de mod-map, of laat TwoFly het spel starten.
2. Kies desgewenst resolutie/modus/framerate en druk op PLAY (of Enter).

Vanaf de opdrachtregel:

```
slender_launcher.exe [--game "<pad>\Slender - The Eight Pages.exe"] [--no-ui]
                     [--res 3440x1440] [--windowed|--borderless|--fullscreen]
                     [--fps refresh|60|100|144|off] [--no-update] [--vfs-exe <repack.exe>]
slender_launcher.exe --update-only [--no-ui]      # headless updaten (TwoFly UPDATE)
```

Testmodus (nooit fullscreen, nooit geluid, venster offscreen, geen invoer grijpen):

```
slender_launcher.exe --game "<pad>\Slender - The Eight Pages.exe" --state <teststate>
  --shots <map> --shot-at 5 --run-seconds 8 --test --windowed --mute --no-input-capture --res 1280x720
```

## Bouwen

Nodig: llvm-mingw (i686) in `..\..\_tools\llvm-mingw` (of `SLENDER_LLVM=<pad>`), Git Bash. Geen cmake.

```
./build.sh                 # -> ..\work\build\slender_mod.dll + slender_launcher.exe
./build.sh <uitmap>        # eigen outputmap
```

`VERSION` is de semver van de mod; de launcher-exe krijgt die als FileVersion/ProductVersion
(`src/launcher/launcher.rc.in` + `launcher.manifest` met PerMonitorV2).

## Release klaarzetten

```
powershell -ExecutionPolicy Bypass -File tools\release.ps1
```

Zet in `..\work\release\<versie>\` klaar (publiceert niets):

| Asset | Inhoud |
|---|---|
| `slender-mod-<ver>.zip` | mod-pakket: `launcher/slender_launcher.exe`, `launcher/slender_mod.dll`, `launcher/twofly.json`, `README.md` |
| `slender-launcher-<ver>.exe` | losse launcher-exe voor de in-place self-update |
| `slender-repack-stub-<ver>.exe` | stub-deel voor de repack self-update (onze eigen code; wordt meegebouwd in `..\repack`, nooit in deze repo) |
| `twofly.json` | manifest van deze versie |
| `checksums.txt` | SHA-256 van elk asset (ook `twofly.json`) |
| `release-notes-v<ver>.txt` | kopie van de release notes (tekst voor de GitHub-release) |

Een GitHub-release is pas zichtbaar voor de updater als hij **niet** als prerelease of draft is
gemarkeerd (`releases/latest`).
Zet dezelfde release direct na de GitHub-release, nooit ervoor, op de ondertekende updatelijst:
`python C:\DEV\GamesDev\_tools\r2\updates.py publish slender-online`.

## Bronindeling

```
VERSION                     semver van de mod
twofly.json                 TwoFly-manifest (entry launcher/slender_launcher.exe)
build.sh                    bouwt DLL + launcher (llvm-mingw i686)
src/launcher/launcher.cpp   GUI-launcher, instellingen, injectie, testmodus
src/launcher/update.cpp     self-update (ondertekende updatelijst, dan GitHub; SHA-256, in-place exe-vervanging)
src/hook/state_hooks.cpp    bestands-, registry-, dialoog- en audiohooks
src/hook/d3d9.cpp           D3D9/Ex-hooks, resoluties, venstermodi, pacer, overlay, screenshots
src/hook/dllmain.cpp        DLL-init, DPI, crash-logging, detach
src/hook/vfs.cpp            VFS: vanilla-bestanden uit de repack-exe (trailer/index, virtuele handles)
docs/design.md              ontwerp en gemeten gedrag
release-notes/              release notes per versie
tools/release.ps1           release-assets klaarzetten
```

## Status

- v0.2.0 — productie-mod: launcher, resoluties/ultrawide, framerate-begrenzing, stateless state,
  versienummer in het hoofdmenu, self-update.
- v0.3.0 — VFS-hooks (repack-route), `--vfs-exe` + readiness-gate in de launcher, geforceerde
  ScreenManager-resolutie op een verse state, release met `slender-repack-stub-0.3.0.exe`.
- v0.3.2 — signed: `tools/release.ps1` signs our own programs before packing. The repack is `Slender.exe` (the signed starter of the
  release) + `Slender.dat` (the game); the first start after the update splits the old big exe by a rename.
- v0.3.1 — live fixes: borderless venster echt randloos (stijl/rect hertoegepast op de eigenaar-
  thread) en geen strepen meer in fullscreen (D3D9-mode-lijst alleen geldig geënumereerde modes;
  ScreenManager-waarden altijd geforceerd bij lezen én schrijven).
- Repack: lokaal `C:\DEV\GamesDev\slender\repack\` → `dist\Slender.exe` (één exe, geen .bin).

Slender: The Eight Pages is een handelsmerk van de respectievelijke eigenaren. Dit is een
onofficieel fanproject zonder banden met de rechthebbenden.
