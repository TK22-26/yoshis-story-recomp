# Windows x64

## Playing from a ZIP

Extract the whole ZIP into a folder you can write to. Keep the DLLs next to
`yoshis_story_recomp.exe`. Start the executable and select your unmodified
US ROM (`.z64`, `.n64` or `.v64`). The game checks it and saves a big-endian
copy in `data\yoshis_story.z64`. Subsequent launches use that copy.

The game starts directly. **Esc** or **Start + Back / Select** opens
settings over the game. **Page Up / Page Down** or **LB / RB** changes
tabs. The desktop menu opens settings in a separate window. **F1** toggles
the menu bar and **F11** toggles fullscreen. Both settings views pause the
game and restore its previous pause state when closed.

If **B** selects and **A** goes back, turn on **Controls → Reverse A/B**
in either settings view. It changes menu controls and button labels for
the connected controller. You can still remap gameplay buttons separately.

Use Windows 10 version 1803 or later on x64 with a Direct3D 12 or Vulkan
driver. RT64 selects a renderer automatically. The startup log in
`data\runtime.log` identifies the renderer and graphics device when launched
from Explorer.

Keep your `data` folder when upgrading. It contains your local ROM copy,
`settings.ini` and `saves\`. The same folder works with the Windows fork.
RT64 keeps its own preferences in `%LOCALAPPDATA%\yoshis_story_recomp`.
To use a separate profile, set `YOSHI_DATA_DIR` before launching. This also
puts RT64 preferences in the profile's `rt64\` subfolder.

## Building from source

Install Git, Python 3.9+, CMake 3.24+, Ninja, Visual Studio 2022 or Build Tools with
**Desktop development with C++** and a Windows SDK, and LLVM with
`clang-cl`, `clang` and `lld-link`. The helper looks on PATH and in the
standard LLVM and Visual Studio installation folders. The port has been tested
with LLVM 20.1.8.

Run the following in PowerShell, replacing the ROM path with your own.

```powershell
git clone --recursive https://github.com/damobeanrod/yoshis-story-recomp.git
Set-Location yoshis-story-recomp
.\tools\build_windows.ps1 -Rom 'C:\Games\YoshisStoryUS.z64'
.\build\yoshis_story_recomp.exe
```

The helper uses your ROM in place to generate the audio code in
`build\rsp\`. Select the ROM again at first launch if you keep it outside
the project's `data` folder. If you already have `data\yoshis_story.z64`,
omit `-Rom`. The build runs CTest, including a virtual controller test that
exercises both settings views. To save test screenshots in the build directory,
set `$env:YOSHI_TEST_SCREENSHOTS = '1'` before running CTest.

The helper downloads SDL 2.32.10 with a pinned SHA-256 and checks out
N64ModernRuntime at `cdf5abbd5026fef5c364c676e4667c45e42b6863` under
`.deps\`. To reuse local dependencies, pass `-RuntimeDirectory` pointing
to that revision with its submodules and `-SdlDirectory` pointing to the
SDL2 development folder containing `cmake\sdl2-config.cmake`.
CMake stages the runtime patches in the build folder. As on Linux, the
RT64 patches are applied to the project's RT64 submodule at configure time.

## Making a portable ZIP

Add `-Package` to the build command to produce
`dist\yoshis-story-recomp-windows-x64.zip`. Packaging requires the x64
Microsoft.VC143.CRT redistributable files from Visual Studio 2022.
CPack installs the executable, required DLLs, notices, documentation and
an empty `data\` folder. The helper runs `tools/check_package.py` on
the result. It rejects missing, duplicate or extra files, including ROMs,
saves and local settings.
