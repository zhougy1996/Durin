#include "MaterialCollectionBinding.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialParameterCollection.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin::MaterialBuildPrivate
{
	auto BindMaterialShaderMap(FMaterialProgram& Program, std::shared_ptr<const FMaterialShaderMap> ShaderMap,
		const FMaterialCompilerEnvironment& Environment, std::span<const FMaterialParameterCollectionLayout> Collections,
		EMaterialCollectionSource Source,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics, const DMaterialInterface* ExpressionOwner) -> bool
	{
		if (!ShaderMap) {
			Diagnostics.push_back({.Message = "Material compilation did not produce a shader map."});
			return false;
		}
		FMaterialProgram Bound;
		Bound.Quality = Environment.Quality;
		Bound.FeatureLevel = Environment.FeatureLevel;
		Bound.StaticBools = Environment.StaticBools;
		const auto& Uniforms = ShaderMap->GetUniformExpressionSet();
		std::vector<DObject*> Objects;
		if (Source == EMaterialCollectionSource::LiveObjects && !ExpressionOwner && !Uniforms.CollectionLayouts.empty()) {
			if (GIsGameThreadIdInitialized) CheckGameThread();
			Objects = GDObjectArray.Snapshot(EObjectQueryScope::LiveOnly);
		}
		for (const auto& Layout : Uniforms.CollectionLayouts) {
			const auto Captured = std::ranges::find(Collections, Layout.CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
			const auto Fail = [&](std::string_view Reason) {
				Diagnostics.push_back({.Message = std::format("Material parameter collection {} ({}): {}.",
					Layout.CollectionId.ToString(), Captured == Collections.end() ? Layout.AssetPath : Captured->AssetPath, Reason)});
				return false;
			};
			if (Captured == Collections.end() && (Source == EMaterialCollectionSource::RequestSnapshot || !ExpressionOwner)) return Fail("missing from compile request");
			if (Captured != Collections.end() && !Layout.HasCompatibleSchema(*Captured)) return Fail("request schema differs from compiled shader map");
			if (Source == EMaterialCollectionSource::RequestSnapshot) {
				Bound.ActiveCollections.push_back(*Captured);
				continue;
			}
			const auto AssetPath = Captured == Collections.end() ? std::string_view{} : std::string_view(Captured->AssetPath);
			DMaterialParameterCollection* Found = ExpressionOwner ? FindMaterialUniformCollection(*ExpressionOwner, Layout.CollectionId, AssetPath) : nullptr;
			for (auto* Object : Objects)
				if (auto* Collection = Cast<DMaterialParameterCollection>(Object); IsValid(Collection)
					&& Collection->GetCollectionId() == Layout.CollectionId
					&& (AssetPath.empty() || Collection->GetObjectPath() == AssetPath))
				{ Found = Collection; break; }
			if (!Found) return Fail("live collection is missing");
			auto Current = Found->BuildLayout();
			if (!Current || !Layout.HasCompatibleSchema(*Current)) return Fail("live schema differs from compiled shader map");
			Bound.ActiveCollections.push_back(std::move(*Current));
		}
		Bound.ShaderMap = std::move(ShaderMap);
		Program = std::move(Bound);
		return true;
	}
}
