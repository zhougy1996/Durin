# Core Image Codec

Summary: Defines the asset-independent encoded-image codec boundary owned by Core.

Modules: Core

`Image/Image.h` owns the shared raw-image vocabulary: checked image descriptions,
format and gamma metadata, owning images, immutable lifetime-safe views,
conversion, and channel analysis. `Image/ImageDecoder.h` is the public
bytes-to-pixels boundary for built-in LDR images, Radiance HDR, and exact
grayscale16 PNG input. Its compatibility decoded result shapes also live in
`Image/Image.h` and convert to the shared image value. Core does not attach asset,
package, source-provenance, import, DDC, Cook, or publication policy to those
values, and stb headers remain private to one Core implementation translation
unit.

`Image/ImageEncoder.h` owns the inverse asset-independent boundary for tightly
packed, top-left-origin RGBA8 pixels or an equivalent checked image view.
`EncodeRgba8Png` produces a compressed
RGBA PNG and clears its output on invalid dimensions or byte counts. PNG chunk,
checksum, filtering, and DEFLATE details remain private to Core.

Memory decode is authoritative. File overloads are thin convenience wrappers
for non-transactional preview and test callers; direct family importers capture an
immutable byte snapshot first and uses those same bytes for hashing, decoding,
diagnostics, and build composition. Codec extension capability does not admit a
source to an asset workflow. Texture2D, TextureCube, and Scene each own
an independent family source-policy predicate.

The general LDR decoder returns top-left-origin RGBA8 with the source channel
count and transparency flag. `DecodeTextureSourceFromMemory` preserves G8 or
G16 for single-channel PNG and G8 for grayscale JPEG. Color, grayscale with
alpha, and PNG color-key transparency use the RGBA8 path. Radiance output is top-left-origin finite nonnegative linear
RGB float data and accepts only `-Y height +X width`. Grayscale16 PNG output is
top-left-origin row-major unsigned samples and requires color type 0, 16-bit
samples, standard compression/filtering, and non-interlaced rows. All three
decoder families return only an error on failure, with no partial image value.

The LDR `DecodeImageFromMemory` and `DecodeImageFromFile` APIs return
`std::expected<FDecodedImage, FImageDecodeError>`, owning pixels only on success.
Failures retain encoded size, decoded header dimensions, caller limits, and an
owned filename for file calls. File inspection and reading share one optional
`FFileSystemError` cause, preserving contextual text and the native error without a
duplicate system-error field.
Local `ToString` overloads in `ImageDecoder.cpp` are the presentation adapters.
Import and thumbnail contracts that still expose strings call them explicitly.
Grayscale PNG returns `expected<FDecodedGrayscale16Image, FGrayscale16DecodeError>`;
The Radiance RGB APIs return `expected<FDecodedFloatImage, FRadianceHDRDecodeError>`.
`DecodeRadianceRGBA32FFromMemory` uses the same scanline decoder to write
linear pixels with alpha one directly into an immutable `FImage`. This avoids
a separate full-size RGB allocation. The RGBA32F path also enforces the
`FImage` byte limit before allocating.
Their format-specific codes distinguish malformed headers, unsupported encoding,
limit failures and truncated packets. Errors retain encoded byte count, decoded
dimensions, caller limits, owned filename and an optional native file cause;
Radiance also retains the parser byte offset. Scanline helpers propagate enums
without constructing diagnostic text. Successful decode values own their pixels;
callers that replace existing image state decide when to publish the value.

Raw image formats cover G8, G16, RG8, RGBA8, RGBA16, R16F, RGBA16F, R32F,
and RGBA32F. Byte-size computation rejects zero or overflowing extents and
values above 512 MiB. Conversion performs explicit normalized/float channel
mapping and sRGB/linear transfer; a view retains its shared backing buffer so a
subresource remains valid after its source container is reset.

Both `FImage::TryCreate` overloads, decoded-value `ToImage` methods, and
`ConvertImage` return `expected<FImage, FImageError>`.
`AnalyzeImageChannels` returns `expected<FImageChannelAnalysis, FImageError>`.
Failures carry a domain error code and an owned diagnostic message, without a
partial output value. Callers publish a replacement only after checking success;
`IsValid` and checked byte-size queries retain their boolean contracts.

Default decode admission limits are 512 MiB encoded input, 256 million decoded LDR or
grayscale pixels, and 32 million Radiance pixels with a 16,384 dimension bound.
Callers may select smaller limits. `ImageCodecTests` owns extension, output,
orientation, malformed/truncated input, limit, encode round-trip, compression,
and failure-state contracts.
