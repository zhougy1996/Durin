#include "ImportedSceneInternal.h"
#include "TextureDDSImport.h"
#include "Misc/StringHelper.h"

namespace Durin::AssetForge::Builtins::Private
{
	auto ImportSceneImage(FImportedSceneContext& Context, std::string TexturePath, FByteView Embedded,
		std::string EncodingHint, std::unordered_map<std::string, uint32>& ImageIndices,
		uint64& EmbeddedByteCount, uint32& OutImageIndex) -> bool
	{
		if (CheckSceneDecodeCancellation(Context, TexturePath)) return false;
		std::ranges::replace(TexturePath, '\\', '/');
		if (const auto Existing = ImageIndices.find(TexturePath); Existing != ImageIndices.end())
		{
			OutImageIndex = Existing->second;
			return true;
		}
		if (Context.Document.Images.size() >= MaxImportedImages)
		{
			return FailImport(Context, ESceneImportDiagnosticCategory::ResourceLimitExceeded,
				"images", "Imported image count exceeds the limit.");
		}

		FImportedImage Imported;
		FByteView EncodedBytes;
		FByteBuffer OwnedBytes;
		if (!Embedded.empty())
		{
			if (Embedded.size() > MaxImportedImageEncodedBytes)
			{
				return FailImport(Context, ESceneImportDiagnosticCategory::ResourceLimitExceeded,
					TexturePath, "Embedded image exceeds the per-image byte limit.");
			}
			OwnedBytes.assign(Embedded.begin(), Embedded.end());
			EncodedBytes = OwnedBytes;
			EmbeddedByteCount += OwnedBytes.size();
			if (EmbeddedByteCount > MaxImportedEmbeddedImageBytes)
			{
				return FailImport(Context, ESceneImportDiagnosticCategory::ResourceLimitExceeded,
					TexturePath, "Embedded image bytes exceed the aggregate limit.");
			}
			Imported.StableIdentity = std::format("embedded:{}", TexturePath);
			Imported.SuggestedName = std::format("Embedded_{}", Context.Document.Images.size());
		}
		else
		{
			std::filesystem::path DependencyPath;
			std::string NormalizedUri;
			if (!ResolveDependencyPath(Context.RootPath, TexturePath, DependencyPath, NormalizedUri))
			{
				return FailImport(Context, ESceneImportDiagnosticCategory::UnsafeDependencyPath,
					TexturePath, std::format("Material texture path '{}' escapes the source directory.", TexturePath));
			}
			std::string Error;
			if (!ReadFileBytes(DependencyPath, MaxImportedImageEncodedBytes, OwnedBytes, Error))
			{
				return FailImport(Context, ESceneImportDiagnosticCategory::MissingDependency,
					NormalizedUri, Error);
			}
			uint32 DependencyIndex = 0;
			if (!AppendDependency(Context, EImportedDependencyRole::Image,
				std::format("image:{}", NormalizedUri),
				MakeDependencySourcePath(Context.Options.RootSourcePath, NormalizedUri), OwnedBytes, &DependencyIndex)) return false;
			Imported.StableIdentity = std::format("external:{}", NormalizedUri);
			Imported.SuggestedName = DependencyPath.stem().string();
			Imported.ExternalDependencyIndex = DependencyIndex;
			EncodingHint = NormalizedUri;
			EncodedBytes = OwnedBytes;
		}
		if (StringUtils::FoldAscii(EncodingHint) == ".dds" || IsDDSFile(EncodingHint))
			Imported.Encoding = EImportedImageEncoding::DDS;
		else if (!EncodingFromMimeOrPath({}, EncodingHint, Imported.Encoding))
		{
			return FailImport(Context, ESceneImportDiagnosticCategory::UnsupportedEncoding,
				TexturePath, "Material image encoding is unsupported.");
		}
		std::string ImageError;
		if (!ValidateImageBytes(Imported.Encoding, EncodedBytes, Imported.PixelCount, ImageError))
		{
			return FailImport(Context, ESceneImportDiagnosticCategory::InvalidValue,
				TexturePath, ImageError);
		}
		Imported.EncodedByteCount = EncodedBytes.size();
		if (!Imported.ExternalDependencyIndex.has_value())
			Imported.EmbeddedEncodedBytes = std::move(OwnedBytes);
		OutImageIndex = static_cast<uint32>(Context.Document.Images.size());
		ImageIndices.emplace(TexturePath, OutImageIndex);
		Context.Document.Images.push_back(std::move(Imported));
		return true;
	}
}
