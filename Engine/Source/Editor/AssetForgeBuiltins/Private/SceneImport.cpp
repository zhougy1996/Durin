#include "AssetForge/Builtins/AssetImport.h"
#include "StaticMesh/StaticMeshImportSettings.h"

#include "DObject/Package.h"
#include "AssetForge/Builtins/ImportedScene.h"
#include "Asset/Asset.h"
#include "Image/ImageDecoder.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialTypes.h"
#include "Misc/StringHelper.h"
#include "SceneImportInternal.h"
#include "Templates/GuardValue.h"
#include "Texture2DPreparation.h"
#include "EncodedSourceSnapshot.h"
#include "StaticMeshImportAdapter.h"
#include "Texture/Texture2D.h"
#include "Texture/Texture2DBuild.h"

namespace Durin::AssetForge::Builtins
{
	using namespace Durin;
	namespace
	{

		auto TextureAddress(EImportedSamplerWrap Wrap) -> ETextureAddress
		{
			switch (Wrap)
			{
			case EImportedSamplerWrap::MirroredRepeat: return ETextureAddress::Mirror;
			case EImportedSamplerWrap::ClampToEdge: return ETextureAddress::Clamp;
			default: return ETextureAddress::Wrap;
			}
		}

		auto AddDiagnostic(
			std::vector<FImportDiagnostic>& Diagnostics,
			EImportDiagnosticCategory Category,
			std::string_view Phase,
			std::string_view Message,
			std::string_view SourceIdentity = {}) -> void
		{
			Diagnostics.push_back({
				.Severity = EImportDiagnosticSeverity::Error,
				.Category = Category,
				.Phase = std::string(Phase),
				.SourceIdentity = std::string(SourceIdentity),
				.Message = std::string(Message)});
		}

		auto SanitizeAssetName(
			std::string_view Value,
			std::string_view Fallback) -> std::string
		{
			std::string Result;
			bool bLastWasSeparator = false;
			for (const char Character : Value)
			{
				const bool bValid = std::isalnum(static_cast<unsigned char>(Character)) != 0;
				if (bValid)
				{
					Result.push_back(Character);
					bLastWasSeparator = false;
				}
				else if (!Result.empty() && !bLastWasSeparator)
				{
					Result.push_back('_');
					bLastWasSeparator = true;
				}
			}
			while (!Result.empty() && Result.back() == '_') Result.pop_back();
			return Result.empty() ? std::string(Fallback) : Result;
		}

		auto MakeUniqueName(
			std::string_view Requested,
			std::string_view Fallback,
			std::unordered_set<std::string>& UsedNames) -> std::string
		{
			const std::string Base = SanitizeAssetName(Requested, Fallback);
			std::string Candidate = Base;
			for (uint32 Suffix = 2; !UsedNames.insert(StringUtils::FoldAscii(Candidate)).second; ++Suffix)
				Candidate = std::format("{}_{}", Base, Suffix);
			return Candidate;
		}

		auto MakeSceneOutputPath(
			const FPackagePath& DestinationDirectory,
			std::string_view DirectoryName,
			std::string_view Leaf,
			FPackagePath& OutPath,
			std::string& OutError) -> bool
		{
			std::filesystem::path OutputPath(DestinationDirectory.ToString());
			if (!DirectoryName.empty()) OutputPath /= DirectoryName;
			OutputPath /= Leaf;
			const auto Validation = FPackagePath::TryCreateWithDiagnostic(OutputPath.generic_string(), OutPath);
			if (!Validation) OutError = ToString(Validation.error());
			return Validation.has_value();
		}

		auto StableSuffix(std::string_view Value) -> std::string
		{
			return FXxHash128::HashBuffer(std::as_bytes(std::span(Value))).ToString();
		}
	}

	auto MakeSceneSurfaceRoles(const FAssetImportPlan& Plan, const FSceneOutputData& Output)
		-> std::array<FImportedSurfaceRole, 8>
	{
		const auto Source = std::ranges::find(Plan.Document->Materials, Output.SourceIndex, &FImportedMaterial::SourceMaterialIndex);
		require(Source != Plan.Document->Materials.end());
		std::array<FImportedSurfaceRole, 8> Roles;
		const FMaterialAttributeValues Defaults;
		for (uint32 I = 0; I < 8; ++I)
			Roles[I].Value = GetMaterialSurfaceOutputDefault(Defaults, MaterialParameters::PBRMaterialProperties.at(I));
		Roles[0].Value = {Source->BaseColorFactor.r, Source->BaseColorFactor.g, Source->BaseColorFactor.b};
		Roles[2].Value = {Source->MetallicFactor};
		Roles[3].Value = {Source->RoughnessFactor};
		Roles[5].Value = {Source->EmissiveFactor.r, Source->EmissiveFactor.g, Source->EmissiveFactor.b};
		if (Source->AlphaMode != EImportedAlphaMode::Opaque)
			Roles[Source->AlphaMode == EImportedAlphaMode::Mask ? 7 : 6].Value = {Source->BaseColorFactor.a};
		for (const auto& Link : Output.TextureBindings)
		{
			const auto Texture = std::ranges::find(Plan.Outputs, Link.TextureIdentity, &FSceneOutputData::StableIdentity);
			require(Texture != Plan.Outputs.end());
			const auto& Binding = Link.Binding;
			constexpr std::array<uint8, 8> Channels{1, 1, 4, 3, 2, 1, 2, 2};
			Roles[Link.MaterialRole].Sample = FImportedSurfaceSample{
				.ResourceIdentity = Link.TextureIdentity, .Usage = Texture->TextureUsage,
				.UVChannel = {static_cast<float>(Binding.UVChannel)},
				.UVScale = {Binding.Scale.x, Binding.Scale.y},
				.UVOffset = {Binding.Offset.x, Binding.Offset.y},
				.UVRotation = {Binding.RotationRadians},
				.OutputIndex = Channels[Link.MaterialRole]};
			// Emissive and normal strength are already baked into derived source images.
			if (Link.MaterialRole == 5) Roles[5].Value = {1, 1, 1};
		}
		return Roles;
	}

	auto FPreparedSceneImport::Prepare(const FPackagePath& DestinationDirectory, FAssetImportPlan& OutPlan,
		FAssetImportReport& Result, const std::atomic<bool>& bCanceled) -> bool
	{
		const TGuardValue CancellationScope(Private::GSceneImportCancellation, &bCanceled);
		auto& OutError = Result.Message;
		auto& OutOutputs = Result.Outputs;
		auto& OutDiagnostics = Result.Diagnostics;
		const auto& Options = ImportOptions;
		OutError = "Scene translation failed.";
		auto CheckCanceled = [&]() -> bool {
			if (!Private::IsSceneImportCancellationRequested())
				return false;
			AddDiagnostic(OutDiagnostics, EImportDiagnosticCategory::Canceled,
				"scene-parse", "Scene import preparation was canceled.", "root");
			return true;
		};
		if (CheckCanceled()) return false;
		std::string Error;
		const auto SettingsValidation = Settings.Validate();
		if (!DestinationDirectory.IsValid() || !SettingsValidation)
		{
			AddDiagnostic(OutDiagnostics, EImportDiagnosticCategory::InvalidPlan,
				"scene-plan", !DestinationDirectory.IsValid()
					? "Scene import plan settings are invalid." : FormatStaticMeshImportSettingsError(SettingsValidation.error()));
			return false;
		}
		OutPlan = {};
		OutOutputs.clear();
		bool bDecoded = true;
		if (!Document)
		{
			const auto RootFilename = std::filesystem::absolute(SourceFile).lexically_normal().generic_string();
			auto Decoded = std::make_shared<FImportedDocument>();
			bDecoded = ImportDocumentFromFile(RootFilename, *Decoded, MakeMeshImportOptions(Settings, RootFilename));
			Document = std::move(Decoded);
		}
		if (CheckCanceled()) return false;
		for (const FSceneImportDiagnostic& Diagnostic : Document->Diagnostics)
		{
			EImportDiagnosticCategory Category = EImportDiagnosticCategory::TranslationFailure;
			if (Diagnostic.Category == ESceneImportDiagnosticCategory::MissingDependency)
				Category = Diagnostic.Subject == "root"
					? EImportDiagnosticCategory::InvalidSource : EImportDiagnosticCategory::MissingDependency;
			else if (Diagnostic.Category == ESceneImportDiagnosticCategory::UnsafeDependencyPath)
				Category = EImportDiagnosticCategory::UnsafeDependency;
			else if (Diagnostic.Category == ESceneImportDiagnosticCategory::ResourceLimitExceeded)
				Category = EImportDiagnosticCategory::ResourceLimitExceeded;
			if (Diagnostic.Severity == EImportDiagnosticSeverity::Error) OutError = Diagnostic.Message;
			OutDiagnostics.push_back({
				.Severity = Diagnostic.Severity,
				.Category = Category,
				.Phase = "scene-parse",
				.SourceIdentity = Diagnostic.SourceIdentity.empty()
					? "root" : Diagnostic.SourceIdentity,
				.OutputIdentity = Diagnostic.Subject.empty()
					? "scene" : Diagnostic.Subject,
				.Message = Diagnostic.Message});
		}
		if (!bDecoded) return false;
		OutPlan.Document = Document;
		const std::string SceneName = SanitizeAssetName(
			std::filesystem::path(OutPlan.RootSource().SourcePath).stem().generic_string(), "Scene");
		if (Options.MeshMode != EAssetImportMeshMode::Split && Options.MeshMode != EAssetImportMeshMode::Combined)
		{
			OutError = "Unknown mesh output mode.";
			return false;
		}
		auto& SelectedMeshes = OutPlan.SelectedMeshes;
		SelectedMeshes = Options.SelectedMeshes;
		std::vector<uint32> Scenes = Options.SelectedScenes;
		if (Scenes.empty() && !Document->Scenes.empty()) Scenes.push_back(Document->DefaultSceneIndex);
		std::unordered_set<uint32> SeenMeshes;
		for (const auto Index : SelectedMeshes)
			if (Index >= Document->Meshes.size() || !SeenMeshes.insert(Index).second)
			{
				OutError = "Selected mesh indices are invalid or duplicated.";
				return false;
			}
		std::unordered_set<uint32> SeenScenes;
		for (const auto Index : Scenes)
			if (Index >= Document->Scenes.size() || !SeenScenes.insert(Index).second)
			{
				OutError = "Selected scene indices are invalid or duplicated.";
				return false;
			}
		if (SelectedMeshes.empty() && Options.bIncludeUnusedResources)
			for (uint32 Index = 0; Index < Document->Meshes.size(); ++Index) SelectedMeshes.push_back(Index);
		if (SelectedMeshes.empty())
		{
			std::vector<uint32> Pending;
			for (const auto Index : Scenes)
			{
				if (Index >= Document->Scenes.size()) { OutError = "Selected scene index is invalid."; return false; }
				const auto& Roots = Document->Scenes[Index].RootNodeIndices;
				Pending.insert(Pending.end(), Roots.begin(), Roots.end());
			}
			std::vector<std::vector<uint32>> Children(Document->Nodes.size());
			for (uint32 Index = 0; Index < Document->Nodes.size(); ++Index)
				if (const auto Parent = Document->Nodes[Index].ParentNodeIndex; Parent >= 0) Children[Parent].push_back(Index);
			std::unordered_set<uint32> SeenNodes;
			while (!Pending.empty())
			{
				const auto Index = Pending.back(); Pending.pop_back();
				if (!SeenNodes.insert(Index).second) continue;
				for (const auto Mesh : Document->Nodes[Index].MeshIndices)
					if (SeenMeshes.insert(Mesh).second) SelectedMeshes.push_back(Mesh);
				Pending.insert(Pending.end(), Children[Index].begin(), Children[Index].end());
			}
		}
		if (SelectedMeshes.empty()) { OutError = "The selection has no mesh resources."; return false; }
		std::ranges::sort(SelectedMeshes);
		std::vector<std::string> Warnings;
		if (!Options.bCreateTextures)
			for (const auto& Material : Document->Materials)
				if (!Material.TextureBindings.empty()) Warnings.push_back("Texture outputs disabled; material factors use untextured fallbacks: " + Material.SourceName);
		std::unordered_map<std::string, uint32> MeshNameCounts;
		for (const auto& Mesh : Document->Meshes) ++MeshNameCounts[Mesh.SourceName];
		std::unordered_set<std::string> MeshNames;
		const bool bCombined = Options.MeshMode == EAssetImportMeshMode::Combined;
		if (bCombined && !CombinedGeometry)
		{
			auto Geometry = std::make_shared<FImportedGeometry>();
			if (!ExpandImportedDocument(*Document, *Geometry, Error, Scenes, SelectedMeshes))
			{
				OutError = Error;
				return false;
			}
			if (Geometry->Meshes.empty()) { OutError = "Selected scenes contain no selected mesh instances."; return false; }
			CombinedGeometry = std::move(Geometry);
		}
		const auto MeshPrimitives = [&](uint32 Index) -> const auto& {
			return bCombined ? CombinedGeometry->Meshes : Document->Meshes[Index].Primitives;
		};
		std::unordered_set<uint32> UsedMaterialIndices;
		std::vector<uint32> MaterialIndices;
		if (bCombined && Options.bIncludeUnusedResources)
			Warnings.push_back("Combined geometry expands source scene instances; uninstanced mesh resources require split outputs.");
		for (size_t Index = 0; Index < (bCombined ? size_t(1) : SelectedMeshes.size()); ++Index)
		{
			const auto MeshIndex = SelectedMeshes[Index];
			const auto& Resource = Document->Meshes[MeshIndex];
			std::unordered_set<uint32> Used;
			for (const auto& Primitive : MeshPrimitives(MeshIndex)) Used.insert(Primitive.SourceMaterialIndex);
			for (const auto& Material : Document->Materials)
				if (Used.erase(Material.SourceMaterialIndex) && UsedMaterialIndices.insert(Material.SourceMaterialIndex).second)
					MaterialIndices.push_back(Material.SourceMaterialIndex);
			if (!Used.empty()) { OutError = "Mesh resource references a missing source material."; return false; }
			if (!Options.bCreateMeshes) continue;
			const auto Identity = bCombined ? std::string("scene:mesh:combined")
				: "asset:mesh:" + StableSuffix(!Resource.SourceName.empty() && MeshNameCounts[Resource.SourceName] == 1
					? "name:" + Resource.SourceName : std::format("index:{}", MeshIndex));
			FPackagePath MeshPath;
			if (!MakeSceneOutputPath(DestinationDirectory, "Meshes", bCombined ? SceneName
				: MakeUniqueName(Resource.SourceName, std::format("Mesh_{}", MeshIndex), MeshNames), MeshPath, Error)) return false;
			OutOutputs.push_back({.StableIdentity = Identity, .Role = "StaticMesh", .AssetPath = MeshPath,
				.AssetClassName = "Durin::DStaticMesh"});
			OutPlan.Outputs.push_back({.StableIdentity = Identity, .Kind = ESceneOutputKind::StaticMesh,
				.SourceIndex = MeshIndex, .bCombinedMesh = bCombined});
		}

		if (Options.bIncludeUnusedResources)
			for (const auto& Material : Document->Materials)
				if (UsedMaterialIndices.insert(Material.SourceMaterialIndex).second) MaterialIndices.push_back(Material.SourceMaterialIndex);
		if (!Options.bCreateMaterials)
			Warnings.push_back("Material outputs disabled; mesh material slots use the unassigned default fallback.");

		std::unordered_map<std::string, uint32> MaterialNameCounts;
		for (const FImportedMaterial& Material : Document->Materials)
			++MaterialNameCounts[StringUtils::FoldAscii(Material.SourceName)];
		std::unordered_set<std::string> MaterialNames;
		std::unordered_set<std::string> TextureNames;
		std::unordered_map<std::string, std::string> TextureByKey;
		for (const uint32 MaterialIndex : Options.bCreateMaterials ? MaterialIndices : std::vector<uint32>{})
		{
			if (CheckCanceled()) return false;
			const auto Material = std::ranges::find(
				Document->Materials, MaterialIndex,
				&FImportedMaterial::SourceMaterialIndex);
			if (Material == Document->Materials.end()) return false;
			const std::string MaterialKey = !Material->SourceName.empty()
				&& MaterialNameCounts[StringUtils::FoldAscii(Material->SourceName)] == 1
				? std::string("name:") + StringUtils::FoldAscii(Material->SourceName)
				: std::format("index:{}", MaterialIndex);
			const std::string MaterialIdentity =
				std::string("scene:material:") + StableSuffix(MaterialKey);
			FPackagePath MaterialPath;
			if (!MakeSceneOutputPath(DestinationDirectory, "Materials",
				MakeUniqueName(Material->SourceName, "Material", MaterialNames),
				MaterialPath, Error)) return false;
			FSceneOutputData MaterialOutput{
				.StableIdentity = MaterialIdentity,
				.Kind = ESceneOutputKind::MaterialInstance,
				.SourceIndex = MaterialIndex};
			auto AddTexture = [&](const FImportedTextureBinding& Binding,
				uint32 MaterialRole, std::string_view Role, ETextureUsage Usage,
				ESceneTextureDerivation Derivation = ESceneTextureDerivation::None,
				float DerivationScale = 1.0f,
				const FVector3f& DerivationColorScale = FVector3f(1.0f)) -> bool {
				if (Binding.ImageIndex >= Document->Images.size()) return false;
				const FImportedImage& Image = Document->Images[Binding.ImageIndex];
				if (Image.Encoding == EImportedImageEncoding::DDS && Derivation != ESceneTextureDerivation::None)
				{
					OutError = "Derived scene textures are unsupported for DDS image " + Image.SuggestedName;
					return false;
				}
				const auto& Sampler = Binding.Sampler;
				using F = EImportedSamplerFilter;
				const bool Point = Sampler.MinFilter == F::Nearest || Sampler.MinFilter == F::NearestMipmapNearest
					|| Sampler.MinFilter == F::NearestMipmapLinear;
				if (Sampler.MagFilter != (Point ? F::Nearest : F::Linear))
				{
					OutError = "Independent minification and magnification filters are unsupported for image " + Image.SuggestedName;
					return false;
				}
				ETextureFilter Filter = ETextureFilter::Trilinear;
				switch (Sampler.MinFilter)
				{
				case F::Nearest: Filter = ETextureFilter::NearestNoMip; break;
				case F::Linear: Filter = ETextureFilter::LinearNoMip; break;
				case F::NearestMipmapNearest: Filter = ETextureFilter::Nearest; break;
				case F::LinearMipmapNearest: Filter = ETextureFilter::Bilinear; break;
				case F::NearestMipmapLinear: Filter = ETextureFilter::NearestMipmapLinear; break;
				case F::LinearMipmapLinear: break;
				}
				const auto X = TextureAddress(Sampler.WrapU);
				const auto Y = TextureAddress(Sampler.WrapV);
				std::string TextureKey = std::format("{}:{}:{}:{}:{}:{}:{}",
					Image.StableIdentity, static_cast<uint32>(Usage), static_cast<uint32>(Derivation),
					std::bit_cast<uint32>(DerivationScale),
					std::bit_cast<uint32>(DerivationColorScale.x),
					std::bit_cast<uint32>(DerivationColorScale.y),
					std::bit_cast<uint32>(DerivationColorScale.z));
				// Keep the existing identity for default imports.
				if (Filter != ETextureFilter::Trilinear || X != ETextureAddress::Wrap || Y != ETextureAddress::Wrap)
					TextureKey += std::format(":{}:{}:{}", static_cast<uint8>(Filter), static_cast<uint8>(X), static_cast<uint8>(Y));
				auto Texture = TextureByKey.find(TextureKey);
				if (Texture == TextureByKey.end())
				{
					const std::string TextureIdentity =
						std::string("scene:texture:") + StableSuffix(TextureKey);
					FPackagePath TexturePath;
					if (!MakeSceneOutputPath(DestinationDirectory, "Textures",
						MakeUniqueName(Image.SuggestedName + "_" + std::string(Role),
							"Image_" + std::string(Role), TextureNames), TexturePath, Error)) return false;
					OutOutputs.push_back({
						.StableIdentity = TextureIdentity,
						.Role = "Texture2D." + std::string(Role),
						.AssetPath = TexturePath,
						.AssetClassName = "Durin::DTexture2D"});
					OutPlan.Outputs.push_back({
						.StableIdentity = TextureIdentity,
						.Kind = ESceneOutputKind::Texture2D,
						.SourceIndex = Binding.ImageIndex,
						.TextureUsage = Usage,
						.Filter = Filter, .AddressX = X, .AddressY = Y,
						.TextureDerivation = Derivation,
						.TextureDerivationScale = DerivationScale,
						.TextureDerivationColorScale = DerivationColorScale});
					Texture = TextureByKey.emplace(TextureKey, TextureIdentity).first;
				}
				MaterialOutput.TextureBindings.push_back({
					.MaterialRole = MaterialRole,
					.TextureIdentity = Texture->second,
					.Binding = Binding});
				return true;
			};
			if (Options.bCreateTextures)
			{
				for (const auto& Binding : Material->TextureBindings)
				{
					switch (Binding.Semantic)
					{
					case EImportedTextureSemantic::BaseColor:
						if (!AddTexture(Binding, 0, "BaseColor", ETextureUsage::Color)) return false;
						if (Material->AlphaMode == EImportedAlphaMode::Mask
							|| Material->AlphaMode == EImportedAlphaMode::Blend)
							if (!AddTexture(Binding,
								Material->AlphaMode == EImportedAlphaMode::Mask ? 7u : 6u,
								Material->AlphaMode == EImportedAlphaMode::Mask
									? "OpacityMask" : "Opacity",
								ETextureUsage::DataMask, ESceneTextureDerivation::Alpha)) return false;
						break;
					case EImportedTextureSemantic::MetallicRoughness:
						if (!AddTexture(Binding, 2, "MetallicRoughness", ETextureUsage::DataMask)
							|| !AddTexture(Binding, 3, "MetallicRoughness", ETextureUsage::DataMask)) return false;
						break;
					case EImportedTextureSemantic::Normal:
						if (!AddTexture(Binding, 1, "Normal", ETextureUsage::Normal,
							Binding.Strength == 1.0f ? ESceneTextureDerivation::None
								: ESceneTextureDerivation::ScaledNormal,
							Binding.Strength)) return false;
						break;
					case EImportedTextureSemantic::Occlusion:
						if (!AddTexture(Binding, 4, "AmbientOcclusion", ETextureUsage::DataMask,
							Binding.Strength == 1.0f ? ESceneTextureDerivation::None : ESceneTextureDerivation::ScaledOcclusion,
							Binding.Strength)) return false;
						break;
					case EImportedTextureSemantic::Emissive:
						if (!AddTexture(Binding, 5, "Emissive", ETextureUsage::Color,
							ESceneTextureDerivation::ScaledColor, 1.0f,
							Material->EmissiveFactor)) return false;
						break;
					}
				}
			}
			OutOutputs.push_back({
				.StableIdentity = MaterialIdentity,
				.Role = "MaterialInstance",
				.AssetPath = MaterialPath,
				.AssetClassName = "Durin::DMaterialInstanceConstant"});
			OutPlan.Outputs.push_back(std::move(MaterialOutput));
		}

		if (Options.bIncludeUnusedResources && Options.bCreateTextures)
			for (uint32 Index = 0; Index < Document->Images.size(); ++Index)
			{
				if (std::ranges::any_of(OutPlan.Outputs, [&](const auto& Output) {
					return Output.Kind == ESceneOutputKind::Texture2D && Output.SourceIndex == Index; })) continue;
				const auto& Image = Document->Images[Index];
				const auto Key = std::format("{}:{}:{}:{}:{}:{}:{}", Image.StableIdentity,
					static_cast<uint32>(ETextureUsage::Color), static_cast<uint32>(ESceneTextureDerivation::None),
					std::bit_cast<uint32>(1.0f), std::bit_cast<uint32>(1.0f), std::bit_cast<uint32>(1.0f), std::bit_cast<uint32>(1.0f));
				const auto Identity = "scene:texture:" + StableSuffix(Key);
				FPackagePath Path;
				if (!MakeSceneOutputPath(DestinationDirectory, "Textures", MakeUniqueName(Image.SuggestedName,
					std::format("Image_{}", Index), TextureNames), Path, Error)) return false;
				OutOutputs.push_back({.StableIdentity = Identity, .Role = "Texture2D.Color", .AssetPath = Path, .AssetClassName = "Durin::DTexture2D"});
				OutPlan.Outputs.push_back({.StableIdentity = Identity, .Kind = ESceneOutputKind::Texture2D,
					.SourceIndex = Index, .TextureUsage = ETextureUsage::Color});
			}

		for (auto& Output : OutPlan.Outputs)
		{
			if (IsSceneMaterial(Output.Kind))
				for (const auto& Binding : Output.TextureBindings) Output.Dependencies.push_back(Binding.TextureIdentity);
			if (Output.Kind == ESceneOutputKind::StaticMesh)
			{
				const auto& Primitives = MeshPrimitives(Output.SourceIndex);
				for (const auto& Material : OutPlan.Outputs)
					if (IsSceneMaterial(Material.Kind) && std::ranges::contains(Primitives, Material.SourceIndex,
						&FImportedMeshData::SourceMaterialIndex)) Output.Dependencies.push_back(Material.StableIdentity);
			}
			std::ranges::sort(Output.Dependencies);
			Output.Dependencies.erase(std::unique(Output.Dependencies.begin(), Output.Dependencies.end()), Output.Dependencies.end());
		}
		for (const auto& Warning : Warnings)
			OutDiagnostics.push_back({.Severity = EImportDiagnosticSeverity::Warning,
				.Category = EImportDiagnosticCategory::TranslationFailure, .Phase = "asset-plan",
				.SourceIdentity = "root", .Message = Warning});

		if (CheckCanceled()) return false;
		OutError.clear();
		return true;
	}

	namespace
	{
		auto EmbeddedImageExtension(EImportedImageEncoding Encoding)
			-> std::string_view
		{
			switch (Encoding)
			{
			case EImportedImageEncoding::Png: return ".png";
			case EImportedImageEncoding::Jpeg: return ".jpg";
			case EImportedImageEncoding::Bmp: return ".bmp";
			case EImportedImageEncoding::Tga: return ".tga";
			case EImportedImageEncoding::DDS: return ".dds";
			}
			return ".image";
		}

		auto BuildDerivedTextureBytes(
			FByteView EncodedBytes,
			ESceneTextureDerivation Derivation,
			float Scale,
			const FVector3f& ColorScale,
			FByteBuffer& OutBytes,
			std::string& OutError) -> bool
		{
			auto DecodeResult = Image::DecodeImageFromMemory(EncodedBytes);
			OutError = DecodeResult ? std::string{} : Image::ToString(DecodeResult.error());
			if (!DecodeResult) return false;
			auto Image = std::move(*DecodeResult);
			if (Image.Width > std::numeric_limits<uint16>::max()
				|| Image.Height > std::numeric_limits<uint16>::max())
			{
				OutError = "Derived Scene texture exceeds the TGA dimension limit.";
				return false;
			}
			FByteBuffer Pixels(Image.Pixels.size());
			for (size_t Offset = 0; Offset < Image.Pixels.size(); Offset += 4)
			{
				uint8 Red = std::to_integer<uint8>(Image.Pixels[Offset + 0]);
				uint8 Green = std::to_integer<uint8>(Image.Pixels[Offset + 1]);
				uint8 Blue = std::to_integer<uint8>(Image.Pixels[Offset + 2]);
				if (Derivation == ESceneTextureDerivation::Red
					|| Derivation == ESceneTextureDerivation::Green
					|| Derivation == ESceneTextureDerivation::Blue
					|| Derivation == ESceneTextureDerivation::Alpha)
				{
					const size_t Channel = Derivation == ESceneTextureDerivation::Red ? 0
						: Derivation == ESceneTextureDerivation::Green ? 1
						: Derivation == ESceneTextureDerivation::Blue ? 2 : 3;
					Red = Green = Blue = std::to_integer<uint8>(Image.Pixels[Offset + Channel]);
				}
				else if (Derivation == ESceneTextureDerivation::ScaledOcclusion)
				{
					Red = Green = Blue = static_cast<uint8>(std::lround(std::clamp(
						1.0f + Scale * (static_cast<float>(Red) / 255.0f - 1.0f), 0.0f, 1.0f) * 255.0f));
				}
				else if (Derivation == ESceneTextureDerivation::ScaledNormal)
				{
					float X = (static_cast<float>(Red) / 255.0f * 2.0f - 1.0f) * Scale;
					float Y = (static_cast<float>(Green) / 255.0f * 2.0f - 1.0f) * Scale;
					const float LengthSquared = X * X + Y * Y;
					if (LengthSquared > 1.0f)
					{
						const float InverseLength = 1.0f / std::sqrt(LengthSquared);
						X *= InverseLength;
						Y *= InverseLength;
					}
					Red = static_cast<uint8>(std::lround((X * 0.5f + 0.5f) * 255.0f));
					Green = static_cast<uint8>(std::lround((Y * 0.5f + 0.5f) * 255.0f));
					Blue = 255;
				}
				else if (Derivation == ESceneTextureDerivation::ScaledColor)
				{
					auto ScaleSrgb = [](uint8 Value, float Factor) -> uint8 {
						const float Srgb = static_cast<float>(Value) / 255.0f;
						const float Linear = Srgb <= 0.04045f ? Srgb / 12.92f
							: std::pow((Srgb + 0.055f) / 1.055f, 2.4f);
						const float Scaled = std::clamp(Linear * Factor, 0.0f, 1.0f);
						const float Encoded = Scaled <= 0.0031308f ? Scaled * 12.92f
							: 1.055f * std::pow(Scaled, 1.0f / 2.4f) - 0.055f;
						return static_cast<uint8>(std::lround(Encoded * 255.0f));
					};
					Red = ScaleSrgb(Red, ColorScale.x);
					Green = ScaleSrgb(Green, ColorScale.y);
					Blue = ScaleSrgb(Blue, ColorScale.z);
				}
				Pixels[Offset + 0] = static_cast<std::byte>(Blue);
				Pixels[Offset + 1] = static_cast<std::byte>(Green);
				Pixels[Offset + 2] = static_cast<std::byte>(Red);
				Pixels[Offset + 3] = std::byte{255};
			}
			OutBytes.assign(18, std::byte{0});
			OutBytes[2] = std::byte{2};
			OutBytes[12] = static_cast<std::byte>(Image.Width & 0xff);
			OutBytes[13] = static_cast<std::byte>((Image.Width >> 8) & 0xff);
			OutBytes[14] = static_cast<std::byte>(Image.Height & 0xff);
			OutBytes[15] = static_cast<std::byte>((Image.Height >> 8) & 0xff);
			OutBytes[16] = std::byte{32};
			OutBytes[17] = std::byte{0x28};
			OutBytes.insert(OutBytes.end(), Pixels.begin(), Pixels.end());
			OutError.clear();
			return true;
		}
	}

	auto BuildSceneImportTextureProduct(
		const FAssetImportPlan& Data,
		const FSceneOutputData& Descriptor,
		const std::atomic<bool>& bCanceled)
		-> std::expected<FSceneTextureBuildProduct, FImportDiagnostic>
	{
		auto Failed = [](std::string Message) {
			return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::CandidateFailure,
				.Message = std::move(Message)});
		};
		auto Canceled = [] {
			return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::Canceled,
				.Message = "Scene import was canceled during texture construction."});
		};
		if (Descriptor.Kind != ESceneOutputKind::Texture2D
			|| Descriptor.SourceIndex >= Data.Document->Images.size())
			return Failed("Scene texture product mapping is invalid.");
		const FImportedImage& Image = Data.Document->Images[Descriptor.SourceIndex];
		if (!IsSceneSurfaceImageEncodingSupported(Image.Encoding))
			return Failed("Unsupported scene image encoding.");
		const std::filesystem::path RootPath(Data.RootSource().SourcePath);
		FEncodedSourceSnapshot Captured;
		if (Image.ExternalDependencyIndex)
		{
			const auto& Source = Data.Document->Dependencies[*Image.ExternalDependencyIndex];
			const auto Relative = std::filesystem::path(Source.SourcePath).lexically_relative(RootPath.parent_path());
			std::filesystem::path Path;
			std::string Uri;
			if (!Private::ResolveDependencyPath(RootPath, Relative.generic_string(), Path, Uri))
				return Failed("Scene texture path escapes the source directory.");
			auto File = CaptureEncodedSource(Source.SourcePath, Path, MaxImportedImageEncodedBytes);
			if (!File) return Failed(FormatEncodedSourceError(File.error()));
			if (File->ContentHash != Source.ContentHash)
				return Failed("Scene texture changed after parsing: " + Source.SourcePath);
			Captured = std::move(*File);
		}
		else Captured.Bytes = std::shared_ptr<const FByteBuffer>(Data.Document, &Image.EmbeddedEncodedBytes);
		const bool Derived = Descriptor.TextureDerivation != ESceneTextureDerivation::None;
		if (Derived)
		{
			FByteBuffer Generated;
			std::string Error;
			if (!BuildDerivedTextureBytes(Captured.GetBytes(), Descriptor.TextureDerivation,
				Descriptor.TextureDerivationScale, Descriptor.TextureDerivationColorScale,
				Generated, Error)) return Failed(std::move(Error));
			Captured.Bytes = std::make_shared<const FByteBuffer>(std::move(Generated));
		}
		if (Derived || !Image.EmbeddedEncodedBytes.empty())
		{
			Captured.FileSize = Captured.GetBytes().size();
			Captured.ContentHash = FXxHash128::HashBuffer(Captured.GetBytes());
			const auto Directory = RootPath.stem().generic_string() + (Derived ? "_Derived" : "_Embedded");
			const auto Name = std::format("{}_{}{}", StableSuffix(Descriptor.StableIdentity),
				Captured.ContentHash.ToString(), Derived ? ".tga" : EmbeddedImageExtension(Image.Encoding));
			Captured.Filename = (RootPath.parent_path() / Directory / Name).generic_string();
		}
		if (bCanceled) return Canceled();
		auto Input = PrepareTexture2DSource(Captured, Image.Encoding == EImportedImageEncoding::DDS);
		if (bCanceled) return Canceled();
		if (!Input) return Failed(std::move(Input.error()));
		const auto Settings = Input->ResolveSettings({.Usage = Descriptor.TextureUsage});
		auto Request = MakeTexture2DBuildRequest(Input->Source, Settings);
		if (!Request) return Failed(FormatTexture2DInputError(Request.error()));
		auto BuildResult = BuildTexture2DDetached(*Request);
		if (bCanceled) return Canceled();
		if (!BuildResult)
			return Failed(FormatTextureBuildOperationError(BuildResult.error()));
		return FSceneTextureBuildProduct{std::move(*Input), Settings, std::move(*BuildResult)};
	}

}
