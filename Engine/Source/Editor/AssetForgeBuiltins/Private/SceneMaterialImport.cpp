#include "SceneImportInternal.h"
#include "SurfaceProperties.h"
#include "Asset/AssetImportData.h"
#include "Asset/SceneAssetImportData.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/MaterialTypes.h"
#include "Texture/Texture2D.h"
#include "Materials/Material.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "Materials/MaterialInstance.h"

namespace Durin::AssetForge::Builtins
{
	namespace
	{
		auto GetConflictInfos(std::span<const FImportDiagnostic> PlanningDiagnostics)
		{
			return PlanningDiagnostics | std::views::filter([](const FImportDiagnostic& Diagnostic) {
				return Diagnostic.Severity == EImportDiagnosticSeverity::Error && !Diagnostic.OutputIdentity.empty();
			});
		}

		auto SelectMaterial(const FSceneMaterialImportOptions& Options, const std::string& Identity)
			-> const FSceneMaterialSelection&
		{
			const auto It = std::ranges::find(Options.Overrides, Identity, &FSceneMaterialOverride::StableIdentity);
			return It == Options.Overrides.end() ? Options.Default : It->Selection;
		}

		auto ConfigureMaterial(FSceneOutputData& Output,
			const FPackagePath& Destination, const FSceneMaterialSelection& Selection,
			const std::vector<FSceneOutputData>& Outputs) -> std::string
		{
			auto& Summary = Output.Summary;
			if (Selection.Mode == ESceneMaterialImportMode::UseExisting)
			{
				FSoftObjectPath Path;
				auto* Material = FSoftObjectPath::TryCreate(Selection.ExistingMaterialPath, Path)
					? LoadObject<DMaterialInterface>(Path) : nullptr;
				if (!Material || !Material->GetPackage())
					return "Select a packaged existing material or material instance.";
				Output.Asset.Reset(Material);
				Output.MappedName = Material->GetFName().ToString();
				Output.Kind = Cast<DMaterialInstance>(Material) ? ESceneOutputKind::MaterialInstance : ESceneOutputKind::Material;
				Output.TextureBindings.clear();
				Summary.AssetPath = Material->GetPackage()->GetPackagePathIdentity();
				Summary.Role = Output.Kind == ESceneOutputKind::Material ? "Material" : "MaterialInstance";
				Summary.AssetClassName = Material->GetClass()->GetQualifiedName().ToString();
				Summary.Disposition = EImportOutputDisposition::Preserve;
				return {};
			}
			const bool bInstance = Selection.Mode == ESceneMaterialImportMode::CreateInstances;
			if (!bInstance && Selection.Mode != ESceneMaterialImportMode::CreateMaterials)
				return "Unknown scene material import mode.";
			Output.Kind = bInstance ? ESceneOutputKind::MaterialInstance : ESceneOutputKind::Material;
			Summary.Role = bInstance ? "MaterialInstance" : "Material";
			Summary.AssetClassName = bInstance ? "Durin::DMaterialInstanceConstant" : "Durin::DMaterial";
			if (!FPackagePath::TryCreate(Destination.ToString() + "/Materials/" + (bInstance ? "MI_" : "M_")
				+ std::string(Summary.AssetPath.GetPackageName()), Summary.AssetPath))
				return "The generated material path is invalid.";
			if (!bInstance) return {};

			FSoftObjectPath ParentPath;
			if (FSoftObjectPath::TryCreate(Selection.ParentMaterialPath, ParentPath))
				Output.Parent = TStrongObjectPtr<DMaterial>(LoadObject<DMaterial>(ParentPath));
			if (!Output.Parent.Get()) return "Select an existing parent Material to create instances.";
			if (std::ranges::contains(Outputs, Output.Parent->GetPackage()->GetPackagePathIdentity(),
				[](const auto& Other) -> const auto& { return Other.Summary.AssetPath; }))
				return "The selected parent is an output of this import. Select a parent outside the output set.";
			return {};
		}

		auto ApplyInstanceParameters(DMaterialInstanceConstant& Instance, const FImportedSurface& Surface)
			-> std::expected<void, std::string>
		{
			using V = FMaterialParameterValue;
			const auto Reachability = Instance.GetParameterReachability();
			const auto* Parent = Instance.GetParent();
			std::expected<void, std::string> Result;
			for (const auto& Entry : Private::SurfaceProperties)
			{
				const std::string Name = Entry.Name;
				const auto It = Surface.Samples.find(Entry.Property);
				const FImportedSurfaceSample Defaults;
				const auto& Sample = It == Surface.Samples.end() ? Defaults : It->second;
				const auto Set = [&](const char* Suffix, V Value) {
					const FMaterialParameterInfo Info{.Name = FName(Name + Suffix)};
					if (!Result || !Reachability->ParameterNames.contains(Info.Name)) return;
					const auto* Definition = Parent->FindParameterDefinitionByInfo(Info);
					if (!Definition || !Definition->Value.HasSameType(Value)) return;
					if (Sample.Texture && Value.GetType() == EMaterialParameterType::Texture)
						Value = V::MakeTexture(Sample.Texture, ESamplerSourceMode::FromTextureAsset,
							Definition->Value.GetTexture().TextureFallback);
					Result = Instance.SetParameterValueByInfo(Info, Value);
				};
				Set("", Entry.Factor(Surface.Values.Get(Entry.Property).Literal));
				Set("Texture", V::MakeTexture(Sample.Texture, {}, Entry.Fallback));
				Set("UVChannel", V::MakeScalar(Sample.UVChannel.X));
				Set("UVScale", V::MakeVector4({Sample.UVScale.X, Sample.UVScale.Y, 0, 0}));
				Set("UVOffset", V::MakeVector4({Sample.UVOffset.X, Sample.UVOffset.Y, 0, 0}));
				Set("UVRotation", V::MakeScalar(Sample.UVRotation.X));
				if (!Result) break;
			}
			return Result;
		}
	}

	auto ConfigureSceneMaterials(FAssetImportPlan& Plan, FAssetImportReport& Report,
		const FPackagePath& Destination, const FSceneMaterialImportOptions& Options) -> bool
	{
		std::unordered_set<std::string> OverrideIds;
		for (const auto& Override : Options.Overrides)
			if (!OverrideIds.insert(Override.StableIdentity).second ||
				std::ranges::none_of(Plan.Outputs, [&](const auto& Output) {
					return IsSceneMaterial(Output.Kind) && Output.Summary.StableIdentity == Override.StableIdentity;
				}))
			{
				Report.Message = "Material override has a duplicate or unknown source identity.";
				Report.Diagnostics.push_back({.Category = EImportDiagnosticCategory::InvalidPlan, .Phase = "asset-preflight",
					.OutputIdentity = Override.StableIdentity, .Message = Report.Message});
				return false;
			}
		bool bValid = true;
		for (auto& Output : Plan.Outputs)
		{
			if (!IsSceneMaterial(Output.Kind)) continue;
			auto Error = ConfigureMaterial(Output, Destination,
				SelectMaterial(Options, Output.Summary.StableIdentity), Plan.Outputs);
			if (Error.empty()) continue;
			bValid = false;
			RecordOutputConflict(Report, Output.Summary, EImportDiagnosticCategory::InvalidPlan, std::move(Error));
		}
		return bValid;
	}

	auto MakeSceneMaterialPreview(const FAssetImportPlan& Plan,
		std::span<const FImportDiagnostic> PlanningDiagnostics,
		const FSceneMaterialImportOptions& Options) -> std::vector<FSceneMaterialPreview>
	{
		auto Conflicts = GetConflictInfos(PlanningDiagnostics);
		std::vector<FSceneMaterialPreview> Rows;
		for (const auto& Output : Plan.Outputs)
		{
			if (!IsSceneMaterial(Output.Kind)) continue;
			const auto& Summary = Output.Summary;
			auto& Row = Rows.emplace_back();
			Row.StableIdentity = Summary.StableIdentity;
			Row.SourceName = Plan.Document->Materials[Output.SourceIndex].SourceName;
			Row.Selection = SelectMaterial(Options, Summary.StableIdentity);
			Row.bPreserved = Summary.Disposition == EImportOutputDisposition::Preserve;
			if (Row.bPreserved || Row.Selection.Mode != ESceneMaterialImportMode::UseExisting)
				Row.AssetPath = Summary.AssetPath;
			Row.bCompatible = Summary.Disposition != EImportOutputDisposition::Conflict;
			if (!Row.bCompatible)
			{
				const auto Error = std::ranges::find(Conflicts, Row.StableIdentity, &FImportDiagnostic::OutputIdentity);
				require(Error != Conflicts.end());
				Row.Message = Error->Message;
			}
			else if (Row.bPreserved) Row.Message = "Use existing material without modifying it";
			else if (Output.Kind == ESceneOutputKind::MaterialInstance)
				Row.Message = "Create instance with matching parent parameters";
			else Row.Message = "Create editable local material";
		}
		return Rows;
	}

	auto BuildSceneMaterial(const FAssetImportPlan& Plan, const FSceneOutputData& Output)
		-> std::expected<void, FImportDiagnostic>
	{
		const auto& Imported = Plan.Document->Materials[Output.SourceIndex];
		auto* Material = Cast<DMaterialInterface>(Output.Asset.Get());
		using P = EMaterialProperty;
		FImportedSurface Surface;
		Surface.Values.Get(P::MP_BaseColor).Literal = {Imported.BaseColorFactor.r, Imported.BaseColorFactor.g, Imported.BaseColorFactor.b};
		Surface.Values.Get(P::MP_Metallic).Literal = {Imported.MetallicFactor};
		Surface.Values.Get(P::MP_Roughness).Literal = {Imported.RoughnessFactor};
		Surface.Values.Get(P::MP_EmissiveColor).Literal = {Imported.EmissiveFactor.r, Imported.EmissiveFactor.g, Imported.EmissiveFactor.b};
		if (Imported.AlphaMode != EImportedAlphaMode::Opaque)
			Surface.Values.Get(Imported.AlphaMode == EImportedAlphaMode::Mask ? P::MP_OpacityMask : P::MP_Opacity).Literal = {Imported.BaseColorFactor.a};
		for (const auto& Link : Output.TextureBindings)
		{
			auto& Sample = Surface.Samples[Link.Property];
			Sample = Link.Sample;
			Sample.Texture = Cast<DTexture2D>(Plan.Outputs[Link.TextureOutput].Asset.Get());
		}
		FMaterialStaticProperties Properties;
		Properties.BlendMode = Imported.AlphaMode == EImportedAlphaMode::Mask ? EMaterialBlendMode::Masked
			: Imported.AlphaMode == EImportedAlphaMode::Blend ? EMaterialBlendMode::Translucent : EMaterialBlendMode::Opaque;
		Properties.bTwoSided = Imported.bDoubleSided;
		Properties.OpacityMaskThreshold = Imported.AlphaCutoff;
		const auto Failed = [](std::string Message) {
			return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::ValidationFailure,
				.Phase = "scene-material-parameters", .Message = std::move(Message)});
		};
		if (auto* Instance = Cast<DMaterialInstanceConstant>(Material))
		{
			// The parent adds emissive to its baked image and reads opacity from base-color alpha.
			if (Surface.Samples.contains(P::MP_EmissiveColor)) Surface.Values.Get(P::MP_EmissiveColor).Literal = {};
			if (Surface.Samples.contains(P::MP_Opacity)) Surface.Samples.at(P::MP_Opacity) = Surface.Samples.at(P::MP_BaseColor);
			const FMaterialPropertyOverrides Overrides{.bOverrideBlendMode = true,
				.bOverrideOpacityMaskThreshold = true, .bOverrideTwoSided = true, .Values = Properties};
			if (!Output.Parent || !Instance->SetParentAndPropertyOverrides(Output.Parent.Get(), Overrides))
				return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::MissingDependency,
					.Phase = "scene-dependency-binding", .Message = "Scene material parent could not be applied."});
			if (auto Applied = ApplyInstanceParameters(*Instance, Surface); !Applied)
				return Failed(std::move(Applied.error()));
		}
		else
		{
			// Strength is baked into the image. Omit the identity multiply in the local graph.
			if (Surface.Samples.contains(P::MP_EmissiveColor)) Surface.Values.Get(P::MP_EmissiveColor).Literal = {1, 1, 1};
			auto* Local = Cast<DMaterial>(Material);
			Local->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			if (!MakeImportedSurfaceRecipe(Surface).Apply(*Local))
				return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::ValidationFailure,
					.Phase = "scene-material-graph", .Message = "Could not create the imported material graph."});
			if (auto Applied = Local->SetStaticProperties(Properties); !Applied)
				return Failed(std::move(Applied.error()));
		}

		const auto& Source = Plan.RootSource();
		FAssetImportDataState ImportState;
		ImportState.SourceData.Sources.push_back({.Role = "source",
			.DisplayLabel = std::filesystem::path(Source.SourcePath).filename().generic_string(),
			.Hint = Source.SourcePath, .HintBase = ESourceHintBase::Absolute,
			.ContentHashLow = Source.ContentHash.HashLow, .ContentHashHigh = Source.ContentHash.HashHigh,
			.ByteCount = Source.ByteCount});
		if (const auto Validation = ImportState.Validate(); !Validation)
			return Failed(FormatAssetImportDataError(Validation.error()));
		auto* ImportData = NewObject<DSceneAssetImportData>(Material, "AssetImportData");
		if (!ImportData || !Material->SetAssetImportData(*ImportData))
			return Failed("Scene material import data could not be attached.");
		ImportData->SourceIdentity = Source.SourcePath;
		ImportData->OutputIdentity = Output.Summary.StableIdentity;
		ImportData->SetState(std::move(ImportState));
		return {};
	}
}
