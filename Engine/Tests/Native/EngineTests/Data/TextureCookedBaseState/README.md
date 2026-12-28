# Texture Cooked Base-State Fixtures

`CookedPackages/Game/` contains the corresponding source-free Win64 Game packages.
Their native `PlatformData` identities remain declared by the concrete family.
The Volume TXPL payload is external while the smaller 2D and Cube payloads are
inline. The packages use DAST v19 and TXPL schema 3 with a 76-byte header.
All three use the cooked projection with zero package flags and public
exports. The native stream owns `PlatformData`. The conversion preserved
pixel bytes, mip ranges, formats, dimensions and raw external data.

Tests copy these read-only inputs into their process sandbox before loading
them. Regenerate them only when intentionally changing the cooked wire format.
