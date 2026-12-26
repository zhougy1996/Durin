#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailCustomization.h"

namespace Durin { class DActorComponent; }

namespace Durin::LevelEditor
{
	class ILevelEditor;

	// Provides Level Editor services and per-layout Actor aggregation policy.
	struct FLevelDetailHostContext final : IDetailHostContext
	{
		explicit FLevelDetailHostContext(ILevelEditor& InEditor) : Editor(InEditor) {}
		ILevelEditor& Editor;
		std::optional<std::vector<DActorComponent*>> ComponentDetailsTargets;
	};

	inline auto CreateLevelDetailLayout(ILevelEditor& Editor, std::string_view SearchText = {})
		-> std::shared_ptr<IDetailLayoutBuilder>
	{
		return CreateDetailLayoutBuilder(SearchText, std::make_shared<FLevelDetailHostContext>(Editor));
	}

	inline auto GetLevelDetailHostContext(IDetailLayoutBuilder& Builder) -> FLevelDetailHostContext&
	{
		auto* Host = dynamic_cast<FLevelDetailHostContext*>(Builder.GetHostContext());
		requiref(Host, "This detail customization requires Level Editor host services.");
		return *Host;
	}
}
