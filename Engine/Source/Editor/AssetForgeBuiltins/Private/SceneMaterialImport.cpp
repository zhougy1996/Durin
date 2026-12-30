#include "SceneImportInternal.h"
#include "SurfaceProperties.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "Asset/AssetImportData.h"
#include "Asset/SceneAssetImportData.h"
#include "DObject/DObjectGlobals.h"
#include "Materials/MaterialTypes.h"
#include "Materials/MaterialExpressionArithmetic.h"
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
			const FPackagePath& Destination, const FSceneMaterialSelection& Selection) -> std::string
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
				Summary.MappedName = Material->GetFName().ToString();
				Output.Kind = Cast<DMaterialInstance>(Material) ? ESceneOutputKind::MaterialInstance : ESceneOutputKind::Material;
				Output.TextureBindings.clear();
				Summary.AssetPath = Material->GetPackage()->GetPackagePathIdentity();
				Summary.Role = Output.Kind == ESceneOutputKind::Material ? "Material" : "MaterialInstance";
				Summary.AssetClassName = Material->GetClass()->GetQualifiedName().ToString();
				Summary.Disposition = EImportOutputDisposition::Preserve;
				return {};
			}
			const bool bShared = Selection.Mode == ESceneMaterialImportMode::CreateSharedInstances;
			const bool bInstance = bShared || Selection.Mode == ESceneMaterialImportMode::CreateInstances;
			if (!bInstance && Selection.Mode != ESceneMaterialImportMode::CreateMaterials)
				return "Unknown scene material import mode.";
			Output.Kind = bInstance ? ESceneOutputKind::MaterialInstance : ESceneOutputKind::Material;
			Summary.Role = bInstance ? "MaterialInstance" : "Material";
			Summary.AssetClassName = bInstance ? "Durin::DMaterialInstanceConstant" : "Durin::DMaterial";
			if (!FPackagePath::TryCreate(Destination.ToString() + "/Materials/" + (bInstance ? "MI_" : "M_")
				+ std::string(Summary.AssetPath.GetPackageName()), Summary.AssetPath))
				return "The generated material path is invalid.";
			if (bShared)
			{
				const bool Separate = std::ranges::any_of(Output.TextureBindings, [](const auto& Binding) {
					return (Binding.Property == EMaterialProperty::MP_Metallic || Binding.Property == EMaterialProperty::MP_Roughness)
						&& Binding.Sample.OutputIndex == Private::RedChannel;
				});
				Output.ParentLayout = Separate ? EPBRMapLayout::SeparateRed : EPBRMapLayout::Packed;
			}
			if (!bInstance || bShared) return {};

			FSoftObjectPath ParentPath;
			if (FSoftObjectPath::TryCreate(Selection.ParentMaterialPath, ParentPath))
				Output.Parent = TStrongObjectPtr<DMaterial>(LoadObject<DMaterial>(ParentPath));
			if (!Output.Parent.Get()) return "Select an existing parent Material to create instances.";
			return {};
		}

		auto MakeSurface(const FAssetImportPlan& Plan, const FSceneOutputData& Output, bool bBindTextures)
			-> FImportedSurface
		{
			const auto& Imported = Plan.Document->Materials[Output.SourceIndex];
			using P = EMaterialProperty;
			FImportedSurface Surface;
			Surface.Values.Get(P::MP_BaseColor).Literal = {Imported.BaseColorFactor.r, Imported.BaseColorFactor.g, Imported.BaseColorFactor.b};
			Surface.Values.Get(P::MP_Metallic).Literal = {Imported.MetallicFactor};
			Surface.Values.Get(P::MP_Roughness).Literal = {Imported.RoughnessFactor};
			Surface.Values.Get(P::MP_EmissiveColor).Literal = {Imported.EmissiveFactor.r, Imported.EmissiveFactor.g, Imported.EmissiveFactor.b};
			for (const auto& Link : Output.TextureBindings)
			{
				auto& Sample = Surface.Samples[Link.Property];
				Sample = Link.Sample;
				if (bBindTextures) Sample.Texture = Cast<DTexture2D>(Plan.Outputs[Link.TextureOutput].Asset.Get());
			}
			Surface.Properties.bTwoSided = Imported.bDoubleSided;
			Surface.Properties.OpacityMaskThreshold = Imported.AlphaCutoff;
			auto Mode = Imported.AlphaMode;
			const auto Base = Surface.Samples.find(P::MP_BaseColor);
			if (Mode == EImportedAlphaMode::MaskIfTransparent)
			{
				// Preview has no pixels. Resolve the preset against the built source before compilation.
				const bool Alpha = Imported.BaseColorFactor.a < 1.f || (Base != Surface.Samples.end() &&
					(!bBindTextures || Base->second.Texture->GetSource().HasTransparency()));
				Mode = Alpha ? EImportedAlphaMode::Mask : EImportedAlphaMode::Opaque;
			}
			if (Mode == EImportedAlphaMode::Opaque) return Surface;
			const bool Masked = Mode == EImportedAlphaMode::Mask;
			Surface.Properties.BlendMode = Masked ? EMaterialBlendMode::Masked : EMaterialBlendMode::Translucent;
			const auto Property = Masked ? P::MP_OpacityMask : P::MP_Opacity;
			Surface.Values.Get(Property).Literal = {Imported.BaseColorFactor.a};
			if (Base != Surface.Samples.end())
			{
				auto Alpha = Base->second;
				Alpha.OutputIndex = Private::AlphaChannel;
				Surface.Samples.emplace(Property, Alpha);
			}
			return Surface;
		}

		auto MapParameters(const DMaterial& Parent, const FImportedSurface& Surface,
			auto Matched, auto Missing) -> bool
		{
			const auto Reachable = Parent.GetAuthoredParameterReachability();
			bool Any = false;
			using P = EMaterialProperty;
			using V = FMaterialParameterValue;
			for (const auto& Entry : Private::SurfaceProperties)
			{
				const auto Property = Entry.Property;
				const auto It = Surface.Samples.find(Property);
				const FImportedSurfaceSample Defaults;
				const auto& Sample = It == Surface.Samples.end() ? Defaults : It->second;
				const auto Map = [&](const char* Suffix, V Value, bool Required) -> bool {
					const FMaterialParameterInfo Info{.Name = FName(std::string(Entry.Name) + Suffix)};
					const auto* Definition = Reachable->Parameters.contains({Value.GetType(), Info.Name})
						? Parent.FindParameterDefinitionByInfo(Value.GetType(), Info) : nullptr;
					if (!Definition || !Definition->Value.HasSameType(Value))
					{
						if (Required) Missing(Info.Name);
						return false;
					}
					if (Sample.Texture && Value.GetType() == EMaterialParameterType::Texture)
						Value = V::MakeTexture(Sample.Texture, ESamplerSourceMode::FromTextureAsset,
							Definition->Value.GetTexture().TextureFallback);
					if (Value != Definition->Value) Matched(Info, Value);
					return true;
				};
				const auto& Literal = Surface.Values.Get(Property).Literal;
				const bool Factor = Property == P::MP_BaseColor || Property == P::MP_Metallic || Property == P::MP_Roughness
					|| (Property == P::MP_EmissiveColor && Literal != FMaterialProgramLiteral{})
					|| ((Property == P::MP_Opacity || Property == P::MP_OpacityMask) && Literal.X != 1.f);
				Any |= Map("", Entry.Factor(Literal), Factor) && Factor;
				if (It == Surface.Samples.end() || Entry.UsesBaseAlpha()) continue;
				if (!Map(Entry.TextureSuffix(Sample.OutputIndex), V::MakeTexture(Sample.Texture, {}, Entry.Fallback), true)) continue;
				Any = true;
				Map("UVChannel", V::MakeScalar(Sample.UVChannel.X), Sample.UVChannel != Defaults.UVChannel);
				Map("UVScale", V::MakeVector4({Sample.UVScale.X, Sample.UVScale.Y, 0, 0}), Sample.UVScale != Defaults.UVScale);
				Map("UVOffset", V::MakeVector4({Sample.UVOffset.X, Sample.UVOffset.Y, 0, 0}), Sample.UVOffset != Defaults.UVOffset);
				Map("UVRotation", V::MakeScalar(Sample.UVRotation.X), Sample.UVRotation != Defaults.UVRotation);
			}
			return Any;
		}

	}

	auto ConfigureSceneMaterials(FAssetImportPlan& Plan, FAssetImportReport& Report,
		const FPackagePath& Destination, const FSceneMaterialImportOptions& Options, bool bIncludeUnusedResources) -> bool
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
			const auto& Selection = SelectMaterial(Options, Output.Summary.StableIdentity);
			auto Error = ConfigureMaterial(Output, Destination, Selection);
			if (Error.empty() && Output.Parent)
			{
				const auto Surface = MakeSurface(Plan, Output, false);
				const bool Any = MapParameters(*Output.Parent, Surface,
					[](const auto&, const auto&) {},
					[&](FName Name) {
						Report.Diagnostics.push_back({.Severity = EImportDiagnosticSeverity::Warning,
							.Category = EImportDiagnosticCategory::TranslationFailure, .Phase = "scene-material-parameters",
							.SourceIdentity = Name.ToString(), .OutputIdentity = Output.Summary.StableIdentity,
							.Message = "Parent cannot bind " + Name.ToString() + "."});
					});
				if (!Any) Error = "The selected parent has no compatible reachable surface inputs.";
				else if ((Surface.Samples.contains(EMaterialProperty::MP_OpacityMask) && Output.Parent->FindParameterDefinition(EMaterialParameterType::Texture, FName("OpacityMaskTexture")))
					|| (Surface.Samples.contains(EMaterialProperty::MP_Opacity) && Output.Parent->FindParameterDefinition(EMaterialParameterType::Texture, FName("OpacityTexture"))))
					Error = "This parent uses a separate opacity map. Select a parent using base color alpha.";
				else if (Surface.Samples.contains(EMaterialProperty::MP_EmissiveColor) &&
					Cast<DMaterialExpressionAdd>(Output.Parent->CaptureRootInputs().Get(EMaterialProperty::MP_EmissiveColor).Connection.Expression.Get()))
					Error = "This parent uses the legacy additive emissive template. Select a multiplicative parent.";
			}
			if (Error.empty()) continue;
			bValid = false;
			RecordOutputConflict(Report, Output.Summary, EImportDiagnosticCategory::InvalidPlan, std::move(Error));
		}
		if (!bValid) return false;
		if (!bIncludeUnusedResources)
		{
			std::unordered_set<std::string> RequiredTextures;
			for (const auto& Output : Plan.Outputs)
				for (const auto& Binding : Output.TextureBindings)
					RequiredTextures.insert(Binding.TextureIdentity);
			std::erase_if(Plan.Outputs, [&](const auto& Output) {
				return Output.Kind == ESceneOutputKind::Texture2D && !RequiredTextures.contains(Output.Summary.StableIdentity);
			});
		}

		// Resolve row references only after pruning outputs of preserved materials.
		std::map<EPBRMapLayout, size_t> Parents;
		const size_t Count = Plan.Outputs.size();
		for (size_t Row = 0; Row < Count; ++Row)
		{
			auto& Output = Plan.Outputs[Row];
			if (!Output.ParentLayout) continue;
			const auto Layout = *Output.ParentLayout;
			const bool Separate = Layout == EPBRMapLayout::SeparateRed;
			const auto [It, New] = Parents.emplace(Layout, Plan.Outputs.size());
			Output.ParentOutput = It->second;
			if (!New) continue;
			FPackagePath Path;
			if (!FPackagePath::TryCreate(Destination.ToString() + (Separate ? "/Materials/M_ScenePBR_Red" : "/Materials/M_ScenePBR"), Path))
			{
				Report.Message = "The shared parent path is invalid.";
				return false;
			}
			Plan.Outputs.push_back({.Summary = {.StableIdentity = Separate ? "scene:parent:pbr:red" : "scene:parent:pbr",
				.Role = "MaterialParent", .AssetPath = std::move(Path), .AssetClassName = "Durin::DMaterial"},
				.Kind = ESceneOutputKind::MaterialParent, .ParentLayout = Layout});
		}
		return true;
	}

	auto MakeSceneMaterialPreview(const FAssetImportPlan& Plan,
		std::span<const FImportDiagnostic> PlanningDiagnostics,
		const FSceneMaterialImportOptions& Options) -> std::vector<FSceneMaterialPreview>
	{
		auto Conflicts = GetConflictInfos(PlanningDiagnostics);
		std::vector<FSceneMaterialPreview> Rows;
		for (const auto& Output : Plan.Outputs)
		{
			if (!IsSceneMaterial(Output.Kind) || Output.Kind == ESceneOutputKind::MaterialParent) continue;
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
			else if (Row.Selection.Mode == ESceneMaterialImportMode::CreateSharedInstances)
				Row.Message = "Create instance of shared PBR parent";
			else if (Output.Kind == ESceneOutputKind::MaterialInstance)
			{
				Row.Message = "Create instance with matching parent parameters";
				for (const auto& Diagnostic : PlanningDiagnostics)
					if (Diagnostic.OutputIdentity == Row.StableIdentity) Row.Message += " " + Diagnostic.Message;
			}
			else Row.Message = "Create editable local material";
		}
		return Rows;
	}

	auto BuildSceneMaterial(const FAssetImportPlan& Plan, const FSceneOutputData& Output)
		-> std::expected<void, FImportDiagnostic>
	{
		auto* Material = Cast<DMaterialInterface>(Output.Asset.Get());
		if (Output.Kind == ESceneOutputKind::MaterialParent)
		{
			auto* Parent = Cast<DMaterial>(Material);
			Parent->SetEditCompileMode(EMaterialEditCompileMode::Manual);
			if (!MakePBRSurfaceMaterialMRExpressions(*Output.ParentLayout).Apply(*Parent))
				return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::ValidationFailure,
					.Phase = "scene-material-graph", .Message = "Failed to create the shared PBR graph."});
			return {};
		}
		const auto Surface = MakeSurface(Plan, Output, true);
		const auto& Properties = Surface.Properties;
		const auto Failed = [](std::string Message) {
			return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::ValidationFailure,
				.Phase = "scene-material-parameters", .Message = std::move(Message)});
		};
		if (auto* Instance = Cast<DMaterialInstanceConstant>(Material))
		{
			const FMaterialPropertyOverrides Overrides{.bOverrideBlendMode = true,
				.bOverrideOpacityMaskThreshold = true, .bOverrideTwoSided = true, .Values = Properties};
			auto* Parent = Output.ParentOutput ? Cast<DMaterial>(Plan.Outputs[*Output.ParentOutput].Asset.Get()) : Output.Parent.Get();
			if (!Instance->SetParentAndPropertyOverrides(Parent, Overrides))
				return std::unexpected(FImportDiagnostic{.Category = EImportDiagnosticCategory::MissingDependency,
					.Phase = "scene-dependency-binding", .Message = "Scene material parent could not be applied."});
			std::expected<void, std::string> Applied;
			const bool Any = MapParameters(*Parent, Surface,
				[&](const auto& Info, const auto& Value) {
					if (Applied) Applied = Instance->SetParameterValueByInfo(Info, Value);
				}, [](FName) {});
			if (!Any) return Failed("The selected parent has no compatible reachable surface inputs.");
			if (!Applied) return Failed(std::move(Applied.error()));
		}
		else
		{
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
