#if DURIN_WITH_EDITOR
#include "MaterialCollectionBinding.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialParameterCollection.h"

namespace Durin::MaterialBuildPrivate
{
	auto BindCompiledCollections(const FMaterialShaderMap& Map,
		std::span<const FMaterialParameterCollectionLayout> Captured, const DMaterialInterface* Owner)
		-> std::expected<std::vector<FMaterialParameterCollectionLayout>, std::string>
	{
		std::vector<FMaterialParameterCollectionLayout> Bound;
		for (const auto& Layout : Map.GetCompilationOutput().CollectionLayouts)
		{
			const auto Input = std::ranges::find(Captured, Layout.CollectionId, &FMaterialParameterCollectionLayout::CollectionId);
			const std::string_view Path = Input == Captured.end() ? std::string_view{} : Input->AssetPath;
			const auto Fail = [&](std::string_view Reason) {
				return std::unexpected(std::format("Material parameter collection {} ({}): {}.",
					Layout.CollectionId.ToString(), Path, Reason));
			};
			if (Input != Captured.end() && !Layout.HasCompatibleSchema(*Input))
				return Fail("request schema differs from compiled shader map");
			if (!Owner)
			{
				if (Input == Captured.end()) return Fail("missing from compile request");
				if (Input->DefaultPayload.size() != Layout.UniformLayout.UniformPayloadSize)
					return Fail("default payload size differs from compiled layout");
				Bound.push_back(*Input);
				continue;
			}
			auto* Collection = FindMaterialUniformCollection(*Owner, Layout.CollectionId, Path);
			if (!Collection) return Fail("live collection is missing");
			auto Current = Collection->BuildLayout();
			if (!Current || !Layout.HasCompatibleSchema(*Current)) return Fail("live schema differs from compiled shader map");
			Bound.push_back(std::move(*Current));
		}
		return Bound;
	}
}
#endif
