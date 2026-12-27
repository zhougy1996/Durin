#include "AssetForge/Builtins/ImportedScene.h"
#include "MeshDescription/MeshDescription.h"

#include "ImportedSceneInternal.h"

#include "Misc/StringHelper.h"

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

namespace Durin::AssetForge::Builtins
{
	using namespace Durin;
	auto IsSceneSurfaceImageEncodingSupported(EImportedImageEncoding Encoding) -> bool
	{
		switch (Encoding)
		{
		case EImportedImageEncoding::Png:
		case EImportedImageEncoding::Jpeg:
		case EImportedImageEncoding::Bmp:
		case EImportedImageEncoding::DDS:
		case EImportedImageEncoding::Tga:
			return true;
		}
		return false;
	}

	namespace
	{
		constexpr unsigned int MeshFlags = aiProcess_Triangulate | aiProcess_FlipUVs | aiProcess_GenSmoothNormals
			| aiProcess_CalcTangentSpace | aiProcess_JoinIdenticalVertices;

		auto DecodeDocument(Private::FImportedSceneContext& Context) -> bool
		{
			const auto& Path = Context.RootPath;
			const auto& Options = Context.Options;
			if (!Private::IsValidSourcePath(Options.RootSourcePath))
				return Private::FailImport(Context, ESceneImportDiagnosticCategory::UnsafeDependencyPath,
					Options.RootSourcePath, "Root source path is not a normalized source filename.");

			FByteBuffer RootBytes;
			std::string Error;
			if (!Private::ReadFileBytes(Path, MaxImportedSceneSourceBytes, RootBytes, Error))
				return Private::FailImport(Context, std::filesystem::exists(Path)
					? ESceneImportDiagnosticCategory::ResourceLimitExceeded
					: ESceneImportDiagnosticCategory::MissingDependency, "root", std::move(Error));
			if (!Private::AppendDependency(Context, EImportedDependencyRole::RootScene,
				"root", Options.RootSourcePath, RootBytes)) return false;

			const auto Extension = StringUtils::FoldAscii(Path.extension().string());
			const bool bGltf = Extension == ".gltf" || Extension == ".glb";
			Assimp::Importer Importer;
			const aiScene* Scene;
			if (bGltf)
			{
				FByteBuffer Projection;
				if (!Private::ImportGltfFormat(Context, RootBytes, Extension == ".glb", Projection)) return false;
				Scene = Importer.ReadFileFromMemory(Projection.data(), Projection.size(), MeshFlags, "gltf");
			}
			else if (Extension == ".fbx")
				Scene = Importer.ReadFileFromMemory(RootBytes.data(), RootBytes.size(), MeshFlags, "fbx");
			else Scene = Importer.ReadFile(Path.generic_string(), MeshFlags);
			if (!Scene || (Scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !Scene->mRootNode)
				return Private::FailImport(Context, ESceneImportDiagnosticCategory::InvalidValue, "root",
					Importer.GetErrorString());

			if (!bGltf && !Private::ImportAssimpFormat(*Scene, Context)) return false;
			auto& Document = Context.Document;
			if (bGltf) Document.MetersPerUnit = 1.0;
			else if (Extension == ".fbx" && Scene->mMetaData)
			{
				// FBX UnitScaleFactor is centimeters per current file unit. OriginalUnitScaleFactor
				// describes the pre-export document and must not contribute a second conversion.
				double Centimeters;
				float Single;
				if (Scene->mMetaData->Get("UnitScaleFactor", Centimeters))
					Document.MetersPerUnit = Centimeters / 100.0;
				else if (Scene->mMetaData->Get("UnitScaleFactor", Single))
					Document.MetersPerUnit = static_cast<double>(Single) / 100.0;
			}
			if (Document.Materials.empty()) Document.Materials.push_back({.SourceMaterialIndex = 0});
			if (!Private::ImportAssimpDocumentGeometry(*Scene, Options, bGltf, Document, Error))
				return Private::FailImport(Context, ESceneImportDiagnosticCategory::InvalidReference,
					"meshes", std::move(Error));
			return true;
		}
	}

	auto ImportDocumentFromFile(std::string_view FilePath, FImportedDocument& OutDocument,
		const FMeshImportOptions& Options) -> bool
	{
		const std::filesystem::path Path(FilePath);
		Private::FImportedSceneContext Context{Path, Options};
		if (!DecodeDocument(Context))
		{
			OutDocument = {};
			OutDocument.Diagnostics = std::move(Context.Document.Diagnostics);
			return false;
		}
		OutDocument = std::move(Context.Document);
		return true;
	}

	auto Private::ImportGeometryFromMemory(FByteView EncodedBytes, std::string_view ExtensionHint,
		const FMeshImportOptions& Options) -> std::expected<FMeshDescription, std::string>
	{
		if (EncodedBytes.empty() || EncodedBytes.size() > MaxImportedSceneSourceBytes)
			return std::unexpected("Invalid static mesh source size.");
		auto Hint = StringUtils::FoldAscii(ExtensionHint);
		if (!Hint.empty() && Hint.front() == '.') Hint.erase(Hint.begin());
		Assimp::Importer Importer;
		const auto* Scene = Importer.ReadFileFromMemory(EncodedBytes.data(), EncodedBytes.size(), MeshFlags, Hint.c_str());
		if (!Scene || (Scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE) || !Scene->mRootNode)
			return std::unexpected(Importer.GetErrorString());

		FImportedDocument Document;
		for (uint32 Index = 0; Index < Scene->mNumMaterials; ++Index)
		{
			aiString Name;
			if (Scene->mMaterials[Index]) Scene->mMaterials[Index]->Get(AI_MATKEY_NAME, Name);
			Document.Materials.push_back({.SourceMaterialIndex = Index, .SourceName = Name.C_Str()});
		}
		if (Document.Materials.empty()) Document.Materials.push_back({.SourceMaterialIndex = 0});
		std::string Error;
		if (!ImportAssimpDocumentGeometry(*Scene, Options, false, Document, Error))
			return std::unexpected(std::move(Error));
		return ExpandImportedDocument(Document);
	}
}
