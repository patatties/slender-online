# Slender Online (mod)

Mod voor **Slender: The Eight Pages** (Unity 3.5.5f3, 32-bit, Windows).

- `src/launcher/launcher.cpp` — GUI-launcher: start de game suspended, injecteert
  `slender_mod.dll` via `CreateRemoteThread(LoadLibraryW)`, wacht en ruimt op (job object).
- `src/hook/` — geïnjecteerde DLL:
  - `state_hooks.cpp` — bestands- en registry-hooks (state naar `Documenten\My Games\Slender\`),
    dialoog-skip (Unity ScreenSelector), mute.
  - `d3d9.cpp` — D3D9-hooks: Direct3D9Ex-fallback (nodig op verborgen/occludeerde desktops),
    managed-pool-emulatie, Present/Reset, versie-overlay, screenshots.
  - `iat.cpp`, `log.cpp`, `dllmain.cpp`.
- `build.sh` — bouwt met llvm-mingw (i686): `work\build\slender_mod.dll` + `slender_launcher.exe`.

## Bouwen

```
./build.sh              # vanaf Git Bash, gebruikt ..\..\_tools\llvm-mingw
```

## Testen (windowed, muted, geen invoer kapen)

```
slender_launcher.exe --game "<pad>\Slender - The Eight Pages.exe" ^
  --dll "<pad>\slender_mod.dll" --state "<teststate>" --log "<launcher.log>" ^
  --shots "<shotmap>" --shot-at 5,10 --run-seconds 14 --test
```

Testmodus: windowed 1280x720, venster offscreen geparkeerd, audio gemute, ScreenSelector-dialoog
overgeslagen, screenshots van de backbuffer en versie-overlay rechtsonder.

Status: analyse + PoC (v0.1.0). Zie `work/notes/design.md` voor het volledige ontwerp, de
bewezen resultaten en de vervolgfase (resoluties/ultrawide, DPI, VFS-repack, self-update).
