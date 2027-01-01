#include "Panels/LevelEditorPresentation.h"
#include "ClassIconFinder.h"
#include "EditorIcons.h"
#include "Components/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/MeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/ShapeComponent.h"
#include "DObject/Class.h"

#include "Actors/CameraActor.h"
#include "Actors/DirectionalLightActor.h"
#include "Actors/PlayerStart.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/Package.h"
#include "Engine/Level.h"
#include "Engine/Actor.h"

namespace Durin::LevelEditor
{
	auto RegisterLevelEditorClassIcons(FClassIconSet& Icons) -> void
	{
		require(Icons.Register({
			{DCameraComponent::StaticClass(), EEditorIcon::Camera},
			{DLightComponent::StaticClass(), EEditorIcon::Light},
			{DMeshComponent::StaticClass(), EEditorIcon::Mesh},
			{ACameraActor::StaticClass(), EEditorIcon::Camera},
			{APlayerStart::StaticClass(), EEditorIcon::PlayerStart},
			{ADirectionalLightActor::StaticClass(), EEditorIcon::Light},
		}));
	}

	auto ActorIcon(AActor* Actor) -> EEditorIcon
	{
		if (!Actor) return EEditorIcon::Actor;
		if (auto Icon = FindClassIcon(Actor->GetClass())) return *Icon;
		// User-created actors may acquire a mesh without changing their class.
		return Actor->FindComponentByClass<DStaticMeshComponent>() ? EEditorIcon::Mesh : EEditorIcon::Actor;
	}

	auto ComponentCategory(const DClass* Type) -> std::string_view
	{
		if (Type->IsChildOf(DCameraComponent::StaticClass())) return "Camera";
		if (Type->IsChildOf(DLightComponent::StaticClass())) return "Lights";
		if (Type->IsChildOf(DMeshComponent::StaticClass())) return "Rendering";
		if (Type->IsChildOf(DShapeComponent::StaticClass())) return "Collision";
		if (Type->IsChildOf(DSceneComponent::StaticClass())) return "Scene";
		return "Gameplay";
	}

	auto LevelDisplayName(const DLevel* Level) -> std::string
	{
		if (!Level) return "No Level";
		if (const DPackage* Package = Level->GetPackage())
		{
			FPackagePath Path;
			if (FPackagePath::TryCreate(Package->GetPackagePath(), Path)) return std::string(Path.GetPackageName());
		}
		return Level->GetName().empty() ? "Transient Level" : Level->GetName();
	}
}
