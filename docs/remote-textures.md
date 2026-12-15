# HTTP textures

Texture handles can refer to an HTTP(S) URL instead of a local texture name.
This applies to surface maps, clouds, rings, and star textures. Local texture
lookup and CMOD filename validation are unchanged.

## Frontend integration

Remote loading is disabled unless the frontend opts in before
`CelestiaCore::initSimulation()`:

```cpp
#include <celengine/remotetexture.h>

core.setHttpRequestHandler(myHttpHandler);
celestia::engine::RemoteTextureOptions options;
options.cacheDirectory = absoluteAppCacheDirectory / "textures";
core.setRemoteTextureOptions(options);
```

Use the existing `HttpRequestHandler` transport. `CelestiaCore::tick()` starts and
polls texture requests on the scripting/HTTP-owner thread, independently of
whether any script is running. Network waits do not occupy resource decode
workers. Cache scanning, validation, and image decoding run off the render
thread; GPU uploads retain the existing per-frame upload budget.

The cache directory must be absolute, dedicated to this cache, and exclusively
owned by one live cache instance. The frontend is responsible for user consent,
network policy, and choosing its platform's purgeable cache location. When
enabled, script texture setters can trigger downloads without script system
access. Direct script HTTP calls still require it. Options are fixed for the
cache lifetime; the HTTP handler can be replaced using `setHttpRequestHandler()`.
Applications using `TextureManager` without `CelestiaCore` can create a
`RemoteTextureCache`, configure it on `TexturePaths` before sharing that registry,
and call its `tick()` on the HTTP-owner thread.
`shutdown()` cancels requests and joins cache I/O on that thread; `CelestiaCore`
calls it before teardown even if another object still holds a cache reference.

## Catalog syntax

```text
Texture "https://example.org/textures/earth.png?version=3"
NormalMap "https://example.org/textures/earth.dxt5nm"
```

A URL names one exact resource at all three texture-resolution settings.
Remote resolution-directory guessing and wildcard probing are not performed.
Queries participate in cache identity; fragments do not. URLs are kept separate
from local filesystem paths internally. A supported filename extension selects
the decoder; extensionless endpoints are recognized from their file signatures.
For DXT5 normal maps, retain the `.dxt5nm` suffix to preserve their interpretation.

## Remote virtual textures

A local or downloaded `.ctx` can describe a dense remote tile pyramid:

```text
VirtualTexture
{
    ImageDirectory "https://example.org/earth/v3"
    BaseSplit 0
    TileSize 512
    TileType "dds"
    TilePrefix "tx_"
    Levels 8
}
```

Downloaded descriptors use a single group of scalar fields. Remote `BaseSplit`
is limited to 0–4 so the coarsest grid never exceeds 32 by 16 tiles.
`Levels` is required for remote sources and must be positive. `BaseSplit + Levels`
cannot exceed 13 (8,192 horizontal tiles at the finest level).
Tile URLs follow the existing convention:
`<ImageDirectory>/level<N>/<TilePrefix><u>_<v>.<TileType>`.
`BaseSplit` and tile coordinates have the same meaning as in local VTs.
Nodes are created lazily, coarse requests receive higher priority, and resident
ancestor tiles remain visible while refinements download or fail.
Tiles require power-of-two dimensions. They are validated and cached separately
from ordinary textures so an invalid tile can be retried at the same URL.

Remote descriptors must use an absolute HTTP(S) `ImageDirectory` without a query
or fragment. Use a URL-safe `TilePrefix` without spaces or `#`.
Downloaded descriptors cannot reference local files or resolve relative paths against
the cache directory. This also avoids ambiguity after descriptor redirects.
Use a versioned directory for each tile dataset so different generations cannot
be mixed. Sparse availability manifests and arbitrary URL templates are not
implemented; missing fine tiles use ancestor fallback and bounded retry.
Local VTs still discover their levels and sparse tiles from directories.

## Cache and limits

The shared encoded-file cache deduplicates downloads independently of GPU
texture flags and shadow-map consumers. Immutable payload files are validated
before an atomic metadata-index update publishes them. Failed replacements do
not overwrite a usable version. Eviction protects files awaiting first delivery
and files with active decode leases. GPU eviction does not discard downloaded data.

HTTP freshness uses `Cache-Control`, `Date`, `Age`, and `Expires`; stale entries
use `ETag`/`Last-Modified` conditional GETs. Responses without explicit freshness
are revalidated on subsequent loads, not on every rendered frame. `no-store`
and responses with `Vary` use temporary files only. `no-cache` requires
validation, and `must-revalidate` prevents stale-on-error reuse. This is a private
asset cache, not a general browser cache; unsupported freshness heuristics are
handled conservatively.

Defaults are a 512 MiB encoded-payload disk budget, four active transfers or
validations globally, two per host, 256 pending assets, and a 15-second network
timeout. Disk LRU maintenance runs every 30 seconds; `trim()` schedules an
immediate pass. The budget is soft while files are leased; metadata and up to
one concurrency window of staging files are additional overhead. Abandoned
staging files are cleaned on cache startup.

The transport's existing hard download limit is 64 MiB per file. A smaller
`maxDownloadBytes` additionally rejects oversized completed downloads; adapters
using the existing protocol may still receive up to the transport limit.
Downloaded descriptors are limited to 1 MiB. Image decoding retains the image
loaders' dimension limits. `diskBudgetBytes = 0` disables persistent payloads.
`offline` prohibits network requests; `allowStaleOnError` controls best-effort
stale reuse, except where response directives forbid it.

Transport failures, timeouts, missing tiles, and invalid payloads are logged and
retried with backoff rather than permanently poisoning a visible texture.
GPU resources already loaded are not hot-reloaded in place: revalidation occurs
when a texture or tile needs loading again.

## Tests

The ordinary unit suite uses a fake transport for cache identity, revalidation,
freshness, corrupt responses, retry, limits, file leases, and descriptor parsing.
On macOS, the native test can also use MobileCelestia's actual NSURLSession
adapter without launching an app:

```sh
cmake -S . -B build -DENABLE_TESTS=ON \
  -DCELESTIA_TEST_HTTP_TRANSPORT=/path/to/MobileCelestia/CelestiaCore/App/CelestiaScriptHTTP.mm
cmake --build build --target unit integration httptexture-native
ctest --test-dir build --output-on-failure
python3 test/integration/httptexture_native.py build/test/integration/httptexture-native
```

The loopback test checks actual raster and VT GPU pixels, coarse fallback,
conditional revalidation, deduplication, and offline reuse through an offscreen
CGL context. Its server and context are shut down when the test finishes.
