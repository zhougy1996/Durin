#pragma once

#include "CoreMinimal.h"
#include "PropertyEditor/DetailCustomization.h"
#include "PropertyEditor/DetailLayoutBuilder.h"

namespace Durin { class AActor; class DActorComponent; }

namespace Durin::LevelEditor
{
	class ILevelEditor;
	auto CreateActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
	auto CreateComponentDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
	auto CreateSkyLightDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;
	auto CreateStaticMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization>;

	auto CreateActorComponentDetailsCustomization(
		std::function<DActorComponent*(AActor*)> ResolveComponent) -> std::shared_ptr<IDetailCustomization>;

	auto BuildActorComponentDetails(ILevelEditor& Editor, AActor* Actor,
		FDetailLayoutBuilder& Builder) -> void;
}
