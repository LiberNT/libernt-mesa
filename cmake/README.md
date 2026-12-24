# Native CMake build for LiberNT

This build compiles the vendored Mesa 26.2.2 Windows WGL and Lavapipe
configurations directly with CMake. Configuration, compilation, generator
execution and incremental rebuilds do not invoke or read another build
system's metadata. LiberNT uses this project for i386, AMD64, ARM32, ARM64,
ARM64EC and RISC-V64.

The BasicRender profile builds LLVMpipe and Lavapipe into `mesa_swcore.dll`
for each of these targets. ARM64EC supplies the second ABI of an ARM64X
package rather than a separate ZIP. The normal WGL profile remains available
for hardware drivers and standalone builds.

The native ARM64 WGL target links V3D and VC4, both LiberNT D3DKMT winsyses,
the Broadcom compiler and versioned V3D support libraries. The i386 target
links V3D and its LiberNT D3DKMT winsys for WoW64 applications, without the
legacy VC4 driver. LLVMpipe replaces Softpipe when enabled but does not remove
either ARM64 Raspberry Pi hardware driver.

## Crocus

`MESA_CROCUS` (on by default for the AMD64 and i386 LiberNT SDK builds) adds
the Crocus driver for Intel Gfx4-8 to the WGL ICD. Its winsys,
`src/gallium/winsys/crocus/d3dkmt`, implements the i915 uAPI Crocus uses on top
of the LiberNT hdgfx D3DKMT contract (`drivers/directx/hdgfx_umd.h` in the
LiberNT tree), through the `intel_virtio_*` transport hooks. WGL tries Crocus
before the software renderers; it fails over when the display adapter is not
hdgfx.

`cmake/intel/compat` holds the POSIX pieces the Intel libraries expect and a
no-op batch decoder (the real one needs expat). `cmake/intel/blorp_shaders.*`
is the `vtn_bindgen2` output for `blorp_check_in_bounds`, the only OpenCL
helper BLORP uses on Gfx4-8; generating it needs `mesa_clc`, so it is checked
in. Regenerate it with a Linux meson build of this tree
(`-Dgallium-drivers=crocus -Dmesa-clc=enabled`, target
`src/intel/blorp/blorp_shaders.h`) and keep only that function.

## LiberNT build

`MESA_GALLIUM_FROM_SOURCE` builds the `mesa_gallium` target independently.
For BasicRender set both `ENABLE_MESA_LLVMPIPE` and `MESA_LLVMPIPE_FROM_SOURCE`
to `ON` and build `mesa-llvmpipe`. The nested ARM64EC and i386 builds use
the same CMake entry point. With only `ENABLE_MESA_LLVMPIPE` enabled,
LiberNT consumes an archive instead of compiling LLVM and Mesa for BasicRender.

Required host tools are CMake 3.24+, Ninja, Python 3.8+ with Mako, packaging and
PyYAML, Bison 2.7+, and Flex. Compilers must be llvm-mingw Clang for Windows.
`MESA_BISON`, `MESA_FLEX`, `MESA_PYTHON` and `MESA_NINJA` select tools in the
LiberNT build. Standalone CMake uses the standard `BISON_EXECUTABLE`,
`FLEX_EXECUTABLE`, and `Python3_EXECUTABLE` variables. macOS's system Bison is
older than required; the LiberNT integration also searches Homebrew's Bison.

The hardware ICD builds under `mesa-source/cmake-build`. The shared software
profile builds under `submodules/mesa-llvmpipe/softgpu-build` and needs
`glslangValidator`. LiberNT builds its own Vulkan loader for each ABI.

## Parallel builds

The native CMake LiberNT integration forwards the invoking `ninja -jN` or
`cmake --build --parallel N` at build time to Mesa, its support libraries,
optional LLVM, and the ARM64EC/WoW64 runtime subbuilds. Changing the count does
not require reconfiguration. The previous fixed build-job cache settings are
removed.
`CMAKE_BUILD_PARALLEL_LEVEL` supplies the count when no explicit ancestor
build option is found; otherwise the native generator chooses its default.
Ninja's unlimited `-j0` is preserved.

Ninja does not export its command-line job count. The launcher in
`sdk/cmake/build-with-parallel.py` reads the ancestor command arguments on
macOS, Linux and Windows, without additional Python packages. Hosts that
restrict process inspection can use `CMAKE_BUILD_PARALLEL_LEVEL` explicitly.
This forwards a per-build count; independent Ninja processes do not share a
global pool of job slots.

## Standalone build

For example, build the AMD64 softpipe ICD from the LiberNT source root:

```sh
cmake -S submodules/mesa -B output-mesa-cmake -G Ninja \
  -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=amd64 \
  -DCMAKE_C_COMPILER=/path/to/llvm-mingw/bin/x86_64-w64-mingw32-clang \
  -DCMAKE_CXX_COMPILER=/path/to/llvm-mingw/bin/x86_64-w64-mingw32-clang++ \
  -DCMAKE_ASM_COMPILER=/path/to/llvm-mingw/bin/x86_64-w64-mingw32-clang
cmake --build output-mesa-cmake --target mesa_gallium --parallel 4
```

The DLL is `src/gallium/targets/wgl/mesa_gallium.dll` under the build directory.
`cmake --install` installs it into `bin` under the chosen install prefix.
The optional `opengl32` target builds Mesa's loader for standalone testing;
LiberNT packages only the ICD and keeps its own OpenGL loader.

Set `MESA_ARCH` to `arm64`, `arm64ec`, `amd64`, or `i386` when it cannot be
inferred from `CMAKE_SYSTEM_PROCESSOR`. Select the matching compiler triple.
ARM64/ARM64EC additionally require `MESA_LIBERNT_SOURCE_DIR` and
`MESA_LIBERNT_BUILD_DIR`, with matching Release `rpi3vc4kmt`, `vc4kmt` and `zlib`
archives built by LiberNT. The i386 V3D target requires matching Release
`vc4kmt` and `zlib` archives. The parent build handles these dependencies.

For a standalone LLVMpipe build, set `MESA_LLVMPIPE=ON`, `MESA_LLVM_ROOT` to
the matching Windows static LLVM 22 installation, and choose
`MESA_WGL_DLL_NAME`. Add `MESA_LAVAPIPE=ON` and
`MESA_DIRECTX_HEADERS_ROOT=/path/to/DirectX-Headers/install` to build
`vulkan_lvp.dll` and `lvp_icd.json` from the same configuration. The native
ARM64 and AMD64 LLVM backends are selected from LLVM's CMake package. LiberNT
Release builds disable assertions; non-Release parent builds retain them while
still compiling optimized Mesa binaries.

## Standalone BasicRender prefab (amd64)

This target builds the render side of the
[LiberNT graphics architecture](https://github.com/LiberNT/LiberNT/pull/2043)
led by [EARZU CHAN](https://github.com/EarzuChan). BasicDisplay owns scanout.
The Direct3D compositor and applications use BasicRender for software rendering.

Run these commands in the Mesa checkout. `LNT` and `SDK` are absolute paths
to a configured LiberNT Clang tree and its amd64 build directory. The
`softgpu_sdk` target exports the Windows import libraries and builds the shader
translator. It does not build Mesa. Use a matching ABI throughout.

```sh
export CCACHE_DISABLE=1
ninja -C "$SDK" softgpu_sdk
```

Use static Windows LLVM 22.1.8 (X86, RTTI enabled, exceptions disabled)
and DirectX-Headers v1.619.1. The Vulkan headers come from Mesa. The tested
archives and SHA-256 values are:

- `llvm-project-22.1.8.src.tar.xz`: `922f1817a0df7b1489272d18134ee0087a8b068828f87ac63b9861b1a9965888`
- `DirectX-Headers` tag `v1.619.1` tar.gz: `6193774904c940eebb9b0c51b816b93dd776cfeb25a951f0f4a58f22387e5008`

With both archives extracted in `build/deps`, build LLVM once (or set
`LLVM_ROOT` to a compatible installation and `LLVM_LICENSE` to its license).
Apply the SDK patch once to fresh LLVM sources.

```sh
llvm="$PWD/build/deps/llvm-project-22.1.8.src"
LLVM_LICENSE="$llvm/llvm/LICENSE.TXT"
LLVM_ROOT="$PWD/build/llvm-install-amd64"
patch -d "$llvm" -p1 -i "$LNT/submodules/llvm-reactos-sdk.patch"
cmake -S "$llvm/llvm" -B build/llvm-amd64 -G Ninja \
  -DLIBERNT_BUILD_DIR="$SDK" -C cmake/softgpu-sdk.cmake \
  -DCMAKE_INSTALL_PREFIX="$LLVM_ROOT" -DCMAKE_TRY_COMPILE_TARGET_TYPE=EXECUTABLE \
  -DLLVM_HOST_TRIPLE=x86_64-w64-mingw32 -DLLVM_DEFAULT_TARGET_TRIPLE=x86_64-w64-mingw32 \
  -DLLVM_TARGETS_TO_BUILD=X86 -DLLVM_TARGET_ARCH=x86_64 \
  -DLLVM_ENABLE_RTTI=ON -DLLVM_ENABLE_EH=OFF -DLLVM_ENABLE_ASSERTIONS=OFF \
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF \
  -DLLVM_ENABLE_LIBEDIT=OFF -DLLVM_ENABLE_FFI=OFF -DLLVM_INCLUDE_TESTS=OFF \
  -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_DOCS=OFF \
  -DLLVM_BUILD_TOOLS=OFF -DLLVM_INCLUDE_TOOLS=OFF -DBUILD_SHARED_LIBS=OFF
cmake --build build/llvm-amd64
cmake --install build/llvm-amd64
```

The shared profile excludes hardware WGL drivers and translation backends.
Use a separate, normal profile for hardware. For a size comparison, first
configure with `MESA_SWCORE=OFF` and build `softgpud3d softgpud3d12
vulkan_lvp lvp_icd mesa_gallium`, then switch it on in the same build tree.

```sh
cmake -S . -B build/amd64 -G Ninja \
  -DLIBERNT_BUILD_DIR="$SDK" -C cmake/softgpu-sdk.cmake \
  -DMESA_LLVM_ROOT="$LLVM_ROOT" -DMESA_LLVM_LICENSE="$LLVM_LICENSE" \
  -DMESA_DIRECTX_HEADERS_ROOT="$PWD/build/deps/DirectX-Headers-1.619.1" \
  -DMESA_SWCORE=ON -DMESA_PREFAB_RELEASE=26.2.2-local
ninja -C build/amd64 softgpu_prefab
cmake -S "$LNT" -B "$SDK" \
  -DMESA_LLVMPIPE_PAYLOAD="$PWD/build/amd64/libernt-basicrender-26.2.2-local-amd64.zip"
ninja -C "$SDK" liberntimg
```

The ZIP contains `payload.json`, licenses, the four entry DLLs, `mesa_swcore.dll`
and `lvp_icd.json`. Keep the unstripped `build/amd64/softgpu` files and map for
diagnostics. The PE forwarders preserve each public DEF; only the WGL entry
imports the private process/thread callback. Do not install individual DLLs.
For distribution use the `basicrender-<release>` tag and one
`libernt-basicrender-<release>-<arch>.zip` per ABI. `MESA_PREFAB_RELEASE`
identifies this set independently of the Mesa and LLVM versions in the manifest.
Do not reuse the legacy `mesa-llvmpipe-*` release or produce an MSI.
LiberNT stages a `swcore-v1` archive as one system component at image build time.
Check `d3dkmt_apitest soft_core`, `d3dkmt_apitest soft_icd`,
`d3d12_apitest tier_dispatch` and `vulkan-1_apitest software_present` in the guest.

### RISC-V64 shared package

Use the `softgpu_sdk` target of a Clang `riscv64` build. Follow the
standalone steps above in separate RISC-V64 build and installation
directories, substituting these LLVM settings:

```sh
-DLLVM_HOST_TRIPLE=riscv64-w64-mingw32 -DLLVM_DEFAULT_TARGET_TRIPLE=riscv64-w64-mingw32 \
-DLLVM_TARGETS_TO_BUILD=RISCV -DLLVM_TARGET_ARCH=riscv64
```

Use the same SDK for LLVM and Mesa. The profile reads `OARCH` from the
OS build and selects `lp64`, `medany` and `-mno-relax`. Gallivm uses
ORC JIT on this target. Run `python3 cmake/test_softgpu_sdk.py` to check
target selection without a cross build. Pass the `-riscv64.zip` produced
by `softgpu_prefab` to `MESA_LLVMPIPE_PAYLOAD` in the OS build.

### ARM32 shared package

Use the `softgpu_sdk` target of a Clang `arm` build and the same SDK for
LLVM and Mesa. Apply the LiberNT SDK patch to LLVM: it makes the ARM
backend choose its object format from the triple instead of the OS, and
emit no EHABI tables for Windows, so the JIT can use ELF. Substitute these
LLVM settings:

```sh
-DLLVM_HOST_TRIPLE=armv7-w64-mingw32 -DLLVM_DEFAULT_TARGET_TRIPLE=armv7-w64-mingw32 \
-DLLVM_TARGETS_TO_BUILD=ARM -DLLVM_TARGET_ARCH=ARM
```

Gallivm uses ORC JIT with JITLink and the `thumbv7-pc-win32-elf` triple,
and enables NEON, which the Windows ARM32 ABI requires. The entry DLLs
mark their forwarders `DATA`, because lld sets the Thumb bit on the name
of an ARM forwarder otherwise. Pass the `-arm.zip` to
`MESA_LLVMPIPE_PAYLOAD` in the OS build.

### ARM64X shared package

Configure two Ninja builds of the same checkout with `MESA_SWCORE=ON` as
above. Use the native ARM64 SDK and LLVM for one, the `_fex_arm64ec` SDK
and matching ARM64EC LLVM for the other. The latter SDK reports `ARCH=arm64`
with `ARM64EC_RUNTIME=ON`. Its target triple is `arm64ec-w64-mingw32`.

```sh
cmake -S . -B "$NATIVE" -DMESA_ARM64EC_BUILD_DIR="$EC"
ninja -C "$NATIVE" softgpu_prefab
python3 cmake/test_softgpu_arm64x.py "$NATIVE"
```

Use absolute paths and put `llvm-nm` and `llvm-readobj` on `PATH`. The
native target builds both halves and links the core and all four entry DLLs
under `arm64x/` before stripping and packaging. The ZIP still targets `arm64`.
The EC build alone does not produce a distributable ZIP. The test checks
the unstripped symbols and both export views, not just the PE machine field.

Run the graphics tests as AMD64 applications on ARM64 as well as natively.
Repeat `opengl32_apitest wgl_render` and `dxgi_apitest dwm_render` in new
processes with `MESA_SHADER_CACHE_SHOW_STATS=true`. ARM64EC uses cached
relocatable objects in EC-marked memory, not directly executable file
views. Check for `reloc_hit` on repeat runs and verify the pixel results.

## Maintaining the port

`Targets.cmake` contains explicit source lists, per-target includes/options,
archive composition and DLL link dependencies. `CompileOptions.cmake` captures
the Windows/llvm-mingw feature configuration. `Generators.cmake` declares the
Python, Bison and Flex commands and their input dependencies. These are native,
editable CMake files: update their source and generator lists when importing
Mesa changes.

The lists were translated from fresh configurations of this source snapshot
for all six profiles, then restricted to the WGL DLL and loader dependency
graphs. Generated source and header contents remain produced by Mesa's own
scripts. `capture.py` handles generators that write to stdout, uses argument
arrays instead of a shell, and replaces the output only after success.
All generated files live in the build tree. A common generation prerequisite
prevents cross-library generated-header races; compiler depfiles handle
subsequent header dependencies.

The vendored snapshot's `src/git_sha1.h` is generated only when missing or
when its generator inputs change. To change `MESA_GIT_SHA1_OVERRIDE` in an
existing build, delete that header from the Mesa build directory and rebuild
with the desired environment value.

## Conversion validation (2026-09-14 through 2026-09-15)

- Built the common ICD for ARM64, ARM64EC, i386 and AMD64 with llvm-mingw.
- Built AMD64 LLVMpipe against static Windows LLVM 22.1.8.
- Compared each of those five DLLs with its previous build output: all 52
  export names and ordinals match, and their imported DLL sets are unchanged.
- The original ARM64 CMake conversion did not yet contain V3D. On 2026-09-15,
  the V3D driver, D3DKMT winsys and performance-counter libraries were added;
  an ARM64 V3D + VC4 + LLVMpipe WGL DLL linked successfully.
- Built AMD64 and ARM64 Lavapipe DLLs from the same CMake configurations as
  their WGL DLLs. This is build evidence, not runtime or hardware proof.
- Built the optional ARM64 `opengl32` loader and checked standalone installation.
- Checked incremental rebuilds, regeneration after deleting a generated source,
  generation with spaces in both source/build paths, and capture-helper failure
  cleanup. Generated-code differences were paths, Bison include guards and an
  old i386 Git version marker, rather than shader/parser content changes.

Rendering on Windows/LiberNT and a complete OS image build were not repeated
for the 2026-09-15 CMake-only transition. Matching exports and imports plus the
AMD64/ARM64 links establish build and ABI checks, not runtime equivalence or
Raspberry Pi hardware rendering.

The parallel launcher has regression tests runnable with
`python3 sdk/cmake/tests/test_build_with_parallel.py` from the LiberNT source
root. They exercise real CMake/Ninja builds across two nested levels, including
paths with spaces, changes to `-j` without reconfiguration, environment
precedence, native defaults and `-j0`.
