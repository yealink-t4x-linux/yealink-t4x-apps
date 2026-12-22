# doomgeneric

The Doom engine, from <https://github.com/ozkl/doomgeneric> at commit `e257a09527062bfb986b6e5e0780839b6cbd5b71` (11 October 2026). The platform ports (SDL, X11, Windows, Allegro, Emscripten, Linux VT), their sound and music modules, and the window icon and MIDI conversion helpers only they use are left out; the rest is upstream, with these changes for this phone:

- `i_sound.c`: the `SDL_mixer.h` include is removed. This port has its own sound module in `../sound.c` and no SDL.
- `m_config.c`: the configuration file (`./.default.cfg` in the app's data folder) is written and read; upstream compiles both out unless `ORIGCODE` is set. A key code of 128 or more, which the save writes for keys with no scancode such as `KEY_FIRE` and `KEY_USE`, is read back as itself; upstream read it as 0.
- `d_main.c`: a line at start gives the fire and use keys the configuration loaded, so the log says whether a saved configuration broke them.
- `i_system.c`: `I_Quit` calls `exit(0)` whether or not `ORIGCODE` is set, so quitting from Doom's menu leaves the app. There is no SDL to shut down.

The engine is GPL-2.0-or-later; its licence is `LICENSE` here and `COPYING.doomgeneric.txt` in the package. The app is AGPL-3.0-or-later, and the combined work is distributed under that, with the engine's source in this folder. `README.upstream.md` is upstream's own README.
