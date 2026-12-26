#include "AssetForge/Builtins/AssetImport.h"
#include "StaticMesh/StaticMeshImportSettings.h"

#include "DObject/Package.h"
#include "AssetForge/Builtins/ImportedScene.h"
#include "Asset/Asset.h"
#include "Image/ImageDecoder.h"
#include "HAL/PlatformProcess.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialTypes.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/StringHelper.h"
#include "SceneImportInternal.h"
#include "AssetForge/Builtins/Texture2DImport.h"
#include "StaticMeshImportAdapter.h"
#include "StaticMesh/StaticMeshBuild.h"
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

		class FSceneDiagnosticScope
		{
		public:
			FSceneDiagnosticScope(
				bool& InSucceeded,
				std::string& InMessage,
				std::vector<FImportDiagnostic>& InDiagnostics,
				std::string_view InPhase)
				: bSucceeded(InSucceeded), Message(InMessage), Diagnostics(InDiagnostics),
				  Phase(InPhase) {}
			~FSceneDiagnosticScope()
			{
				if (!bSucceeded && Diagnostics.empty() && !Message.empty())
					AddDiagnostic(Diagnostics, EImportDiagnosticCategory::TranslationFailure,
						Phase, Message, "root");
				FinalizeImportDiagnostics(Diagnostics, Phase, "root", "request");
			}
		private:
			bool& bSucceeded;
			std::string& Message;
			std::vector<FImportDiagnostic>& Diagnostics;
			std::string Phase;
		};

		auto ImportAxisVector(EStaticMeshImportAxis Axis) -> FVector3f
		{
			switch (Axis)
			{
			case EStaticMeshImportAxis::PositiveX: return {1.0f, 0.0f, 0.0f};
			case EStaticMeshImportAxis::NegativeX: return {-1.0f, 0.0f, 0.0f};
			case EStaticMeshImportAxis::PositiveY: return {0.0f, 1.0f, 0.0f};
			case EStaticMeshImportAxis::NegativeY: return {0.0f, -1.0f, 0.0f};
			case EStaticMeshImportAxis::PositiveZ: return {0.0f, 0.0f, 1.0f};
			case EStaticMeshImportAxis::NegativeZ: return {0.0f, 0.0f, -1.0f};
			}
			return {};
		}

		auto MakeMeshImportOptions(
			const FStaticMeshImportSettings& Settings,
			std::string RootSourcePath) -> FMeshImportOptions
		{
			const FVector3f Forward = ImportAxisVector(Settings.ForwardAxis);
			const FVector3f Right = ImportAxisVector(Settings.RightAxis);
			const FVector3f Up = ImportAxisVector(Settings.UpAxis);
			FMeshImportOptions Options;
			for (uint32 Component = 0; Component < 3; ++Component)
			{
				Options.SourceToEngine[Component][0] = Forward[Component];
				Options.SourceToEngine[Component][1] = Right[Component];
				Options.SourceToEngine[Component][2] = Up[Component];
			}
			Options.RootSourcePath = std::move(RootSourcePath);
			return Options;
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

		template<typename FVisitor>
		auto VisitGltfUris(
			FByteView Bytes,
			FVisitor&& Visitor) -> bool
		{
			const std::string Text(reinterpret_cast<const char*>(Bytes.data()), Bytes.size());
			size_t Cursor = 0;
			uint32 Index = 0;
			while ((Cursor = Text.find("\"uri\"", Cursor)) != std::string::npos)
			{
				const size_t Colon = Text.find(':', Cursor + 5);
				const size_t Quote = Colon == std::string::npos
					? std::string::npos : Text.find('"', Colon + 1);
				const size_t End = Quote == std::string::npos
					? std::string::npos : Text.find('"', Quote + 1);
				if (End == std::string::npos) return false;
				std::string Uri = Text.substr(Quote + 1, End - Quote - 1);
				Cursor = End + 1;
				if (Uri.starts_with("data:")) continue;
				if (Uri.find("\\u") != std::string::npos
					|| Uri.find(':') != std::string::npos) return false;
				for (size_t Slash = 0; (Slash = Uri.find("\\/", Slash)) != std::string::npos;)
					Uri.replace(Slash, 2, "/");
				if (!Visitor(Uri, Index++)) return false;
			}
			return true;
		}

		auto DiscoverGltfUris(
			FByteView Bytes,
			FDependencyRequestSink& Sink) -> bool
		{
			return VisitGltfUris(Bytes,
				[&](std::string_view Uri, uint32 Index) {
					return Sink.AddRelative("root",
						std::format("scene-dependency:{}", Index), Uri);
				});
		}

		class FTemporarySceneFiles
		{
		public:
			~FTemporarySceneFiles()
			{
				if (Root.empty()) return;
				std::error_code Error;
				std::filesystem::remove_all(Root, Error);
			}

			auto Stage(const FSourceSnapshot& Snapshot, std::string& OutError) -> bool
			{
				const FSourceSnapshotEntry* RootSource = Snapshot.FindSource("root");
				if (!RootSource || RootSource->Filename.empty())
				{
					OutError = "Scene snapshot has no logical root source.";
					return false;
				}
				static std::atomic<uint64> Serial = 0;
				Root = std::filesystem::temp_directory_path()
					/ std::format("DurinSceneImport_{}_{}_{}",
						RootSource->ContentHash.ToString(),
						FPlatformProcess::CurrentProcessId(), ++Serial);
				const std::filesystem::path SourceRoot(RootSource->Filename);
				const std::filesystem::path SourceParent = SourceRoot.parent_path();
				for (const FSourceSnapshotEntry& Source : Snapshot.GetSources())
				{
					if (Source.Filename.empty()) continue;
					const std::filesystem::path SourcePath(Source.Filename);
					std::filesystem::path Relative = SourcePath.lexically_relative(SourceParent);
					if (Relative.empty() || Relative.is_absolute()
						|| std::ranges::contains(Relative, std::filesystem::path("..")))
					{
						OutError = std::format(
							"Scene source {} escapes its logical root.", Source.Filename);
						return false;
					}
					const std::filesystem::path Target = Root / Relative;
					auto Saved = FFileHelper::SaveArrayToFile(std::as_bytes(Source.GetBytes()), Target);
					if (!Saved)
					{
						OutError = std::format("Failed to stage captured Scene source {}: {}",
							Source.StableIdentity, Saved.error().GetMessage());
						return false;
					}
					if (Source.StableIdentity == "root") PhysicalRoot = Target;
				}
				return !PhysicalRoot.empty();
			}

			auto GetRoot() const -> const std::filesystem::path& { return PhysicalRoot; }

		private:
			std::filesystem::path Root;
			std::filesystem::path PhysicalRoot;
		};

		auto DecodeSceneSnapshot(
			const FSourceSnapshot& Snapshot,
			const FStaticMeshImportSettings& Settings,
			FImportedSceneData& OutScene,
			std::string& OutError, FImportedDocument* OutDocument = nullptr) -> bool
		{
			FTemporarySceneFiles Files;
			if (!Files.Stage(Snapshot, OutError)) return false;
			const FSourceSnapshotEntry* Root = Snapshot.FindSource("root");
			FImportedDocument Document;
			if (!Root || !ImportDocumentFromFile(Files.GetRoot().generic_string(), Document,
				MakeMeshImportOptions(Settings, Root->Filename)))
			{
				OutScene.Diagnostics = std::move(Document.Diagnostics);
				OutError = "Captured Scene sources could not be decoded.";
				return false;
			}
			if (!OutDocument && !ExpandImportedDocument(Document, OutScene, OutError)) return false;
			OutScene.Materials = Document.Materials;
			OutScene.Images = Document.Images;
			OutScene.Dependencies = Document.Dependencies;
			OutScene.Diagnostics = Document.Diagnostics;
			if (OutDocument) *OutDocument = std::move(Document);
			return true;
		}
	}

	auto MakeSceneSurfaceRoles(const FAssetImportPlan& Plan, const FSceneOutputData& Output)
		-> std::array<FImportedSurfaceRole, 8>
	{
		const auto Source = std::ranges::find(Plan.Scene->Materials, Output.SourceIndex, &FImportedMaterial::SourceMaterialIndex);
		require(Source != Plan.Scene->Materials.end());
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

	auto BuildScenePlan(
		const FSourceSnapshot& Snapshot,
		const FPackagePath& DestinationDirectory,
		const FStaticMeshImportSettings& Settings,
		FAssetImportPlan& OutPlan,
		std::vector<FImportOutputSummary>& OutOutputs,
		std::vector<FImportDiagnostic>& OutDiagnostics,
		std::string& OutError, const FAssetImportOptions& Options, std::shared_ptr<const FImportedDocument> PreparedDocument) -> bool
	{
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
		OutPlan.MeshSettings = Settings;
		auto ProjectedScene = std::make_shared<FImportedSceneData>();
		OutPlan.Scene = ProjectedScene;
		if (PreparedDocument)
		{
			OutPlan.Document = std::move(PreparedDocument);
			ProjectedScene->Materials = OutPlan.Document->Materials;
			ProjectedScene->Images = OutPlan.Document->Images;
			ProjectedScene->Dependencies = OutPlan.Document->Dependencies;
			ProjectedScene->Diagnostics = OutPlan.Document->Diagnostics;
		}
		else
		{
			auto Document = std::make_shared<FImportedDocument>();
			if (!DecodeSceneSnapshot(Snapshot, Settings, *ProjectedScene, Error, Document.get()))
			{
				AddDiagnostic(OutDiagnostics, EImportDiagnosticCategory::TranslationFailure,
					"scene-parse", Error, "root");
				return false;
			}
			OutPlan.Document = std::move(Document);
		}
		if (CheckCanceled()) return false;
		const FSourceSnapshotEntry* RootSource = Snapshot.FindSource("root");
		if (!RootSource)
		{
			AddDiagnostic(OutDiagnostics, EImportDiagnosticCategory::InvalidSource,
				"scene-plan", "Scene snapshot has no root source.", "root");
			return false;
		}
		const std::string SceneName = SanitizeAssetName(
			std::filesystem::path(RootSource->Filename)
				.stem().generic_string(), "Scene");
		if (Options.MeshMode != EAssetImportMeshMode::Split && Options.MeshMode != EAssetImportMeshMode::Combined)
		{
			OutError = "Unknown mesh output mode.";
			return false;
		}
		std::vector<uint32> SelectedMeshes = Options.SelectedMeshes;
		std::vector<uint32> Scenes = Options.SelectedScenes;
		if (Scenes.empty() && !OutPlan.Document->Scenes.empty()) Scenes.push_back(OutPlan.Document->DefaultSceneIndex);
		std::unordered_set<uint32> SeenMeshes;
		for (const auto Index : SelectedMeshes)
			if (Index >= OutPlan.Document->Meshes.size() || !SeenMeshes.insert(Index).second)
			{
				OutError = "Selected mesh indices are invalid or duplicated.";
				return false;
			}
		std::unordered_set<uint32> SeenScenes;
		for (const auto Index : Scenes)
			if (Index >= OutPlan.Document->Scenes.size() || !SeenScenes.insert(Index).second)
			{
				OutError = "Selected scene indices are invalid or duplicated.";
				return false;
			}
		if (SelectedMeshes.empty() && Options.bIncludeUnusedResources)
			for (uint32 Index = 0; Index < OutPlan.Document->Meshes.size(); ++Index) SelectedMeshes.push_back(Index);
		if (SelectedMeshes.empty())
		{
			std::vector<uint32> Pending;
			for (const auto Index : Scenes)
			{
				if (Index >= OutPlan.Document->Scenes.size()) { OutError = "Selected scene index is invalid."; return false; }
				const auto& Roots = OutPlan.Document->Scenes[Index].RootNodeIndices;
				Pending.insert(Pending.end(), Roots.begin(), Roots.end());
			}
			std::vector<std::vector<uint32>> Children(OutPlan.Document->Nodes.size());
			for (uint32 Index = 0; Index < OutPlan.Document->Nodes.size(); ++Index)
				if (const auto Parent = OutPlan.Document->Nodes[Index].ParentNodeIndex; Parent >= 0) Children[Parent].push_back(Index);
			std::unordered_set<uint32> SeenNodes;
			while (!Pending.empty())
			{
				const auto Index = Pending.back(); Pending.pop_back();
				if (!SeenNodes.insert(Index).second) continue;
				for (const auto Mesh : OutPlan.Document->Nodes[Index].MeshIndices)
					if (SeenMeshes.insert(Mesh).second) SelectedMeshes.push_back(Mesh);
				Pending.insert(Pending.end(), Children[Index].begin(), Children[Index].end());
			}
		}
		if (SelectedMeshes.empty()) { OutError = "The selection has no mesh resources."; return false; }
		std::ranges::sort(SelectedMeshes);
		OutPlan.SelectedMeshes = SelectedMeshes;
		std::vector<std::string> Warnings;
		if (!Options.bCreateTextures)
			for (auto& Material : ProjectedScene->Materials)
			{
				if (!Material.TextureBindings.empty()) Warnings.push_back("Texture outputs disabled; material factors use untextured fallbacks: " + Material.SourceName);
				Material.TextureBindings.clear();
			}
		std::unordered_map<std::string, uint32> MeshNameCounts;
		for (const auto& Mesh : OutPlan.Document->Meshes) ++MeshNameCounts[Mesh.SourceName];
		std::unordered_set<std::string> MeshNames;
		const bool bCombined = Options.MeshMode == EAssetImportMeshMode::Combined;
		FImportedSceneData SelectedGeometry;
		if (bCombined && !ExpandImportedDocument(*OutPlan.Document, SelectedGeometry, Error, Scenes, SelectedMeshes))
		{
			OutError = Error;
			return false;
		}
		if (bCombined && SelectedGeometry.Meshes.empty()) { OutError = "Selected scenes contain no selected mesh instances."; return false; }
		if (bCombined && Options.bIncludeUnusedResources)
			Warnings.push_back("Combined geometry expands source scene instances; uninstanced mesh resources require split outputs.");
		for (size_t Index = 0; Index < (bCombined ? size_t(1) : SelectedMeshes.size()); ++Index)
		{
			const auto MeshIndex = SelectedMeshes[Index];
			const auto& Resource = OutPlan.Document->Meshes[MeshIndex];
			FImportedSceneData Geometry;
			if (bCombined) Geometry = SelectedGeometry;
			else if (!SelectImportedMeshResource(*OutPlan.Document, MeshIndex, Geometry, Error)) { OutError = Error; return false; }
			const auto Identity = bCombined ? std::string("scene:mesh:combined")
				: "asset:mesh:" + StableSuffix(!Resource.SourceName.empty() && MeshNameCounts[Resource.SourceName] == 1
					? "name:" + Resource.SourceName : std::format("index:{}", MeshIndex));
			FPackagePath MeshPath;
			if (!MakeSceneOutputPath(DestinationDirectory, "Meshes", bCombined ? SceneName
				: MakeUniqueName(Resource.SourceName, std::format("Mesh_{}", MeshIndex), MeshNames), MeshPath, Error)) return false;
			if (Options.bCreateMeshes)
			{
			OutOutputs.push_back({.StableIdentity = Identity, .Role = "StaticMesh", .AssetPath = MeshPath,
				.AssetClassName = "Durin::DStaticMesh"});
			OutPlan.Outputs.push_back({.StableIdentity = Identity, .Kind = ESceneOutputKind::StaticMesh,
				.SourceIndex = MeshIndex, .bCombinedMesh = bCombined});
			}
			ProjectedScene->Meshes.insert(ProjectedScene->Meshes.end(), Geometry.Meshes.begin(), Geometry.Meshes.end());
			for (const auto& Slot : Geometry.MaterialSlots)
				if (std::ranges::none_of(ProjectedScene->MaterialSlots, [&](const auto& Existing) {
					return Existing.SourceMaterialIndex == Slot.SourceMaterialIndex; })) ProjectedScene->MaterialSlots.push_back(Slot);
		}

		std::unordered_set<uint32> UsedMaterialIndices;
		std::vector<uint32> MaterialIndices;
		for (const FImportedMaterialSlot& Slot : ProjectedScene->MaterialSlots)
			if (UsedMaterialIndices.insert(Slot.SourceMaterialIndex).second)
				MaterialIndices.push_back(Slot.SourceMaterialIndex);
		if (Options.bIncludeUnusedResources)
			for (const auto& Material : ProjectedScene->Materials)
				if (UsedMaterialIndices.insert(Material.SourceMaterialIndex).second) MaterialIndices.push_back(Material.SourceMaterialIndex);
		if (!Options.bCreateMaterials)
			Warnings.push_back("Material outputs disabled; mesh material slots use the unassigned default fallback.");

		std::unordered_map<std::string, uint32> MaterialNameCounts;
		for (const FImportedMaterial& Material : ProjectedScene->Materials)
			++MaterialNameCounts[StringUtils::FoldAscii(Material.SourceName)];
		std::unordered_set<std::string> MaterialNames;
		std::unordered_set<std::string> TextureNames;
		std::unordered_map<std::string, std::string> TextureByKey;
		for (const uint32 MaterialIndex : Options.bCreateMaterials ? MaterialIndices : std::vector<uint32>{})
		{
			if (CheckCanceled()) return false;
			const auto Material = std::ranges::find(
				ProjectedScene->Materials, MaterialIndex,
				&FImportedMaterial::SourceMaterialIndex);
			if (Material == ProjectedScene->Materials.end()) return false;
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
				if (Binding.ImageIndex >= ProjectedScene->Images.size()) return false;
				const FImportedImage& Image = ProjectedScene->Images[Binding.ImageIndex];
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
			for (const FImportedTextureBinding& Binding : Material->TextureBindings)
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
			OutOutputs.push_back({
				.StableIdentity = MaterialIdentity,
				.Role = "MaterialInstance",
				.AssetPath = MaterialPath,
				.AssetClassName = "Durin::DMaterialInstanceConstant"});
			OutPlan.Outputs.push_back(std::move(MaterialOutput));
		}

		if (Options.bIncludeUnusedResources && Options.bCreateTextures)
			for (uint32 Index = 0; Index < ProjectedScene->Images.size(); ++Index)
			{
				if (std::ranges::any_of(OutPlan.Outputs, [&](const auto& Output) {
					return Output.Kind == ESceneOutputKind::Texture2D && Output.SourceIndex == Index; })) continue;
				const auto& Image = ProjectedScene->Images[Index];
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
				FImportedSceneData Geometry;
				if (Output.bCombinedMesh) Geometry = SelectedGeometry;
				else if (!SelectImportedMeshResource(*OutPlan.Document, Output.SourceIndex, Geometry, Error)) return false;
				for (const auto& Material : OutPlan.Outputs)
					if (IsSceneMaterial(Material.Kind) && std::ranges::any_of(Geometry.MaterialSlots, [&](const auto& Slot) {
						return Slot.SourceMaterialIndex == Material.SourceIndex; })) Output.Dependencies.push_back(Material.StableIdentity);
			}
			std::ranges::sort(Output.Dependencies);
			Output.Dependencies.erase(std::unique(Output.Dependencies.begin(), Output.Dependencies.end()), Output.Dependencies.end());
		}
		for (const auto& Warning : Warnings)
			OutDiagnostics.push_back({.Severity = EImportDiagnosticSeverity::Warning,
				.Category = EImportDiagnosticCategory::TranslationFailure, .Phase = "asset-plan",
				.SourceIdentity = "root", .Message = Warning});

		for (const FSceneImportDiagnostic& Diagnostic : ProjectedScene->Diagnostics)
		{
			if (Diagnostic.Severity != EImportDiagnosticSeverity::Warning) continue;
			EImportDiagnosticCategory Category = EImportDiagnosticCategory::TranslationFailure;
			if (Diagnostic.Category == ESceneImportDiagnosticCategory::MissingDependency)
				Category = EImportDiagnosticCategory::MissingDependency;
			else if (Diagnostic.Category == ESceneImportDiagnosticCategory::UnsafeDependencyPath)
				Category = EImportDiagnosticCategory::UnsafeDependency;
			else if (Diagnostic.Category == ESceneImportDiagnosticCategory::ResourceLimitExceeded)
				Category = EImportDiagnosticCategory::ResourceLimitExceeded;
			OutDiagnostics.push_back({
				.Severity = EImportDiagnosticSeverity::Warning,
				.Category = Category,
				.Phase = "scene-parse",
				.SourceIdentity = Diagnostic.SourceIdentity.empty()
					? "root" : Diagnostic.SourceIdentity,
				.OutputIdentity = Diagnostic.Subject.empty()
					? "scene" : Diagnostic.Subject,
				.Message = Diagnostic.Message});
		}
		if (CheckCanceled()) return false;
		OutError.clear();
		return true;
	}

	namespace
	{
		auto FindSnapshotImageBytes(
			const FSourceSnapshot& Snapshot,
			const FImportedSceneData& Scene,
			const FImportedImage& Image,
			FByteView& OutBytes,
			std::string& OutFilename) -> bool
		{
			if (!Image.EmbeddedEncodedBytes.empty())
			{
				OutBytes = Image.EmbeddedEncodedBytes;
				const FSourceSnapshotEntry* Root = Snapshot.FindSource("root");
				if (!Root) return false;
				OutFilename = Root->Filename;
				return true;
			}
			if (!Image.ExternalDependencyIndex
				|| *Image.ExternalDependencyIndex >= Scene.Dependencies.size()) return false;
			const std::string& Dependency =
				Scene.Dependencies[*Image.ExternalDependencyIndex].SourcePath;
			const auto Source = std::ranges::find_if(
				Snapshot.GetSources(), [&](const FSourceSnapshotEntry& Entry) {
					return Entry.Filename == Dependency;
				});
			if (Source == Snapshot.GetSources().end()) return false;
			OutBytes = Source->GetBytes();
			OutFilename = Source->Filename;
			return true;
		}

		auto EmbeddedImageExtension(EImportedImageEncoding Encoding)
			-> std::string_view
		{
			switch (Encoding)
			{
			case EImportedImageEncoding::Png: return ".png";
			case EImportedImageEncoding::Jpeg: return ".jpg";
			case EImportedImageEncoding::Bmp: return ".bmp";
			case EImportedImageEncoding::Tga: return ".tga";
			}
			return ".image";
		}

		auto MakeEmbeddedImageSourcePath(
			std::string_view RootSource,
			const FImportedImage& Image,
			std::string_view TextureIdentity,
			FByteView Bytes) -> std::string
		{
			const std::filesystem::path RootPath(RootSource);
			const std::string FileName = std::format(
				"{}_{}{}",
				StableSuffix(TextureIdentity),
				FXxHash128::HashBuffer(Bytes).ToString(),
				EmbeddedImageExtension(Image.Encoding));
			return (RootPath.parent_path()
				/ (RootPath.stem().generic_string() + "_Embedded")
				/ FileName).generic_string();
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

		auto MakeDerivedImageSourcePath(
			std::string_view RootSource,
			std::string_view TextureIdentity,
			FByteView Bytes) -> std::string
		{
			const std::filesystem::path RootPath(RootSource);
			return (RootPath.parent_path()
				/ (RootPath.stem().generic_string() + "_Derived")
				/ std::format("{}_{}.tga", StableSuffix(TextureIdentity),
					FXxHash128::HashBuffer(Bytes).ToString())).generic_string();
		}
	}

	auto DiscoverSceneImportDependencies(
		std::span<const FSourceSnapshotEntry> Sources,
		FDependencyRequestSink& Sink,
		std::vector<FImportDiagnostic>& OutDiagnostics) -> bool
	{
		const auto Root = std::ranges::find(
			Sources, std::string_view("root"), &FSourceSnapshotEntry::StableIdentity);
		if (Root == Sources.end()) return false;
		const std::string Extension = StringUtils::FoldAscii(
			std::filesystem::path(Root->Filename).extension().generic_string());
		if (Extension != ".gltf") return true;
		if (DiscoverGltfUris(Root->GetBytes(), Sink)) return true;
		AddDiagnostic(OutDiagnostics, EImportDiagnosticCategory::UnsafeDependency,
			"dependency-discovery", "glTF contains an unsupported or unsafe URI.", "root");
		return false;
	}

	auto DecodeSceneSnapshotForImport(
		const FSourceSnapshot& Snapshot,
		const FStaticMeshImportSettings& Settings,
		FImportedSceneData& OutScene,
		std::string& OutError) -> bool
	{
		return DecodeSceneSnapshot(Snapshot, Settings, OutScene, OutError);
	}

	auto BuildSceneImportTextureProduct(
		const FSourceSnapshot& Snapshot,
		const FAssetImportPlan& Data,
		const FSceneOutputData& Descriptor,
		const std::function<bool()>& IsCancellationRequested)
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
			|| Descriptor.SourceIndex >= Data.Scene->Images.size())
			return Failed("Scene texture product mapping is invalid.");
		const FImportedImage& Image = Data.Scene->Images[Descriptor.SourceIndex];
		FByteView Bytes;
		std::string SourceFilename;
		if (!IsSceneSurfaceImageEncodingSupported(Image.Encoding)
			|| !FindSnapshotImageBytes(Snapshot, *Data.Scene, Image, Bytes, SourceFilename))
			return Failed("Scene image snapshot mapping is invalid.");
		FSceneTextureBuildProduct Product;
		if (Descriptor.TextureDerivation != ESceneTextureDerivation::None)
		{
			std::string Error;
			if (!BuildDerivedTextureBytes(Bytes, Descriptor.TextureDerivation,
				Descriptor.TextureDerivationScale, Descriptor.TextureDerivationColorScale,
				Product.GeneratedSourceBytes, Error)) return Failed(std::move(Error));
			Bytes = Product.GeneratedSourceBytes;
			const FSourceSnapshotEntry* Root = Snapshot.FindSource("root");
			if (!Root) return Failed("Scene root source is unavailable.");
			Product.SourceFilename = MakeDerivedImageSourcePath(
				Root->Filename, Descriptor.StableIdentity, Bytes);
		}
		else if (!Image.EmbeddedEncodedBytes.empty())
		{
			Product.GeneratedSourceBytes.assign(Bytes.begin(), Bytes.end());
			const FSourceSnapshotEntry* Root = Snapshot.FindSource("root");
			if (!Root) return Failed("Scene root source is unavailable.");
			Product.SourceFilename = MakeEmbeddedImageSourcePath(
				Root->Filename, Image, Descriptor.StableIdentity, Bytes);
		}
		else Product.SourceFilename = std::move(SourceFilename);
		Product.SourceFileSize = Bytes.size();
		Product.EncodedSourceHash = FXxHash128::HashBuffer(Bytes);
		Product.Settings = {
			.Usage = Descriptor.TextureUsage,
			.bSRGB = Descriptor.TextureUsage == ETextureUsage::Color};
		if (IsCancellationRequested()) return Canceled();
		auto Translated = TranslateTexture2DSource(Bytes);
		if (IsCancellationRequested()) return Canceled();
		if (!Translated) return Failed(std::move(Translated.error()));
		auto Request = MakeTexture2DBuildRequest(
			*Translated, Product.Settings);
		if (!Request) return Failed(FormatTexture2DInputError(Request.error()));
		auto BuildResult = BuildTexture2DDetached(*Request);
		if (IsCancellationRequested()) return Canceled();
		if (!BuildResult)
			return Failed(FormatTextureBuildOperationError(BuildResult.error()));
		Product.PlatformData = std::move(*BuildResult);
		Product.SourceData = std::move(*Translated);
		return Product;
	}

}
