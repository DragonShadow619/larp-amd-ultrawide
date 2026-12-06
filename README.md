Simply download the ZIP via the green "Code" button -> "Download ZIP" and unpack these files into your main CNF directory.

Supports every 21:9 and 32:9 resolution

Run `ultrawide-series-x.cmd` or `ultrawide-series-s.cmd` from the CNF folder to select the corresponding console profile. Both launchers read the game folder, FPS cap, memory budget, and add-ons from `options.ini`. Use `-Intro` to play the intro video or `-Check` to verify that the required files are present without launching the game.

The Series S launcher selects the original Series S profile through CNF. Both profiles share the ultrawide display and input code. After a run, `logs\play.log` records the selected profile and the ultrawide output size.

The mod discovers the code and data it needs when CNF loads the game image. Updates that preserve those signatures can work with the same DLL, even if the addresses or file hashes change. If a signature cannot be resolved, the mod leaves the original display and input settings in effect and reports the reason in `logs\play.log`.

The mod uses `resolution` in `options.ini` to select an ultrawide output at launch. Both launchers default to 21:9. Pass `-AspectRatio 32:9` for a 32:9 display. For example, `ultrawide-series-s.cmd -AspectRatio 32:9` with `resolution = 2560x1440` selects 5120×1440.

| `resolution` in `options.ini` | 21:9 output | 32:9 output | Centered interface |
| --- | --- | --- | --- |
| `default` or `2560x1440` | 3440×1440 | 5120×1440 | 2560×1440 |
| `1920x1080` | 2560×1080 | 3840×1080 | 1920×1080 |
| `3840x2160` | 5120×2160 | 7680×2160 | 3840×2160 |
| `1664x936` | 2240×936 | 3328×936 | 1664×936 |
| `1280x720` | 1720×720 | 2560×720 | 1280×720 |

When the selected output matches the Windows display resolution, the game fills the monitor in a borderless window. The standard launchers use the resolution in `options.ini` directly.

The 3D scene uses the ultrawide aspect ratio and the render scale selected in the game. The 16:9 interface layer, including the HUD and loading screen artwork, keeps its proportions in the center. Fullscreen menus, including the Map, Log, and Progress tabs, have black bars on both sides. Mouse clicks use the center area. Full-display recording captures the window overlay that draws the bars.

The mod hides its side bars while the game's `photomode` script is active. The photo capture pass uses the ultrawide output aspect when its code is recognized. The in-game aspect menu can still show the original framing presets.

The map uses the last mouse or controller input, including input before it opens. Moving the mouse, clicking, or scrolling makes the map cursor follow the pointer. Pressing a controller button or moving a stick or trigger switches the cursor back to the center.

To move the mod, copy the `mods\ultrawide` folder, `ultrawide-series-x.cmd`, `ultrawide-series-s.cmd`, and `bin\dxgi.dll` from this package. Both launchers use the original `bin\larp.exe`, the saves in `data\`, the cache in `cache\`, and the shaders and libraries in `bin\`. For a standard launch, use `series-x.cmd` or `series-s.cmd`.

For any individual troubleshooting, contact me on Fluxer - Max200012#6609

<img width="3440" height="1440" alt="obraz" src="https://github.com/user-attachments/assets/deb31e80-6825-4875-88c6-4f4909bcae99" />

<img width="3440" height="1440" alt="obraz" src="https://github.com/user-attachments/assets/50a15d51-8dbb-4bc1-b277-352503b85874" />

<img width="3440" height="1440" alt="obraz" src="https://github.com/user-attachments/assets/27237f3b-84fc-42a9-8e55-dafbaa4e534d" />
