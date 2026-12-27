#pragma once

#include "CoreMinimal.h"
#include "MeshDescription/MeshDescription.h"

#include "AssetForge/Builtins/ImportedDocument.h"

struct aiScene;

namespace Durin::AssetForge::Builtins::Private
{
	// Component slot order for all nonempty material partitions.
	auto CollectMaterialSlots(std::span<const FMeshDescriptionSection> Sections) -> std::vector<uint32>;

	// Synchronous decoder calls borrow the current worker's flag, including nested imports.
	inline thread_local const std::atomic<bool>* GSceneImportCancellation = nullptr;
	inline auto IsSceneImportCancellationRequested() -> bool
	{
		return GSceneImportCancellation && GSceneImportCancellation->load();
	}

	struct FImportedSceneContext
	{
		const std::filesystem::path& RootPath;
		const FMeshImportOptions& Options;
		FImportedDocument Document;
		uint64 DependencyBytes = 0;
	};

	auto AddDiagnostic(
		FImportedDocument& Scene,
		EImportDiagnosticSeverity Severity,
		ESceneImportDiagnosticCategory Category,
		std::string SourceIdentity,
		std::string Subject,
		std::string Message) -> bool;
	auto FailImport(
		FImportedSceneContext& Context,
		ESceneImportDiagnosticCategory Category,
		std::string Subject,
		std::string Message,
		std::string SourceIdentity = "root") -> bool;
	auto CheckSceneDecodeCancellation(
		FImportedSceneContext& Context,
		std::string_view Subject) -> bool;
	auto ReadFileBytes(
		const std::filesystem::path& Path,
		uint64 Limit,
		FByteBuffer& OutBytes,
		std::string& OutError) -> bool;
	auto AppendDependency(
		FImportedSceneContext& Context,
		EImportedDependencyRole Role,
		std::string StableIdentity,
		std::string SourcePath,
		FByteView Bytes,
		uint32* OutIndex = nullptr) -> bool;
	auto MakeDependencySourcePath(
		std::string_view RootSourcePath,
		std::string_view RelativeUri) -> std::string;
	auto IsValidSourcePath(std::string_view SourcePath) -> bool;
	auto ResolveDependencyPath(
		const std::filesystem::path& RootFile,
		std::string_view Uri,
		std::filesystem::path& OutPath,
		std::string& OutNormalized) -> bool;
	auto EncodingFromMimeOrPath(
		std::string_view MimeType,
		std::string_view Path,
		EImportedImageEncoding& OutEncoding) -> bool;
	auto ResolveImageEncoding(
		std::string_view MimeType,
		std::string_view Path,
		EImportedImageEncoding& OutEncoding) -> bool;
	auto ValidateImageBytes(
		EImportedImageEncoding Encoding,
		FByteView Bytes,
		uint64& PixelCount,
		std::string& OutError) -> bool;
	auto MakeUniqueName(
		std::string Name,
		uint32 Index,
		std::unordered_map<std::string, uint32>& NameCounts) -> std::string;

	auto ImportGltfFormat(FImportedSceneContext& Context, FByteView RootBytes,
		bool bGlb, FByteBuffer& OutAssimpProjection) -> bool;
	auto ImportFbxFormat(FImportedSceneContext& Context, FByteView Bytes, bool bImportSurface) -> bool;
	auto ImportSceneImage(FImportedSceneContext& Context, std::string TexturePath, FByteView Embedded,
		std::string EncodingHint, std::unordered_map<std::string, uint32>& ImageIndices,
		uint64& EmbeddedByteCount, uint32& OutImageIndex) -> bool;
	auto TransformPrimitive(FMeshDescriptionSection& Mesh, const FMatrix4f& Transform, std::string& Error) -> bool;
	auto ImportAssimpFormat(const aiScene& Scene, FImportedSceneContext& Context) -> bool;
	auto ImportAssimpDocumentGeometry(const aiScene& Scene,
		const FMeshImportOptions& Options, bool bGltf,
		FImportedDocument& Document, std::string& OutError) -> bool;

	auto CollectSceneNodes(const FImportedDocument& Document, std::span<const uint32> SceneIndices)
		-> std::expected<std::vector<uint32>, std::string>;
	auto ImportGeometryFromMemory(FByteView EncodedBytes, std::string_view ExtensionHint,
		const FMeshImportOptions& Options) -> std::expected<FMeshDescription, std::string>;
}
