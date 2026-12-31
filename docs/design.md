# Slender Online — ontwerp (v0.3.0)

Mod voor **Slender: The Eight Pages** (Unity 3.5.5f3 Standalone Player, Mono, 32-bit, D3D9).
De mod is een losse laag bovenop de vanilla-installatie: de vanilla-bestanden worden nooit
aangepast en er komt niets naast de exe. Alle state gaat naar `Documenten\My Games\Slender\`.

Bevat bewust **geen multiplayer** (singleplayer-spel; op verzoek van Peter).

## 1. Opbouw

```
slender_launcher.exe      GUI-launcher (PE subsystem 2, PerMonitorV2, FileVersion/ProductVersion)
slender_mod.dll           injectie-DLL: state-hooks + D3D9-hooks + overlay + pacer
```

Launcher-flow:

1. Instellingen lezen uit `Documenten\My Games\Slender\config\launcher.ini` (of `--state <dir>`).
2. `.old`-launcher van een vorige self-update opruimen.
3. Self-update (AGENTS §6): eerst de ondertekende updatelijst, anders `GET https://api.github.com/repos/patatties/slender-online/releases/latest`
   (samen hooguit ongeveer 9 s wachten op stille of trage servers). Nieuwere versie → `checksums.txt`, `slender-mod-<ver>.zip` en (als de release
   die heeft) `slender-launcher-<ver>.exe` downloaden, elke SHA-256 verifiëren tegen
   `checksums.txt` (ontbrekende regel of mismatch = weigeren), zip uitpakken naar
   `cache\mod\<ver>\` (via `%SystemRoot%\System32\tar.exe`) en de launcher-exe in-place vervangen:
   eigen exe → `.old`, nieuwe exe neerzetten, herstarten met de originele argv + `--after-update`,
   exitcode doorgeven. `.old` wordt bij de volgende start verwijderd. Offline/404/HTTP-fout: gewoon
   starten. Log: `logs\update.log`.
4. Spel zoeken: `--game`, `SLENDER_GAME`, of `Slender - The Eight Pages.exe` naast de launcher /
   een map hoger / twee mappen hoger (de release-zip heeft `launcher\slender_launcher.exe`).
   De exe-hash wordt gecontroleerd (`ce78bd4d…40407a7c`); bij een andere build start het spel
   zonder mod en staat de mismatch in het log.
5. GUI-venster (tenzij `--no-ui` / `--test` / `--update-only`): 520x360 logische px, geschaald
   met de echte DPI (`GetDpiForSystem`/`GetDpiForWindow`, `WM_DPICHANGED`), donkere Slender-look.
   Hoofdscherm: SLENDER / THE EIGHT PAGES · MOD V0.2.0, RESOLUTION (‹ 1920 × 1080 ›), DISPLAY
   (WINDOWED / BORDERLESS / FULLSCREEN), FRAME RATE (MONITOR REFRESH (60 HZ) / 60 / 100 / 144 / OFF),
   PLAY (Enter), OPTIONS. Options-overlay: alleen "Defer updates" + pad naar de ini. Resoluties:
   1280x720, 1600x900, 1920x1080, 1920x1200, 2560x1080, 2560x1440, 3440x1440, 3840x1600, 3840x2160
   (+ de huidige desktopresolutie); niet door de monitor gerapporteerde modi staan als "virtual"
   en worden door de DLL alsnog als echte backbuffer gemaakt.
6. Spel starten: `CreateProcessW(CREATE_SUSPENDED)` → `VirtualAllocEx/WriteProcessMemory/
   CreateRemoteThread(LoadLibraryW)` (3 pogingen) → `ResumeThread`; job object met
   `KILL_ON_JOB_CLOSE`; wachten en de exitcode doorgeven. De DLL wordt gekozen in deze orde:
   `--dll`, nieuwste `cache\mod\<ver>\` die nieuwer is dan de launcher zelf, anders naast de exe.
7. De launcher zet de keuzes als omgevingsvariabelen voor de DLL: `SLENDERMOD_LOG`,
   `SLENDERMOD_STATE_DIR`, `SLENDERMOD_RES`, `SLENDERMOD_MODE`, `SLENDERMOD_FPS`,
   `SLENDERMOD_PARK`, `SLENDERMOD_MUTE`, `SLENDERMOD_NOINPUT`, `SLENDERMOD_TEST`,
   `SLENDERMOD_SHOT_DIR`, `SLENDERMOD_SHOT_AT`, `SLENDERMOD_D3D9EX`.
   Het spel krijgt `-screen-fullscreen 0|1 -screen-width W -screen-height H -logFile <state>\logs\unity_output_log.txt`.

### Command-line switches (TwoFly, tests)

| Switch | Betekenis |
|---|---|
| `--game <exe>`, `--dll <dll>`, `--state <dir>`, `--log <file>` | paden forceren (state geïsoleerd) |
| `--res WxH`, `--windowed` / `--borderless` / `--fullscreen`, `--mode <m>`, `--fps refresh\|60\|100\|144\|off` | keuzes overschrijven (niet opgeslagen) |
| `--test` | testmodus: geen UI, windowed op `--res` (default 1280x720), gedempt, venster offscreen geparkeerd, screenshots, geen update-check (tenzij `--update-api`/`--update-only`) |
| `--park`, `--mute`, `--no-input-capture` | los aan te zetten in productie-runs/tests |
| `--shots <dir>`, `--shot-at 5,10`, `--run-seconds N` | backbuffer-BMP's op seconden na eerste Present; na N s netjes termineren |
| `--no-ui` | geen launchervenster, direct starten (TwoFly) |
| `--update-only` | alleen updaten, daarna exitcode 0 (bijgewerkt/up-to-date/offline), 1 (geweigerd), 2 (uitgesteld/`--no-update`) |
| `--no-update`, `--defer-update` | update overslaan |
| `--update-api <url>` of `SLENDER_UPDATE_API` | andere API-basis (lokale fake-GitHub-test) |
| `--after-update` | intern: deze exe is zojuist vervangen; `.old` opruimen, niet opnieuw checken |
| `--ui-park`, `--ui-shot <bmp>`, `--ui-screen main\|options\|reslist` | launcher-UI offscreen parkeren / als BMP renderen (visuele tests zonder venster op het scherm) |
| `--d3d9ex` | D3D9Ex-fallback geforceerd |

## 2. State-hooks (`src/hook/state_hooks.cpp`)

IAT-patch van de main module (geen andere modules):

- **Bestanden**: `CreateFileW/A`, `CreateDirectoryW`, `GetFileAttributesW`, `DeleteFileW`,
  `MoveFileExW`, `CopyFileW`, `FindFirstFileW/A`. Schrijf-intent binnen de gamemap wordt omgeleid:
  `_Data\output_log.txt` → `logs\unity_output_log.txt`, overige paden → `cache\<rel>`;
  `DeleteFileW` in de gamemap wordt nooit echt uitgevoerd. Lezen blijft gewoon uit vanilla.
- **Registry** (PlayerPrefs): `RegOpenKeyExW/A`, `RegCreateKeyExW/A`, `RegQueryValueExW/A`,
  `RegSetValueExW/A`, `RegDeleteValueW/A`, `RegCloseKey`. De subtree
  `HKCU\Software\Parsec Productions\Slender` is een fake handle met een file-backed store in
  `config\playerprefs.txt` (regels `K\t<key>` en `V\t<key>\t<name>\t<type>\t<hex>`). Het echte
  register wordt niet geschreven; andere sleutels worden alleen gelogd en doorgegeven.
- **Audio**: `waveOutOpen`/`waveInOpen` (WINMM) geven `MMSYSERR_NOMEM` bij mute.
- **Dialoog**: `DialogBoxParamA/W` wordt altijd direct `IDOK` — Unity's "Slender Configuration"
  (ScreenSelector) verschijnt nooit; de launcher levert de beeldinstellingen. Ook als TwoFly de
  launcher start zonder `--test`.
- **DPI**: de DLL zet in `DllMain` (proces nog suspended) PerMonitorV2
  (`SetProcessDpiAwarenessContext(-4)`, fallback shcore/`SetProcessDPIAware`) zodat Windows het
  1280x720-venster niet opschaalt/uitsmeert op een geschaald bureaublad.
- **Afsluiten**: alle hooks kijken eerst naar `g_active` (atomair, `volatile LONG`); in
  `DLL_PROCESS_DETACH` gaat die op 0. Een Quit via het menu of `WM_CLOSE` geeft exitcode 0, het
  proces verdwijnt en `mod.log` toont `=== detach (hooks disabled) ===`. De Ex-reapply-thread
  stopt na 2,5 s (leeft niet tot proces-exit).

## 3. D3D9-hooks (`src/hook/d3d9.cpp`)

Unity 3.5 laadt `d3d9.dll` via `LoadLibraryA` + `GetProcAddress("Direct3DCreate9")`. De DLL hookt
dat en patcht de vtable van het `IDirect3D9`/`IDirect3DDevice9`-object.

**D3D9Ex-fallback (nodig op verborgen/geoccludeerde desktops en bij falende legacy-D3D9)**:
`Direct3DCreate9` levert het legacy-object; daarnaast maakt de DLL één `IDirect3D9Ex` (`g_ex`).
Alle capability-queries en `CreateDevice`/`CreateDeviceEx` proberen eerst legacy en herhalen bij
falen dezelfde aanroep met `g_ex` als `this` via de bewaarde originele functiepointer
(nooit `g_ex->methode()`, want legacy en Ex delen één vtable → recursie). Bij Ex-fallback worden
`D3DPOOL_MANAGED`-textures/VB/IB omgezet naar `D3DPOOL_DEFAULT` + `D3DUSAGE_DYNAMIC`
(`D3DPOOL_DEFAULT` is dan de enige geldige pool). Slot 20 is `CreateDeviceEx`, 17–19 zijn de
Ex-mode-methoden.

**Resoluties/ultrawide**: `GetAdapterModeCount(Ex)`, `EnumAdapterModes(Ex)`,
`GetAdapterDisplayMode(Ex)` geven naast de echte adaptermodi de virtuele modi 2560x1080, 3440x1440
en 3840x1600 (en 3840x2160 waar de monitor die niet meldt). De gekozen modus gaat via
`SLENDERMOD_RES`/`SLENDERMOD_MODE`/`SLENDERMOD_FPS` naar `ApplyPresentSettings`:
- `windowed`: `Windowed=TRUE`, backbuffer = gekozen resolutie; venster met rand, clientmaat =
  resolutie, gecentreerd op de monitor (`ApplyWindowMode`).
- `borderless`: `Windowed=TRUE`, backbuffer = monitorformaat; randloos `WS_POPUP`-venster over de
  monitor (geen exclusieve mode; de resolutie van Windows verandert nooit).
- `fullscreen`: `Windowed=FALSE`, backbuffer = gekozen resolutie; faalt `CreateDevice` dan volgt
  automatisch een windowed poging (geen zwart scherm).
- `PresentationInterval = IMMEDIATE` wanneer de pacer aan staat (anders driver-vsync);
  `FullScreen_RefreshRateInHz = 0`.
- `Reset` past dezelfde regels toe, zodat een latere moduswissel van de engine de keuze niet
  ongedaan maakt.

**Framerate-pacer**: in `hPresent` vóór de echte Present: `PaceFrame()` wacht tot de volgende
QPC-deadline (hybride `Sleep` tot 1,2 ms vóór de deadline + spin), periode `1/cap`. `cap` =
`SLENDERMOD_FPS` (60/100/144) of bij `refresh` de refresh rate van de monitor waar het venster op
staat (`MonitorFromWindow` → `EnumDisplaySettings(ENUM_CURRENT_SETTINGS)`, elke 500 ms opnieuw);
`off` zet de pacer uit. Loopt de deadline meer dan 2 frames achter (alt-tab, screenshot), dan
resynchroniseert de pacer in plaats van frames in te halen. De pacer beïnvloedt alleen het
Present-tempo; Unity's `Time.deltaTime` blijft de klok van de spelsnelheid.

**Overlay**: `SLENDER MOD V<versie>` in een zelfgetekende 5x7-pixelfont (`DrawPrimitiveUP`,
`XYZRHW|DIFFUSE`, geen `d3dx9_36.dll`) rechtsonder in elke frame; schaal 2 (≤900p), 3 (1080p) of
4 (≥1440p), marge 16/28 px, alpha 200. De tekst staat onder de menukolom (die linksboven zit) en
raakt de START-knop/menu's nooit.

**Screenshots/heartbeat** (test): `--shot-at` seconden na de eerste Present: backbuffer →
`GetRenderTargetData` → 24-bits BMP; elke 5 s een fps-regel in `mod.log`
(`present: N total, X fps over 5.0s, backbuffer WxH, mode=M, cap=C`).

**Venster parkeren** (`--park`/`--test`): `WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW` en
`SetWindowPos(-32000,-32000)` met `SWP_NOACTIVATE`, dus geen flits en geen focus.

## 4. Getest gedrag (v0.2.0)

Alle cijfers en screenshots staan in `C:\DEV\GamesDev\slender\work\notes\v0.2.0.md` §3.
Samengevat: hoofdmenu bereikt op 1280x720, 1920x1080 en 3440x1440 met leesbare overlay; menu
ligt op alle resoluties op dezelfde pixelmaat (niet uitgerekt); fps 59,5 (refresh, 60 Hz monitor),
59,2 (60), 97,7 (100), 140,4 (144), 765,9 (off); state in `My Games`, registry onaangeroerd,
vanilla sha256-identiek; self-update (fake GitHub) toegepast/geweigerd/offline getest; Quit met
exitcode 0.

## 5. Open punten / volgende fase (stand v0.2.0; in v0.3.0 opgelost — zie §6)

- **Repack**: één `Slender.exe` (123,8 MB vanilla past ruim onder 2 GiB) met stub + mod-blob +
  ruwe vanilla-stream + index/trailer. Alleen de loader-subset (exe, `Mono\mono.dll`, `Mono\etc`,
  `Managed\*.dll`, `mainData`, `Resources\unity default resources`, config) fysiek naar
  `%TEMP%\Slender-online`; `sharedassets0.3.assets` (100,7 MB) via VFS uit de exe.
- **VFS-aandachtspunten**: main-IAT (`CreateFile*`, `CreateFileMapping*`, `MapViewOfFile*`,
  `GetFileSize*`, `SetFilePointer*`, `FindFirst*`, `GetFileAttributes*`) en de eigen IAT van
  `Mono\mono.dll` (Ansi-varianten) voor de managed assemblies; virtuele handles moeten echte
  disk-handles zijn.
- **Fullscreen/borderless** zijn in v0.2.0 alleen op de device-parameters getest (zie §4 van
  `work\notes\v0.2.0.md`): een exclusieve fullscreen-run en een borderless-venster dat de monitor
  bedekt zijn niet live op Peters desktop gecontroleerd (laptop in gebruik).
- **Hor+ in de 3D-wereld**: de menu's zijn niet uitgerekt en de backbuffer is echt 3440x1440;
  Unity 3.5 gebruikt een verticale FOV (Hor+), maar een level is nog niet op 3440x1440 gespeeld.
- **Legacy D3D9 op een gewone desktop**: de Ex-fallback is op deze machine altijd actief; op een
  machine met werkende legacy-D3D9 is de fallback-code hetzelfde pad maar minder vaak belast.


## 6. v0.3.0 — VFS-laag en repack-route

### Container (`Slender.exe`, lokaal gebouwd in `..\repack\`, nooit op GitHub)

```
[ stub PE (GUI, onze code) ][ mod blob ][ vanilla raw stream ][ vanilla index ][ Trailer ]
```

- **Trailer** (304 bytes, magic `SLNDRPK`, SHA-256-seal over alle velden): `overlaySize`, mod-offset/grootte/SHA-256, vanilla-stroom-offset/grootte/SHA-256, index-offset/grootte/SHA-256, `buildId`, aantal bestanden, ruwe vanilla-bytes, `repackVersion`, `modVersion`. `stubSize = fileSize - overlaySize`.
- **Index** (`SLNDIDX`): per vanilla-bestand pad (UTF-16), grootte, SHA-256, offset in de vanilla-stroom, stored (= grootte, ruw). **Mod blob** (`SLNDMOD`): dezelfde index + ruwe data voor `launcher\slender_launcher.exe`, `launcher\slender_mod.dll`, `launcher\twofly.json`, `README.md`.
- Waarom één exe: 123,8 MB vanilla is ruim onder 2 GiB → geen `.bin`-delen. De vanilla-stroom staat er ongechunkt in zodat de VFS direct `ReadFile`/mapping op absolute offsets kan doen (geen decompressie).

### Stub (`repack\src\stub.cpp`, GUI-subsysteem, geen console)

1. Zelfcontrole bij elke start: trailer-seal, mod-deel-SHA-256, vanilla-stroom-SHA-256, index-SHA-256 (samen ±0,1 s; fout → duidelijke melding in `logs\repack.log`, exitcode 12, geen spel).
2. Self-update (AGENTS 6.1): `GET {api}/repos/patatties/slender-online/releases/latest` (3 s timeout). Nieuwere tag dan `repackVersion` → `checksums.txt` + `slender-mod-<ver>.zip` + optioneel `slender-repack-stub-<ver>.exe`; elke download tegen `checksums.txt` (ontbrekende regel of mismatch = weigeren, exe blijft byte-identiek). Mod-zip wordt met `%SystemRoot%\System32\tar.exe` uitgepakt, in het geheugen tot mod-blob gemaakt en samen met de nieuwe stub + de bestaande vanilla-stroom + index tot een nieuwe exe geschreven (`Slender.exe.new` → `.old`/rename, `.old` bij volgende start weg), daarna herstart met alle oorspronkelijke argumenten + `--after-update`. De vanilla-stroom en index worden byte-identiek gekopieerd (nooit aangeraakt). Kan de stub zijn eigen map niet schrijven (read-only/Program Files), dan wordt de geverifieerde mod in `My Games\Slender\cache\mod\<ver>\` gezet en van daar geladen (gelogd). Offline/404: gewoon starten.
3. Mod-deel → `cache\mod\` (marker `cache\state\mod.txt` met versie + SHA), tenzij de cache-fallback al een nieuwere mod heeft.
4. **Loader-subset** (`IsLoaderFile`): `Slender - The Eight Pages.exe`, `_Data\Mono\*`, `_Data\Managed\*`, `_Data\mainData`, `_Data\Resources\unity default resources`, `_Data\PlayerConnectionConfigFile`, `_Data\ScreenSelector.bmp` — 26 bestanden, 23,0 MB, ±0,1 s — naar `%TEMP%\Slender-online` (lange padnaam via `GetLongPathNameW`). Een oudere `cache\game` wordt opgeruimd.
5. Start `cache\mod\launcher\slender_launcher.exe --game <temp>\Slender - The Eight Pages.exe --dll <mod>\slender_mod.dll --vfs-exe <eigen pad> --state <state> --no-update [argumenten]` in een job object, wacht, geeft de exitcode door en verwijdert `%TEMP%\Slender-online` (ook na een crash: bij de volgende start). `--extract-only`, `--verify`, `--repack-info`, `--update-only`, `--state`, `--no-update`, `--test`, `--no-wait` zijn stub-opties; de rest gaat naar de launcher. De stub heeft geen eigen venster (geen cmd, geen voortgangsvenster).

### VFS in `slender_mod.dll` (`src/hook/vfs.cpp`, alleen actief met `SLENDERMOD_VFS_EXE`)

- Init in `DllMain` (proces nog suspended): trailer + index uit de exe lezen, mod-deel/stroom/index-hashes verifiëren, kaarten opbouwen; daarna zet de DLL het named event `Local\SlenderHookReady_<pid>` (de launcher wacht daarop en breekt af met exitcode 7 als de VFS niet actief is).
- Hooks in de main-module-IAT (KERNEL32 + SHLWAPI): `CreateFileA/W`, `ReadFile`, `SetFilePointer(Ex)`, `GetFileSize(Ex)`, `GetFileInformationByHandle`, `CloseHandle`, `CreateFileMappingA/W`, `MapViewOfFile(Ex)`, `UnmapViewOfFile`, `GetFileAttributes(A/W/ExA/ExW)`, `FindFirstFile(A/W)`, `FindNextFile(A/W)`, `FindClose`, `CreateDirectoryA/W`, plus `SHLWAPI!PathFileExistsW`/`PathIsDirectoryW` (Unity controleert daar de aanwezigheid van `sharedassets0.assets`; zonder deze twee hooks crasht de engine op een verse start). `mono.dll`'s eigen IAT is niet nodig: `Mono\` en `Managed\` staan fysiek in de loader-subset.
- Virtuele handles zijn echte disk-handles naar de repack-exe (geen Event/synthetische waarden); reads/seek/size/mapping/find lopen via de tabellen in de DLL; `MapViewOfFile` kopieert het gevraagde bereik naar `VirtualAlloc`-geheugen (de engine gebruikt in de praktijk `ReadFile`). Kleine sequentiële reads gaan via een 64 KB read-ahead cache. Writes binnen de game-map worden (zoals in de losse mod) naar `My Games\Slender\{logs,cache}` omgeleid.
- `--test`/`--vfs-exe`-logging: `mod.log` toont `vfs active: root ..., 28 files in index, vanilla stream ...`, `vfs open ... sharedassets0.assets` (100.734.228 bytes), `vfs: integrity OK`.

### Schermresolutie op een verse state (bugfix in v0.3.0)

Unity leest bij start `Screenmanager Resolution Width/Height` en `Screenmanager Is Fullscreen mode` uit PlayerPrefs; met de overgeslagen "Slender Configuration"-dialoog waren die op een verse state-map ongebruikte geheugenwaarden (kon tot een verkeerde UI-indeling leiden: het menu werd op een gigantische "resolutie" getekend). De fake-registry in `state_hooks.cpp` beantwoordt die drie waarden nu met de launcher-keuze (`SLENDERMOD_RES`/`SLENDERMOD_MODE`), zodat het spel altijd met de gekozen resolutie begint; de device-parameters worden zoals voorheen in D3D9-hooks overschreven.

### Getest gedrag (v0.3.0)

Zie `..\work\notes\v0.3.0.md` en `..\work\notes\evidence\v0.3.0\`: repack vanaf een andere map op 1280x720/1920x1080/3440x1440 (hoofdmenu + `SLENDER MOD V0.3.0`), `%TEMP%\Slender-online` weg na afsluiten, vanilla sha256-identiek, beschadigde exe geweigerd, self-update (fake GitHub: mod+stub, mod-only, verkeerde hash, ontbrekende checksum, offline, echte API), read-only fallback, nette quit exitcode 0, losse mod-route regressie.
