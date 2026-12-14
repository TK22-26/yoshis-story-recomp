# Third-party notices

The Windows build uses N64Recomp, N64ModernRuntime, RT64, SDL2 and
their dependencies. Their notices are in `licenses/`. The project source,
build scripts, dependency revisions and patches are available in the
[project repository](https://github.com/damobeanrod/yoshis-story-recomp).
See [the Windows guide](docs/windows.md) for build instructions. Players
supply their own ROM.

The DXC notice comes from Microsoft's DirectXShaderCompiler revision
`0dc8d9060df41901dbfa5ad7190da03e33d09518`, matching the bundled x64 compiler.
SDL2's notice comes from the pinned 2.32.10 development archive. Other notices
come from the dependency revisions referenced by this project, except the
nlohmann/json MIT notice (v3.11.3), whose copyright and terms cover that library.

The Windows package includes the unmodified x64 Microsoft.VC143.CRT libraries
from Visual Studio 2022's redistributable directory. See
`licenses/Microsoft-Visual-Cpp.txt` for the associated notices.

The compact menu layout follows TK22-26's Jet Force Gemini project. Fonts are
loaded from the operating system at runtime. The egg icon is original project
art produced by `tools/gen_icon.py`. No game artwork, audio, textures, ROMs,
personal saves, or bundled font files are included in the Windows package.

TK22-26 supplied the controller diagrams. The About links use GitHub's
white Invertocat. GitHub's mark remains its trademark. The project records
the [artwork sources](https://github.com/damobeanrod/yoshis-story-recomp/blob/main/assets/README.md).

Embedded SVGs use NanoSVG revision `239e102ec2c691f2902e20ace2ed36ee4a35cfe6`,
under the zlib license retained in `licenses/NanoSVG.txt`.
