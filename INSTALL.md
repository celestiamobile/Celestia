# Basic installation instructions

Stable version installation on Unix-like systems (e.g. GNU/Linux or *BSD):
* Check your OS repository for already built packages.
* Check https://celestiaproject.space/download.html.

Stable version installation on Windows and OSX:
* Check https://celestiaproject.space/download.html.

Development snapshots installation on Unix-like systems:

[![build result](https://build.opensuse.org/projects/home:munix9:celestia:1.7/packages/celestia/badge.svg?type=percent)](https://build.opensuse.org/package/show/home:munix9:celestia:1.7/celestia)

### On Debian 12/13/Testing (bookworm/trixie/forky) and derived systems:

Download and check the GPG public key fingerprint and expiration date:
```
❯ curl -fsSL -o celestia.gpg https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/Debian_${VERSION}/Release.key

❯ gpg --keyid-format long celestia.gpg
gpg: WARNING: no command supplied.  Trying to guess what you mean ...
pub   rsa2048/BDF3F6ACD4D81407 2014-06-09 [SC] [expires: 2027-06-06]
      3FE0C0AC1FD6F1034B818A14BDF3F6ACD4D81407
uid                           home:munix9 OBS Project <home:munix9@build.opensuse.org>
```

Deploy GPG public key and set up sources.list file:
```
❯ sudo mv celestia.gpg /usr/share/keyrings/celestia.asc

❯ echo "deb [signed-by=/usr/share/keyrings/celestia.asc] https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/Debian_${VERSION}/ ./" | sudo tee /etc/apt/sources.list.d/celestia-obs.list
❯ sudo apt update && sudo apt install celestia
```

Where VERSION is 12, 13 or Testing.

When the public key has expired, `apt update` complains:

```
❯ sudo apt update
[...]
Err:14 https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/Debian_13 ./ InRelease
  The following signatures were invalid: EXPKEYSIG BDF3F6ACD4D81407 home:munix9 OBS Project <home:munix9@build.opensuse.org>
Fetched 19.0 kB in 1s (14.7 kB/s)
Reading package lists... Done
Building dependency tree... Done
Reading state information... Done
12 packages can be upgraded. Run 'apt list --upgradable' to see them.
W: An error occurred during the signature verification. The repository is not updated and the previous index files will be used. GPG error: https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/Debian_13 ./ InRelease: The foll
owing signatures were invalid: EXPKEYSIG BDF3F6ACD4D81407 home:munix9 OBS Project <home:munix9@build.opensuse.org>
W: Failed to fetch https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/Debian_13/./InRelease  The following signatures were invalid: EXPKEYSIG BDF3F6ACD4D81407 home:munix9 OBS Project <home:munix9@build.opensuse.org>
W: Some index files failed to download. They have been ignored, or old ones used instead.
```

The `Release.key` should already have been updated.
Just download the GPG public key again, check the fingerprint and expiration date and re-deploy it.

### On Ubuntu 22.04/24.04/26.04 and derived systems:

```
curl https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/xUbuntu_${VERSION}/Release.key | gpg --dearmor | sudo tee /etc/apt/trusted.gpg.d/celestia-obs.gpg > /dev/null
echo "deb https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/xUbuntu_${VERSION}/ ./" | sudo tee /etc/apt/sources.list.d/celestia-obs.list
sudo apt update && sudo apt install celestia
```

Where VERSION is 22.04, 24.04 or 26.04.

### On openSUSE Leap/Tumbleweed:

```
sudo zypper addrepo https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/${VERSION}/home:munix9:celestia:1.7.repo
sudo zypper refresh
sudo zypper install celestia
```

Where VERSION is 16.0, 16.1 or openSUSE_Tumbleweed.

See also the download package sites on OBS for [celestia](https://software.opensuse.org/download.html?project=home:munix9:celestia:1.7&package=celestia) and [celestia-data](https://software.opensuse.org/download.html?project=home:munix9:celestia:1.7&package=celestia-data).

### On other GNU/Linux distributions:

Try experimental portable AppImage (see https://github.com/CelestiaProject/Celestia/issues/333):
```
wget -O celestia-1.7-x86_64.AppImage https://download.opensuse.org/repositories/home:/munix9:/celestia:/1.7/AppImage/celestia-latest-x86_64.AppImage
chmod 755 celestia-1.7-x86_64.AppImage
```

Optionally create a portable, main version-independent `$HOME` directory in the same folder as the AppImage file:
```
mkdir celestia-1.7.home
```

To build from sources please follow instructions below.


## Common building instructions

We recommend using a copy of our git repository to build your own installation
as it contains some dependencies required for building.

To create the copy install git from your OS distribution repository or from
https://git-scm.com/ and then execute the following commands:

```
git clone https://github.com/CelestiaProject/Celestia
cd Celestia
git submodule update --init
```

## Celestia Install instructions for UNIX

First you need a C++ compiler able to compile C++17 code (GCC 7 or later,
Clang 5 or later), CMake, GNU Make or Ninja, and gperf.

When building with Qt6 interface (see below), you need a compiler with full
support for C++ filesystem library, e.g. GCC 8 or Clang 7.

Then you need to have the following devel components installed before Celestia
will build: OpenGL, libboost, libepoxy, fmtlib, Eigen3, freetype, libjpeg,
libpng, and icu. Optional packages are gettext, Qt6, sdl2, ffmpeg, libavif,
glu.

Earlier compilers may not have support for the C++17 float charconv functions.
On these systems, you will also need to install the fast_float library.

For example on modern Debian-derived system you need to install the following
packages: libboost-dev, libepoxy-dev, libjpeg-dev, libpng-dev, libgl1-mesa-dev,
libeigen3-dev, libfmt-dev, libfreetype6-dev. Then you may want to install
libglu1-mesa-dev, required by some tools; qt6-base-dev qt6-base-dev-tools if
you want to build with Qt6 interface; or libsdl2-dev to build SDL interface.
libavcodec-dev, libavformat-dev, libavutil-dev and libswscale-dev are required
to build with video capture support. libavif-dev is required to build with
AVIF texture support.

OK, assuming you've collected all the necessary libraries, here's
what you need to do to build and run Celestia:

```
mkdir build
cd build
cmake .. -DENABLE_INTERFACE=ON [*]
make
sudo make install
```

[*] `INTERFACE` must be replaced with one of "`QT6`" or "`SDL`"

Two interfaces are available for Celestia on Unix-like systems:
- QT6: The preferred interface with full features.
- SDL: Minimal interface with a basic user interface.

Starting with version 1.3.1, Lua is the new scripting engine for Celestia,
the old homegrown scripting engine is still available. By default Lua support
is enabled, it can be disabled passing -DENABLE_CELX=OFF to cmake. Supported
Lua versions are 5.1 - 5.4. On Debian-based systems install liblua5.x-dev
package (replace `x` with 1, 2, 3 or 4) or libluajit-5.1-dev. The latter is
preferred.

To check wether your Celestia has been compiled with Lua support, go to File
-> Open. If you have '*.cel *.celx' in the filter box, then Lua is available
otherwise the filter will contain only '*.cel'.

Celestia will be installed into /usr/local by default, with data files landing
in /usr/local/share/celestia, but you may specify a new location with the
following option to cmake: -DCMAKE_INSTALL_PREFIX=/another/path.


## Experimental WebGPU renderer on macOS arm64

The WebGPU migration is in progress. Qt/SDL use GL/GLES by default.
`ENABLE_WEBGPU` builds the new Dawn-backed components alongside them;
`ENABLE_WEBGPU_QT` or `ENABLE_WEBGPU_SDL` additionally selects the experimental
macOS backend for the corresponding frontend.
The separate native macOS preview
renders the star catalog and nearby planetary systems using the existing
observer, frame trees, depth partitions and resource managers. It supports
textured ellipsoids, CMOD triangle/line/point/sprite models with multiple materials,
normal/specular/night/overlay maps, BC-compressed textures, HDR render targets,
tone mapping, physical and legacy colored atmospheres, cloud layers and cloud
shadows, colored multi-star lighting and planetshine, per-light eclipses,
textured rings with planet/ring shadows, comet tails,
unresolved planetary PSF points, and nearby stellar discs and models with limb darkening
on spherical stars. Constellation diagrams and boundaries use antialiased,
DPI-scaled lines with the existing observer transforms, colors and distance fades.
Basic, fuzzy and scaled-disc star styles share GL's logarithmic brightness
response and procedural disc/glare mipmaps. Star colors and distance limits
follow the active renderer settings; unresolved bodies retain their selected
point style and foreground depth testing. Scaled discs defer planetary surfaces
until the shared eight-pixel transition without hiding their atmospheres or rings.
Atmospheric daylight adaptation shares GL's oblate-body altitude and illumination
calculation, including legacy magnitude response, PSF radiance attenuation, and
deep-sky and label visibility; exterior and night-side brightness remain unchanged.
Galaxies use the existing procedural/custom forms, shared sprite generation and
detail selection, linearized color profiles, angular fading and catalog brightness.
Globular clusters share the GL renderer's King-profile forms, concentration bins,
central clouds and stellar colors, with resolution-dependent blending, detail
selection and close-range star-size morphing.
Nebulae reuse the scene's model and texture caches, with unlit materials,
catalog orientation and back-to-front alpha composition.
Equatorial, galactic, ecliptic and observer-horizon grids share adaptive arc
generation, polar crosses and coordinate-label placement with GL. The ecliptic
line also shares its geometry. Grid labels use a shared FreeType atlas and Unicode
shaping path, with WebGPU glyph batching, alpha blending, DPI scaling and RTL alignment.
Planetary and stellar orbit paths reuse the high-precision adaptive cubic sampler
and moving time-window policy from GL, including fading, partial trajectories,
visibility masks, selection colors and partitioned foreground depth testing.
The native preview also uses the production HUD and text layout through WebGPU
font and overlay adapters, with ordered text/rectangle drawing, DPI updates and
RTL alignment. HUD composition follows scene tone mapping to preserve UI colors.
Script image overlays use the same placement, sizing, tint, fade and lifetime
policy as GL, with backend-selected texture uploads and ordered GPU composition.
With `ENABLE_FFMPEG=ON`, video overlays use the shared asynchronous decoder and
playback clock, including pause/resume, seeking, looping and EOF handling.
Queued GPU draws retain their video frame even after playback advances or the
overlay is removed. Lua graphics use the shared CPU matrix/immediate-mode facade,
with per-VM state and ordered WebGPU draws for triangles, polygons, lines and
points. Script fonts, textures and `video:bind()` use the active backend.
Nested `gl.PushClip()` rectangles affect primitives and text and restore on hook
errors. Script textures support wrap, edge and transparent-border addressing,
nearest/linear filtering and mipmaps; queued commands retain their textures and
sampler state.
The log console uses the same text buffer, scrolling and wrapping as GL, rendered
through the GPU HUD font adapter. Configured presentation warp meshes share
CPU geometry and triangle indices with GL; their GPU pass preserves aspect-adjusted
UVs, intensity and MSAA, after scene annotations and before the unwarped HUD.
Planetary body labels share GL's class masks, size fading, localized names and
primary-body tangent-plane placement. They render after display mapping with
the original partitioned MSAA scene depth, including foreground occlusion.
Canonical universe markers preserve symbol geometry, distance-based sizing,
layering, DPI scaling and animated crosshairs. Star labels retain nearby sorted
depth and distant-star brightness fades. Galaxy, globular, nebula and open-cluster
labels share GL's photometric response, class colors and marker sizing, independently
of geometry visibility.
Selection cursors share GL's partial-occlusion policy and pulsing geometry, with
canonical arrows for offscreen targets. Surface-location labels share feature
filters, importance/size thresholds, horizon tests, stable double-precision
placement, custom colors and per-feature symbols with GL.
Reference marks include direction arrows, opaque body axes, translucent frame
axes, planetographic grids with coordinate labels, and ellipsoidal visible-region
outlines. They participate in the scene's depth partitions even when their parent
body's geometry is hidden.

Virtual body and cloud textures use a sparse quadtree and bounded, layered GPU tile atlas,
with visibility-selected asynchronous decoding, budgeted render-thread uploads,
resident-ancestor fallback, base-level mipmaps and stale-tile eviction.
Material maps may use different tile layouts and resolutions; model materials
request tiles from their UV bounds. The descriptor parser and on-disk tile
index are shared with GL. Rings and their shadows use the same sparse sampling
in the mesh and atmosphere passes. Tile requests prioritize coarse coverage
and reduce detail to fit the configurable per-texture residency budget.
Array layers permit multiple device-sized tiles without exceeding the 2D texture
dimension limit. Power-of-two tiles may be rectangular or differ from `TileSize`;
atlas growth preserves resident tiles and bindings, with independent mip-tail
filtering and explicit budget errors.
Ring-shadow mips account for finite light size and screen minification, including
virtual maps and rectangular mip tails, without sampling the bleeding final mip.
Ordinary texture decoding, compressed-format fallback and bump-to-normal
conversion also run on workers in the native preview, with the same per-frame
upload budget and resource coordinator as geometry. Pending material maps are disabled until ready; decode and upload
failures remain explicit renderer errors.
Ordinary and sparse virtual material textures use the configured anisotropic
filtering level, from 1x (isotropic) to WebGPU's 16x limit. Sparse filtering resolves
each footprint tap independently, preserving wrap/clamp addressing, resident
ancestor fallback and atlas-safe rectangular mip tails. Ring-shadow filtering
remains isotropic, using its scalar finite-light footprint.

The opt-in Qt backend uses a native Metal layer without a GL context. Its shared
core bridge preserves live renderer settings, split views, per-observer scene
depth and annotations, HUD/console composition, frame accounting, texture
preloading, screenshots and FFmpeg capture. Resource uploads are budgeted once
per window frame, including split views. It supports calibrated linear and legacy
nonlinear lighting, selected by `SRGBRendering` and the Qt saved override.
Legacy mode samples authored colors without sRGB decoding, uses the shared legacy
light response and PSF thresholds, and blends into normalized nonlinear targets.
The completed scene and HUD are decoded only at the output boundary so sRGB
presentation and capture preserve legacy values. Tone mapping remains linear-only,
matching GL. WebGPU scene MSAA supports
1x and 4x.
Atmospheric depth reconstruction uses per-sample rays at silhouettes and depth
discontinuities at 4x MSAA, with pixel-rate integration in coherent interiors.
Both paths stop at the analytic body surface, avoiding artificial darkening from
sample/triangle depth differences. An isolated opaque ellipsoid can use analytic
surface clipping without scene-depth reads; other opaque geometry, custom models
and scaled-disc rendering retain depth reconstruction. Atmospheres share the
transparent render pass with read-only scene depth when reconstruction is needed;
otherwise opaque geometry, atmospheres and transparent geometry share a pass.
When the adapter supports dual-source blending, atmospheric
transmission and scattering compose in one pass without repeating the
integration; other adapters retain the portable two-pass path.
Material and scattering pipelines cache specializations for active maps, lighting,
shadows, integration segments and scale heights without reducing rendering quality.
Atmospheric lights share view-path optical columns and segment weights while
retaining independent sun paths, phase functions and shadows.
Scoped upload arenas retain independent aligned uniforms and transient star/line
vertices. Queue-ordered writes flush before command submission; bounded buffers
are recycled only after explicit submission, preserving in-flight draws and
deferred independent uploads. Mesh materials share an explicit layout and reuse
resource bindings with dynamic uniform offsets.
Catalog stars use the GL screen-space orbital-precision threshold
and project PSF directions onto their background shell in the vertex shader.
PSF color normalization is cached by exact quantized input color.
Body positions are refreshed once per scene frame and reused for offscreen
eclipse casters and secondary illumination. Planetshine uses the shared GL
influence-cone and minimum projected-size limits without excluding eclipse casters.
Deep-sky objects
and background stars share a pass, and identity display mapping is skipped when
there are no post-map annotations.
CMOD rendering preserves back-face culling, authored zero
normals and diffuse-alpha specular masks.
The native preview uses this same production bridge rather than a separate scene
and HUD composition path. Cache residency ages by window frames, not view count.

The opt-in macOS SDL backend also uses a native Metal view and the shared core
bridge, with Dear ImGui's Dawn renderer for menus and dialogs. Its scene and
interface render without creating a GL context. The GL SDL build remains available.

This is not yet a production renderer replacement. Non-macOS frontend
integration, broader visual and interaction parity validation and the final matched benchmark
remain pending. Open clusters,
as in the GL renderer, have no separate geometry beyond catalog stars. The linear
lighting path shares source selection, irradiance normalization and reflected-light
phase calculations with the GL renderer. BC1/2/3/7 textures retain their authored mip chains and use CPU
decoding when adapter compression support or block-aligned dimensions are absent.

Build the pinned Dawn revision with its Metal backend (without GL/GLES, Vulkan,
the null backend, or software fallback):

```sh
git submodule update --init thirdparty/bcdec
sh support/build-dawn.sh
```

The script requires native macOS arm64, Git, Python 3, CMake 3.22 or newer and
Ninja. It installs Dawn into `build/webgpu-deps/install-arm64` and leaves the
source and intermediate files under the ignored `build/webgpu-deps` directory.
Set `CMAKE_BUILD_PARALLEL_LEVEL` to control build parallelism.

The renderer components and hardware tests can be built independently of
Celestia and OpenGL:

```sh
cmake -S src/celrender/webgpu -B build/webgpu-native -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_PREFIX_PATH="$PWD/build/webgpu-deps/install-arm64" \
  -DENABLE_WEBGPU_GPU_TESTS=ON
cmake --build build/webgpu-native
ctest --test-dir build/webgpu-native --output-on-failure
```

These tests require a real GPU. They verify device creation, render-target
resize and MSAA resolve, tightly packed readback, the WGSL PSF cone/glow passes,
RGBA and BC texture uploads, linear-light sRGB mipmaps, material maps, indexed
textured meshes, depth/alpha blending, HDR display curves, atmospheric
transmission, antialiased line widths/clipping/depth, error reporting and native Metal-layer presentation. The full
build also tests catalog traversal, engine image conversion, CMOD materials,
shared planetary depth, physical and legacy atmospheres, offscreen eclipse
casters, cloud/atmosphere ordering, ring splitting, model primitives, portable BC
decoding, constellation settings and companion-star lighting at 1x and 4x MSAA.
Galaxy tests also verify HDR sky preservation across the star pass, visibility,
detail and distance limits. Globular tests cover central clouds, resolved stars,
core-density fading, close-range morphing, subpixel stars, DPI and visibility.
Nebula tests cover unlit material semantics, overlapping alpha geometry and
catalog visibility and distance controls.
These tests fail rather than
silently switching to a software or null adapter.

To build the catalog preview, install the normal Celestia dependencies above,
then configure a full build:

```sh
cmake -S . -B build/webgpu-app -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 \
  -DCMAKE_PREFIX_PATH="$PWD/build/webgpu-deps/install-arm64;/opt/homebrew" \
  -DENABLE_WEBGPU=ON -DENABLE_WEBGPU_PREVIEW=ON \
  -DENABLE_WEBGPU_GPU_TESTS=ON -DENABLE_TESTS=ON
cmake --build build/webgpu-app
ctest --test-dir build/webgpu-app --output-on-failure
build/webgpu-app/src/celestia/webgpu/celestia-webgpu.app/Contents/MacOS/celestia-webgpu \
  --dir /path/to/installed/share/celestia
```

For the experimental Qt window, add `-DENABLE_QT6=ON -DENABLE_WEBGPU_QT=ON` to that configuration
and build `celestia-qt6`. The macOS app bundle is
`build/webgpu-app/src/celestia/qt/celestia-qt6.app`; its executable accepts the
normal Qt `--dir /path/to/installed/share/celestia` option. With no arguments it
uses the configured installation data directory (or `CELESTIA_DATA_DIR`).
The normal GL Qt widget remains available by configuring `ENABLE_WEBGPU_QT=OFF`.

For the experimental SDL window, configure `-DENABLE_SDL=ON -DENABLE_WEBGPU=ON
-DENABLE_WEBGPU_SDL=ON` and build `celestia-sdl`. Its macOS bundle is
`build/webgpu-sdl/src/celestia/sdl/celestia-sdl.app` when using
`-B build/webgpu-sdl`. It reads data from the configured installation data
directory; install Celestia's data there before launching. Set
`ENABLE_WEBGPU_SDL=OFF` to build the normal GL SDL frontend instead.

The preview starts facing Earth's sunlit side at J2000. `--target Sol/Mars`
selects another catalog body; `--stars-only` disables planetary systems.
Nearby planets and moons share the same scene depth. Physical atmosphere and
display-curve settings are read from the configuration file.
Unsupported model primitives, unsupported texture uploads and missing textures
produce an explicit error instead of silently substituting content.
Drag to look around and scroll to change the field of view. `/` toggles
constellation diagrams; Ctrl+B toggles constellation boundaries; `o` toggles orbits; `;` toggles the
equatorial grid; `u` toggles galaxies
and `U` toggles globular clusters; `^` toggles nebulae.
Keys `1`, `2`, and `3` visit Earth, M 31, and M 13.
Home and End move closer to and farther from the selected planetary target.
`v` cycles the production HUD detail level.
`l` toggles planetary and lunar labels.
`n` toggles star and deep-sky labels; `m` toggles a marker on the current selection.
`c` toggles the selection cursor/pointer; `p` toggles surface-location labels.
`g`, `a`, and `t` toggle a planetographic grid, body axes, and the solar
visible-region outline on the selected body.
`--target` also accepts deep-sky catalog names. `--conf` selects
an alternate configuration file. For launching the app bundle without command
line arguments, set `CELESTIA_WEBGPU_DATA_DIR` when configuring the build.
The preview still links the existing Celestia core, including its legacy GL
dependencies, but creates no GL context and draws/presents through WebGPU.

### Matched captures and final performance checks

On macOS desktop GL builds with `ENABLE_WEBGPU_GPU_TESTS=ON`,
`webgpu_rendercheck` runs either native CGL or Dawn without opening a preview
window. It uses the same installed assets, fixed observer/time, projection zoom,
render settings and deterministic galaxy seed. The Python 3 standard-library
runner alternates backend order and rejects mismatched capture metadata:

```sh
python3 test/integration/webgpu_rendercheck.py \
  --binary build/webgpu-app/src/webgpu_rendercheck \
  --data /path/to/installed/share/celestia \
  --output build/webgpu-deps/parity --samples 1 4
```

By default this only captures images; it does not measure performance. Scenes
include Earth exterior/close/night, Saturn, stars, M 31, M 13, Sun, ISS and Cassini
(the spacecraft require the standard extras). Each run writes a PNG, settings
JSON and log. Inspect representative images before benchmarking.
The runner defaults to calibrated linear lighting; use `--lighting legacy` to
compare the nonlinear path with matching GL settings.
Explicit diagnostic scenes `earth-surface`, `earth-no-clouds`,
`earth-close-surface` and `earth-close-no-clouds` isolate material,
atmospheric and cloud costs; they are not included in the default scene set.
Set `CELESTIA_WEBGPU_DUMP_SHADERS=1` for native Dawn shader diagnostics, not timing runs.

As the final validation step, add `--frames 240 --runs 3 --sizes 512 1536`.
The default 180 warmup frames precede each measurement run. CSVs and
`summary.json` contain render-thread CPU time, submission wall time and serialized
frame-completion distributions, including p50/p95/p99 and individual runs.
Completion time includes queue waits but excludes screenshot readback and
onscreen presentation. Its reciprocal is an offscreen serialized rate, **not**
onscreen FPS or isolated GPU execution time. CPU measurements exclude resource
workers and driver threads. Keep other GPU workloads closed during these checks.
The summary records hardware, relevant build options and source provenance;
all captures from a run use the same installed data directory.
Use `--in-flight 3` in a separate run to measure bounded, steady-state frame
throughput rather than serialized completion latency. GL uses completion fences
and Dawn uses queue-completion futures with the same pipeline depth. The measured
intervals exclude initial pipeline fill and final drain; they are neither input
latency nor onscreen FPS. Metadata distinguishes the two measurement modes.

## Celestia Install instructions for Windows (Visual Studio Code)

You will need the following

* Visual Studio Code
* Visual Studio Build Tools 2022 (or Visual Studio 2022 with C++ build tools)
* CMake (3.19 or later)s
* vcpkg with the following extensions:
  - C/C++
  - CMake Tools

Use vcpkg to install the following packages:

* boost-container
* boost-container-hash
* boost-smart-ptr
* eigen3
* fmt
* freetype
* gettext\[tools\]
* gperf
* libepoxy
* libjpeg-turbo
* libpng
* luajit

Front ends (depending on whether you want to use the Qt6 front-end or the SDL
front-end, you only need one of these):

* qtbase\[windeployqt\]
* sdl2

Optional packages:

* cspice
* ffmpeg\[x264\]
* icu
* libavif
* meshoptimizer
* qtbase\[windeployqt\]

In Visual Studio Code, create the workspace settings file at
.vscode\settings.json and add the following sections:

```json
{
  "cmake.configureSettings": {
    "CMAKE_TOOLCHAIN_FILE": "<path_to_vcpkg>/scripts/buildsystems/vcpkg.cmake",
    "ENABLE_QT6": true,
    "USE_WIN_ICU": true
  }
}
```

Replace the `<path_to_vcpkg>` in the `CMAKE_TOOLCHAIN_FILE` variable with the
path to your installation of vcpkg.

If you want to use the pre-compiled Qt libraries from the Qt installer, you
need to add the `Qt6_DIR` key to the `cmake.configureSettings` section to
`<path_to_qt>/msvc2022_64/lib/cmake/Qt6`.

If you want to build the SDL front-end instead of the Qt6 front-end, you can
replace the `ENABLE_QT6` key with `ENABLE_SDL`.

On versions of Windows older than Windows 10 1903, you will need to set
`USE_WIN_ICU` to `false`. You will then need to install it via vcpkg.

Optional features (see below) can be enabled by adding additional keys to
the `cmake.configureSettings` section. These will also require installing the
corresponding packages from vcpkg.

For faster build times, it is also possible to specify the Ninja generator and
a number of parallel builds:

```jsonc
{
  "cmake.configureSettings": {
    // ...
  },
  "cmake.generator": "Ninja",
  "cmake.parallelJobs": 10
}
```

Select a number of parallel jobs less than or equal to the number of CPU cores
you have available.

The build can then be triggered by using the CMake (build) command from the
command palette (CTRL+P). The first time you do this, it will ask you to
select which compiler to use, choose the entry that corresponds to the
processor architecture of your computer.

## Celestia Install instructions for Windows (MINGW64), qt-only

NOTE: this part is not up to date!

It is recommended to build the source with MSYS2
https://www.msys2.org/ .

Do the following in the MINGW64 shell (mingw64.exe).

Install required packages:

```
pacman -S mingw-w64-x86_64-toolchain
pacman -S base-devel
pacman -S git
pacman -S mingw-w64-x86_64-cmake
pacman -S mingw-w64-x86_64-libepoxy mingw-w64-x86_64-lua
pacman -S mingw-w64-x86_64-mesa
pacman -S mingw-w64-x86_64-fmt mingw-w64-x86_64-eigen3 mingw-w64-x86_64-luajit
```

Install optional packages:

```
pacman -S mingw-w64-x86_64-qt6
pacman -S mingw-w64-x86_64-sdl2
```

Clone the source and go to the source directory.

Configure and build:

```
mkdir build
cd build
cmake .. -G"MSYS Makefiles"
mingw32-make.exe -jN
```

Instead of N, pass a number of CPU cores you want to use during a build.

To build in debug configuration, you have to use lld linker instead of the
default linker in gcc.

```
pacman -S mingw-w64-x86_64-lld mingw-w64-x86_64-lldb
```

Follow by:

```
cmake .. -G "MSYS Makefiles" -DCMAKE_CXX_FLAGS='-fuse-ld=lld' -DCMAKE_BUILD_TYPE=Debug
```

Then do `mingw32-make.exe`.

## Celestia Install instructions for macOS, qt-only

Currently Qt frontend is the only available option for macOS users building
Celestia from source.

Install the latest Xcode:

  You should be able to get Xcode from the Mac App Store.

Install Homebrew

  Follow the instructions on https://brew.sh/

Install required packages:

```
brew install pkg-config cmake fast_float fmt gettext gperf libepoxy libpng lua qt@6 jpeg eigen freetype boost icu4c
```

Install optional packages:

```
brew install cspice ffmpeg libavif
```

Follow common building instructions to fetch the source.

Configure and build:

```
mkdir build
cd build
cmake .. -DCMAKE_PREFIX_PATH="$(brew --prefix icu4c)"
make -jN
```

Instead of N, pass a number of CPU cores you want to use during a build.

Install:

```
make install
```

Celestia will be installed into /usr/local by default, with data files landing
in /usr/local/share/celestia, but you may want to specify a new location with
the following option to cmake: `-DCMAKE_INSTALL_PREFIX=/another/path`.

## Supported CMake parameters

List of supported parameters (passed as `-DPARAMETER=VALUE`):

 Parameter             | TYPE | Default | Description
-----------------------|------|---------|--------------------------------------
| CMAKE_INSTALL_PREFIX | path | \*      | Prefix where to install Celestia
| CMAKE_PREFIX_PATH    | path |         | Additional path to look for libraries
| LEGACY_OPENGL_LIBS   | bool | \*\*OFF | Use OpenGL libraries not GLvnd
| ENABLE_CELX          | bool | ON      | Enable Lua scripting support
| ENABLE_SPICE         | bool | OFF     | Enable NAIF kernels support
| ENABLE_NLS           | bool | ON      | Enable interface translation
| ENABLE_QT6           | bool | OFF     | Build Qt6 frontend
| ENABLE_SDL           | bool | OFF     | Build SDL frontend
| ENABLE_FFMPEG        | bool | OFF     | Support video capture using ffmpeg
| ENABLE_LIBAVIF       | bool | OFF     | Support AVIF texture using libavif
| ENABLE_MINIAUDIO     | bool | OFF     | Support audio playback using miniaudio
| ENABLE_TOOLS         | bool | OFF     | Build tools for Celestia data files
| ENABLE_GLES          | bool | OFF     | Use OpenGL ES 3.0 in rendering code
| USE_QT6              | bool | OFF     | Use Qt6 in Qt frontend
| USE_MESHOPTIMIZER    | bool | OFF     | Use meshoptimizer when loading models

Notes:
 \* /usr/local on Unix-like systems, c:\Program Files or c:\Program Files (x86)
   on Windows depending on OS type (32 or 64 bit) and build configuration.
 \*\* Ignored on Windows systems.

Parameters of type "bool" accept ON or OFF value. Parameters of type "path"
accept any directory.

On Windows systems two additonal options are supported:
- `CMAKE_GENERATOR_PLATFORM` - can be set to `x64` on 64-bit Windows to build
  64-bit Celestia. To build 32-bit Celestia it should be `Win32`.
- `CMAKE_TOOLCHAIN_FILE` - location of vcpkg.cmake if vcpkg is used.

Please note that not all options are compatible:
- `ENABLE_GLES` is not compatible with `ENABLE_QT6` if your Qt installation
  doesn't support OpenGL ES.

## Installing the content

See that the above build instructions are *not* enough to get a running
Celestia installation, as they are only for the binaries.
The content -- which is kept in a separate git repository at
https://github.com/CelestiaProject/CelestiaContent -- also needs to be
installed:

```
git clone https://github.com/CelestiaProject/CelestiaContent.git
cd CelestiaContent
mkdir build
cd build
cmake ..
make
sudo make install
```

Executable files
----------------

As said previously Celestia provides several user interfaces, accordingly with
interfaces it's built with it has different executable files installed to
${CMAKE_INSTALL_PREFIX}/bin (e.g. with default CMAKE_INSTALL_PREFIX on
Unix-like systems they are installed into `/usr/local/bin`).

Here's the table which provides executable file names accordingly to interface:

 Interface  | Executable name
|-----------|----------------|
| Qt6       | celestia-qt6
| SDL       | celestia-sdl
| WIN       | celestia-win
