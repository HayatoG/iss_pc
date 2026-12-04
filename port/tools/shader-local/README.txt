Local lighting-shader compiler tools

These tools generate the targeted optimization locally from the player's own translated
game shader. No original game shader, translated shader, archived optimized shader, or
compiler intermediate is included in this tool directory. The first game session can be
needed to populate the player's input cache; generation occurs on a subsequent launch.

Seven unmodified MSYS2 clang64 binary files are included by the packaging owner:
  spirv-cross.exe: SPIRV-Cross 1~1.4.363.0-1
  glslc.exe: shaderc 2026.4-1
  spirv-dis.exe, spirv-as.exe, spirv-val.exe, libSPIRV-Tools.dll:
    SPIRV-Tools 3~1.4.363.0-1
  libc++.dll: LLVM libc++ 23.1.3-1

Important attribution correction: glslc incorporates glslang 16.3.0-1, not the separately
installed glslang 16.6.0-1. The 16.6.0 package contributes no shipped tool file. Exact
source revisions, recipes, source checksums, package hashes and license files are recorded
in SOURCES.json. This correction changes attribution, not any of the seven tool binaries.

The binaries also incorporate compiler runtime/MinGW startup code and C++ headers. In
particular glslc contains static LLVM 22.1.8 libc++/libc++abi/libunwind code; libc++.dll
contains the 23.1.3 ABI/unwinder built with it. compiler-rt builtins and MinGW-w64 runtime
code are present. See licenses/THIRD_PARTY_NOTICES.txt and the complete accompanying texts.

Keep the pinned tools, ce1675e0-v8-plan.json, SOURCES.json and the entire licenses directory
together. No MSYS2 installation, compiler source tree, private developer shader cache or
Windows System32 DLL is required in the public package. Windows system runtimes remain
provided by Windows. The plan contains transformation verification metadata, not a shader body.

The tools' licenses are separate from the port's license and from rights concerning the
player's game files and locally generated output. This attribution directory is not a
claim of legal clearance or additional permission concerning game content.
