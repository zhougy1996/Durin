# Texture Cooked Base-State Fixtures

`CookedPackages/Game/` contains the corresponding source-free Win64 Game packages.
Their native `PlatformData` identities remain declared by the concrete family.
The Volume TXPL payload is external while the smaller 2D and Cube payloads are
inline. The packages use DAST v18 and TXPL schema 3 with a 76-byte header.
The 2026-10-11 format cutover removed the producer word and regenerated each
package through the current DAST writer. Pixel bytes, mip ranges, formats,
dimensions and concrete-family field identities are unchanged.

Registry metadata was upgraded to section version 3 on 2026-10-25 through the
construct-free package reader and writer; bulk payload bytes remain identical.

The 2026-11-10 repository-wide upgrade re-emitted all three packages as DAST v11
with registry-v4 metadata. The detached linker values and bulk bytes were
preserved; the one-time conversion code was removed after regeneration.

The v12 migration records Public on the three cooked texture exports. They
carry no editor Standalone flag.

The v13 migration moved Bulk descriptors into Values and preserved the original
texture payloads and export flags.

The v14 migration replaced type and schema sections with inline property tags.
All three packages retained their original texture payloads and object flags.

The v17 migration moved package flags into the 112-byte summary. All three
packages have a zero mask and retain identical Imports, Exports, Values
and raw bulk data.

The v18 migration added the saved hash and export classes, moved custom
versions into Registry, and preserved all texture and external bulk bytes.

Tests copy these read-only inputs into their process sandbox before loading
them. Regenerate them only when intentionally changing the cooked wire format.
