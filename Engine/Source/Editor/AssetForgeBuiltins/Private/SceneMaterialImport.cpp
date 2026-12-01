#include "SceneImportInternal.h"
#include "Materials/MaterialExpressionParameter.h"
#include "AssetForge/Builtins/PBRSurfaceMaterial.h"
#include "Asset/Asset.h"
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

		auto CheckParent(DMaterial& Parent, FMaterialExpressionRecipe& Graph) -> std::string
		{
			if (Parent.GetDomain() != EMaterialDomain::Surface)
				return "The selected parent must be a Surface material.";
			// Compare actual wiring, including UVs, shared samples and channel selection.
			// Defaults and presentation metadata may differ; instance overrides replace values.
			std::unordered_map<FGuid, FName> BoundParameters;
			for (auto& Expression : Graph.Expressions)
				if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()))
				{
					const auto Expected = Parameter->GetParameterDefinition();
					const auto* Definition = Parent.FindParameterDefinitionByInfo(Expected.GetParameterInfo());
					if (!Definition || Definition->Type != Expected.Type ||
						(Expected.Type == EMaterialParameterType::Texture && Definition->TextureUsage != Expected.TextureUsage))
						return "Parent is missing a compatible PBR parameter: " + Expected.DisplayName;
					const auto [Binding, Inserted] = BoundParameters.emplace(Definition->Id, Expected.Name);
					if (!Inserted && Binding->second != Expected.Name)
						return "Parent shares incompatible PBR parameter roles: " + Expected.DisplayName;
					if (!Parameter->SetParameterDefinition(*Definition))
						return "Parent has an incompatible PBR parameter: " + Expected.DisplayName;
				}
			if (!Graph.MatchesGraph(Parent))
				return "Parent sampling, channels or UV graph does not match this source. Select a material created from a compatible source, or choose Create Materials.";
			return {};
		}

		auto SelectMaterial(const FSceneMaterialImportOptions& Options, const std::string& Identity)
			-> const FSceneMaterialSelection&
		{
			const auto It = std::ranges::find(Options.Overrides, Identity, &FSceneMaterialOverride::StableIdentity);
			return It == Options.Overrides.end() ? Options.Default : It->Selection;
		}

		auto ConfigureMaterial(const FAssetImportPlan& Plan, FSceneOutputData& Output, FImportOutputSummary& Summary,
			const FPackagePath& Destination, const FSceneMaterialSelection& Selection,
			const std::vector<FImportOutputSummary>& Outputs) -> std::string
		{
			Output.bExistingMaterialMapping = false;
			Output.bStandardPBRParent = false;
			if (Selection.Mode == ESceneMaterialImportMode::UseExisting)
			{
				FSoftObjectPath Path;
				auto* Material = FSoftObjectPath::TryCreate(Selection.ExistingMaterialPath, Path)
					? LoadObject<DMaterialInterface>(Path) : nullptr;
				if (!Material || !Material->GetPackage())
					return "Select a packaged existing material or material instance.";
				Output.bExistingMaterialMapping = true;
				Output.PreservedMaterial = TStrongObjectPtr<DMaterialInterface>(Material);
				Output.MappedName = Material->GetFName().ToString();
				Output.Kind = Cast<DMaterialInstance>(Material) ? ESceneOutputKind::MaterialInstance : ESceneOutputKind::Material;
				Output.TextureBindings.clear();
				Output.Dependencies.clear();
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
			if (std::ranges::contains(Outputs, Output.Parent->GetPackage()->GetPackagePathIdentity(), &FImportOutputSummary::AssetPath))
				return "The selected parent is an output of this import. Select a parent outside the output set.";
			auto Recipe = MakeImportedSurfaceRecipe(MakeSceneSurfaceRoles(Plan, Output));
			return ValidateSceneInstanceParent(*Output.Parent, Recipe.Graph, Output.bStandardPBRParent);
		}
	}

	auto ValidateSceneInstanceParent(DMaterial& Parent, FMaterialExpressionRecipe& ImportedGraph, bool& bStandardPBRParent) -> std::string
	{
		auto Standard = MakePBRSurfaceMaterialMRExpressions();
		bStandardPBRParent = CheckParent(Parent, Standard).empty();
		if (bStandardPBRParent) return {};
		return CheckParent(Parent, ImportedGraph);
	}

	auto ConfigureSceneMaterials(FAssetImportPlan& Plan, FAssetImportReport& Report,
		const FPackagePath& Destination, const FSceneMaterialImportOptions& Options) -> bool
	{
		std::unordered_set<std::string> OverrideIds;
		for (const auto& Override : Options.Overrides)
			if (!OverrideIds.insert(Override.StableIdentity).second ||
				std::ranges::none_of(Plan.Outputs, [&](const auto& Output) {
					return IsSceneMaterial(Output.Kind) && Output.StableIdentity == Override.StableIdentity;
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
			auto& Summary = *std::ranges::find(Report.Outputs, Output.StableIdentity, &FImportOutputSummary::StableIdentity);
			auto Error = ConfigureMaterial(Plan, Output, Summary, Destination,
				SelectMaterial(Options, Output.StableIdentity), Report.Outputs);
			if (Error.empty()) continue;
			bValid = false;
			RecordOutputConflict(Report, Summary, EImportDiagnosticCategory::InvalidPlan, std::move(Error));
		}
		return bValid;
	}

	auto MakeSceneMaterialPreview(const FAssetImportPlan& Plan, std::span<const FImportOutputSummary> Outputs,
		std::span<const FImportDiagnostic> PlanningDiagnostics,
		const FSceneMaterialImportOptions& Options) -> std::vector<FSceneMaterialPreview>
	{
		auto Conflicts = GetConflictInfos(PlanningDiagnostics);
		std::vector<FSceneMaterialPreview> Rows;
		for (const auto& Output : Plan.Outputs)
		{
			if (!IsSceneMaterial(Output.Kind)) continue;
			const auto& Summary = *std::ranges::find(Outputs, Output.StableIdentity, &FImportOutputSummary::StableIdentity);
			auto& Row = Rows.emplace_back();
			Row.StableIdentity = Output.StableIdentity;
			Row.SourceName = std::ranges::find(Plan.Scene->Materials, Output.SourceIndex,
				&FImportedMaterial::SourceMaterialIndex)->SourceName;
			Row.Selection = SelectMaterial(Options, Output.StableIdentity);
			Row.bPreserved = Output.bExistingMaterialMapping;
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
				Row.Message = Output.bStandardPBRParent ? "Compatible standard PBR mapping" : "Compatible imported PBR mapping";
			else Row.Message = "Create editable local material";
		}
		return Rows;
	}
}
