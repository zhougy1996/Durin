#include "ImportedSceneInternal.h"
#include "MeshDescription/MeshDescription.h"

#include <assimp/material.h>
#include <assimp/scene.h>

namespace Durin::AssetForge::Builtins::Private
{
	using namespace Durin;
	static auto DiffuseTextureType(const aiMaterial& Material) -> aiTextureType
	{
		if (Material.GetTextureCount(aiTextureType_BASE_COLOR) == 1) return aiTextureType_BASE_COLOR;
		if (Material.GetTextureCount(aiTextureType_DIFFUSE) == 1) return aiTextureType_DIFFUSE;
		return aiTextureType_NONE;
	}

	auto ImportAssimpImage(
		const aiScene& Scene,
		std::string TexturePath,
		FImportedSceneContext& Context,
		std::unordered_map<std::string, uint32>& ImageIndices,
		uint64& EmbeddedByteCount,
		uint32& OutImageIndex) -> bool
	{
		FByteView Bytes;
		std::string Hint;
		if (const auto* Image = Scene.GetEmbeddedTexture(TexturePath.c_str()))
		{
			if (Image->mHeight != 0)
				return FailImport(Context, ESceneImportDiagnosticCategory::UnsupportedEncoding,
					TexturePath, "Uncompressed embedded textures are unsupported.");
			Bytes = {reinterpret_cast<const std::byte*>(Image->pcData), Image->mWidth};
			Hint = "." + std::string(Image->achFormatHint);
		}
		return ImportSceneImage(Context, std::move(TexturePath), Bytes, std::move(Hint), ImageIndices, EmbeddedByteCount, OutImageIndex);
	}

	auto AddAssimpShadingDiagnostic(
		const aiMaterial& SourceMaterial,
		uint32 MaterialIndex,
		FImportedSceneContext& Context) -> bool
	{
		int ShadingModel = aiShadingMode_NoShading;
		const bool bHasShadingModel =
			SourceMaterial.Get(AI_MATKEY_SHADING_MODEL, ShadingModel) == aiReturn_SUCCESS;
		const bool bPhong =
			bHasShadingModel
			&& (ShadingModel == aiShadingMode_Phong || ShadingModel == aiShadingMode_Blinn);
		const bool bUnknownShading =
			bHasShadingModel && ShadingModel == aiShadingMode_NoShading;
		const bool bHasUnsupportedTextures =
			SourceMaterial.GetTextureCount(aiTextureType_SPECULAR) > 0
			|| SourceMaterial.GetTextureCount(aiTextureType_NORMALS) > 0
			|| SourceMaterial.GetTextureCount(aiTextureType_LIGHTMAP) > 0
			|| SourceMaterial.GetTextureCount(aiTextureType_EMISSIVE) > 0
			|| SourceMaterial.GetTextureCount(aiTextureType_OPACITY) > 0
			|| SourceMaterial.GetTextureCount(aiTextureType_METALNESS) > 0
			|| SourceMaterial.GetTextureCount(aiTextureType_DIFFUSE_ROUGHNESS) > 0;
		if (!bPhong && !bUnknownShading && !bHasUnsupportedTextures) return true;
		if (AddDiagnostic(
			Context.Document,
			EImportDiagnosticSeverity::Warning,
			ESceneImportDiagnosticCategory::UnsupportedMaterialProperty,
			std::format("material:{}", MaterialIndex),
			bPhong ? "Phong" : "unmapped-material-properties",
			bPhong
				? "Phong/specular properties are not converted to metallic/roughness values."
				: "Structured source material properties outside the supported subset use the default fallback."))
		{
			return true;
		}
		return FailImport(
			Context,
			ESceneImportDiagnosticCategory::ResourceLimitExceeded,
			"diagnostics",
			"Import diagnostic limit exceeded.");
	}

	auto ImportAssimpFormat(
		const aiScene& Scene,
		FImportedSceneContext& Context) -> bool
	{
		if (Scene.mNumMaterials > MaxImportedSourceMaterials)
		{
			return FailImport(Context, ESceneImportDiagnosticCategory::ResourceLimitExceeded,
				"materials", "Source material count exceeds the limit.");
		}
		for (uint32 MaterialIndex = 0; MaterialIndex < Scene.mNumMaterials; ++MaterialIndex)
		{
			if (CheckSceneDecodeCancellation(Context, "materials")) return false;
			const aiMaterial* SourceMaterial = Scene.mMaterials[MaterialIndex];
			if (SourceMaterial == nullptr)
			{
				return FailImport(Context, ESceneImportDiagnosticCategory::InvalidReference,
					std::format("material:{}", MaterialIndex), "Assimp returned a null material.");
			}
			if (!AddAssimpShadingDiagnostic(*SourceMaterial, MaterialIndex, Context)) return false;
		}
		std::unordered_map<std::string, uint32> ImageIndices;
		uint64 EmbeddedByteCount = 0;
		for (uint32 TextureIndex = 0; TextureIndex < Scene.mNumTextures; ++TextureIndex)
		{
			if (CheckSceneDecodeCancellation(Context, "images")) return false;
			uint32 ImportedImageIndex = 0;
			if (!ImportAssimpImage(Scene,
				std::format("*{}", TextureIndex), Context, ImageIndices,
				EmbeddedByteCount, ImportedImageIndex)) return false;
		}
		Context.Document.Materials.reserve(Scene.mNumMaterials);
		for (uint32 MaterialIndex = 0; MaterialIndex < Scene.mNumMaterials; ++MaterialIndex)
		{
			if (CheckSceneDecodeCancellation(Context, "materials")) return false;
			const aiMaterial* SourceMaterial = Scene.mMaterials[MaterialIndex];
			if (SourceMaterial == nullptr)
			{
				return FailImport(Context, ESceneImportDiagnosticCategory::InvalidReference,
					std::format("material:{}", MaterialIndex), "Assimp returned a null material.");
			}
			FImportedMaterial Material;
			aiString Name;
			SourceMaterial->Get(AI_MATKEY_NAME, Name);
			Material.SourceName = Name.C_Str();

			aiColor4D Diffuse(1.0f, 1.0f, 1.0f, 1.0f);
			if (SourceMaterial->Get(AI_MATKEY_COLOR_DIFFUSE, Diffuse) == aiReturn_SUCCESS)
			{
				if (!std::isfinite(Diffuse.r) || !std::isfinite(Diffuse.g) ||
					!std::isfinite(Diffuse.b) || !std::isfinite(Diffuse.a))
				{
					return FailImport(Context, ESceneImportDiagnosticCategory::InvalidValue,
						std::format("material:{}", MaterialIndex), "Material diffuse color is non-finite.");
				}
				Material.BaseColorFactor = {Diffuse.r, Diffuse.g, Diffuse.b, Diffuse.a};
			}
			float Opacity = 1.0f;
			if (SourceMaterial->Get(AI_MATKEY_OPACITY, Opacity) == aiReturn_SUCCESS)
			{
				if (!std::isfinite(Opacity))
				{
					return FailImport(Context, ESceneImportDiagnosticCategory::InvalidValue,
						std::format("material:{}", MaterialIndex), "Material opacity is non-finite.");
				}
				Material.BaseColorFactor.a *= Opacity;
			}

			const auto TextureType = DiffuseTextureType(*SourceMaterial);
			if (TextureType == aiTextureType_NONE && (SourceMaterial->GetTextureCount(aiTextureType_BASE_COLOR) > 1
				|| SourceMaterial->GetTextureCount(aiTextureType_DIFFUSE) > 1))
			{
				if (!AddDiagnostic(Context.Document, EImportDiagnosticSeverity::Warning,
					ESceneImportDiagnosticCategory::UnsupportedMaterialProperty,
					std::format("material:{}", MaterialIndex), "layered-diffuse-texture",
					"Layered diffuse textures are not mapped to base color."))
				{
					return FailImport(Context, ESceneImportDiagnosticCategory::ResourceLimitExceeded,
						"diagnostics", "Import diagnostic limit exceeded.");
				}
			}
			if (TextureType != aiTextureType_NONE)
			{
				aiString TexturePath;
				unsigned int UVChannel = 0;
				if (SourceMaterial->GetTexture(TextureType, 0, &TexturePath, nullptr, &UVChannel) != aiReturn_SUCCESS)
				{
					return FailImport(Context, ESceneImportDiagnosticCategory::InvalidReference,
						std::format("material:{}", MaterialIndex), "Assimp material texture reference is invalid.");
				}
				if (UVChannel >= MaximumMeshDescriptionUVChannels)
				{
					return FailImport(Context, ESceneImportDiagnosticCategory::InvalidReference,
						TexturePath.C_Str(), "Material texture UV channel exceeds the imported UV limit.");
				}
				FImportedTextureBinding Binding;
				Binding.Semantic = EImportedTextureSemantic::BaseColor;
				Binding.UVChannel = UVChannel;
				if (!ImportAssimpImage(Scene,
					TexturePath.C_Str(), Context, ImageIndices,
					EmbeddedByteCount, Binding.ImageIndex))
					return false;
				Material.TextureBindings.push_back(Binding);
			}
			Context.Document.Materials.push_back(std::move(Material));
		}
		return true;
	}
}
