# Projectregels — Slender Online

Deze regels gelden voor al het werk aan het Slender-project (vaste naam `slender`). De basisregels
staan in `C:\DEV\GamesDev\AGENTS.md`; die gaan altijd voor.

## Plek

- Mod (deze repo, `patatties/slender-online`): `C:\DEV\GamesDev\slender\mod\`
- Repack (lokale git zonder remote, gaat nooit naar GitHub): `C:\DEV\GamesDev\slender\repack\`
- Werkbestanden, testkopieën, tussen-builds, notities: `C:\DEV\GamesDev\slender\work\`
- Vanilla (alleen lezen): `C:\DEV\vanilla\slenderman\Slender v0.9.7\`
  (`Slender - The Eight Pages.exe`, sha256 `ce78bd4d359a3883eb9e3a0c75b8af2d48369269e92309f7a5bb34eb77040a7c`)
- Eindproduct: `repack\dist\Slender.exe` (één exe, geen `.bin`); de kopie in
  `OneDrive\Games\Games\Slender\Slender.exe` zet de gebruiker of de coördinator na akkoord neer.
- Instellingen, saves en logs: `Documenten\My Games\Slender\` (`config`, `saves`, `logs`, `cache`)

## Het spel

- Slender: The Eight Pages, Unity 3.5.5f3 Standalone Player (Mono, 32-bit), D3D9.
- **Geen multiplayer.** In afwijking van AGENTS 5.2 heeft Peter expliciet gezegd dat Slender geen
  LAN/Steam/lobby-browser nodig heeft; `twofly.json` houdt `lan:false` en `steam:false`.
- De game gebruikt uitsluitend PlayerPrefs (registry) en geen savebestanden. De mod leidt dat naar
  `config\playerprefs.txt`.

## Werkwijze

- **Coördinator:** ontwikkelt niets zelf, zet groter werk uit naar sub-agents en blijft beschikbaar
  voor overleg.
- **Werkmap:** schrijf alleen in `slender\mod\`, `slender\work\` en `slender\repack\`.
  Nooit in `C:\DEV\vanilla`.
- **Releases:** alleen via de aparte release-sub-agent. Andere agents maken geen tags of releases.
- **Issues:** monitor `patatties/gamesdev-tracker` (labels `game:slender`, `from:twofly`) en de
  issues van `patatties/slender-online`.
- **TwoFly:** `twofly.json` in de root van `mod\` (en in `repack\`), entry `launcher/slender_launcher.exe`
  (repack: `Slender.exe`).

## Testen

- Altijd windowed, gedempt (mute), venster offscreen geparkeerd (`--park`), zonder muis of
  toetsenbord te grijpen; nooit de gebruiker storen.
- Test altijd op een kopie van vanilla in `work\test\...`; vanilla blijft sha256-identiek.
- Testmodus: `slender_launcher.exe --test --windowed --mute --no-input-capture --res WxH
  --run-seconds N --shots <map> --shot-at 5 --state <geïsoleerde state>`. Testmodus start geen UI
  en verandert onthouden instellingen niet. De repack kent dezelfde switches.
- Gecontroleerde quits: `WM_CLOSE` naar het gamevenster moet exitcode 0 geven.
- Op de verborgen testdesktop faalt legacy D3D9; de hooks vallen dan terug op D3D9Ex. Leg een
  crash of vreemd gedrag altijd vast in `work\notes\` met logs en screenshots.

## Mod en build

- **Bouwen:** `./build.sh` (Git Bash, llvm-mingw i686 uit `..\..\_tools\llvm-mingw`, geen cmake).
  Output: `work\build\slender_mod.dll` + `work\build\slender_launcher.exe`.
- **Repack:** `repack\build.sh` bouwt mod + stub + packer → `repack\dist\Slender.exe`.
- **Versie:** `VERSION` is de semver van de mod; de launcher toont hem in het venster, in de
  exe-resource (FileVersion/ProductVersion) en de DLL tekent `SLENDER MOD V<versie>` klein
  rechtsonder in het hoofdmenu.
- **Self-update:** de launcher en de repack-stub kijken bij het starten eerst op de ondertekende
  updatelijst (`src/common/updatelist.h`), dan naar `releases/latest` van `patatties/slender-online`, verifiëren SHA-256 via `checksums.txt` en passen de mod (en stub) toe.
  De release-assets heten `slender-mod-<ver>.zip`, `slender-launcher-<ver>.exe`,
  `slender-repack-stub-<ver>.exe`, `checksums.txt`, `twofly.json` en `release-notes-<ver>.txt`; die
  namen liggen vast in `src/launcher/update.cpp` en `tools/release.ps1`.
- **VFS (repack):** de vanilla-bestanden staan ruw in de exe; alleen de loader-subset (±23 MB) gaat
  naar `%TEMP%\Slender-online` en verdwijnt na afsluiten; `sharedassets0.assets` wordt via de
  VFS-hooks in `slender_mod.dll` uit de exe gelezen (alleen met `SLENDERMOD_VFS_EXE`).

## Schermen en framerate

- Resoluties: 1280x720 t/m 3840x2160, plus virtuele ultrawide-modi (o.a. 3440x1440 en 3840x1600).
  De gekozen resolutie is een echte backbuffer; niet uitrekken (Unity 3.5-projectie is verticaal).
- Weergavemodus: `windowed`, `borderless` (randloos venster over de monitor, geen exclusieve mode)
  en `fullscreen` (D3D9 exclusief, met terugval op windowed).
- Framerate: standaard begrensd op de refresh van de monitor van het venster (QPC-pacer, hybride
  Sleep+spin), instelbaar op 60/100/144/off. De spelsnelheid mag niet veranderen.

## Publieke repo

- Commit nooit vanilla-bestanden of ander auteursrechtelijk beschermd materiaal. Alleen eigen code,
  tools en documentatie. Spelers gebruiken hun eigen kopie van het spel.
- Gerepackte exe's en het originele icoon gaan nooit naar de mod-repo (de stub-asset met icoon staat
  alleen als los release-asset op GitHub, zoals bij de andere games).

## Elke wijziging: doel, toets en bewijs

Geldt voor elke wijziging aan deze game, groot of klein (volledige uitleg:
`C:\DEV\GamesDev\AGENTS.md` §8b). Leg vóór je begint vast in `work\notes\<onderwerp>.md` en in de
commit-beschrijving, en voer het na de wijziging uit: doel, toets, bewijs. **Klaar = doel
vastgelegd + toets uitgevoerd + bewijs geleverd.**

## Prestaties: hoge fps, geen haperingen, weinig vertraging

Kerneis voor elke game, op Windows én op de Mac (volledige eis, grenzen en meetwijze: `C:\DEV\GamesDev\AGENTS.md` 5.5).

- Beeldbudget = 1000 / Hz van het scherm. p99 van de frametijd blijft daarbinnen; na het laden geen enkele frame boven 50 ms; hooguit 1 beeld in de wachtrij.
- Nooit trager dan het origineel of de vorige release. Raakt een wijziging beeld, invoer, geluid, laden, hooks of runtime, meet dan vóór en na op dezelfde vaste route: 1% low, p95, p99 en langste frame, niet alleen de gemiddelde fps.
- De mod kiest zelf de goede instellingen; de speler hoeft niets in te stellen. Meet eerst de oorzaak, repareer dan pas.
- Leg de uitkomst vast in `work\notes\prestaties.md` van deze game.
