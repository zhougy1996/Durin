#include "LevelDetailCustomization.h"
#include "Panels/DetailsPanelTargeting.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "Customizations/ActorComponentDetails.h"

#include "Components/ActorComponent.h"
#include "Components/CameraComponent.h"
#include "Components/LightComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/SkyLightComponent.h"
#include "Components/VolumetricCloudComponent.h"
#include "Actors/StaticMeshActor.h"
#include "StaticMeshMaterialSlotDetails.h"
#include "DObject/Class.h"
#include "DObject/Property.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "LevelEditorCustomizations.h"

namespace Durin::LevelEditor
{
	namespace
	{
		struct FComponentLayoutDependency
		{
			explicit FComponentLayoutDependency(DActorComponent* InComponent)
				: Component(InComponent), Name(InComponent->GetFName()), Class(InComponent->GetClass()) {}

			auto Matches(DActorComponent* Current) const -> bool
			{
				return Current && Component.Get() == Current && Name == Current->GetFName()
					&& Class == Current->GetClass();
			}

			TWeakObjectPtr<DActorComponent> Component;
			FName Name;
			const DClass* Class;
		};

		auto IsAggregatedComponent(const DActorComponent* Component) -> bool
		{
			return DetailsPanelTargeting::IsLiveComponent(Component) && Component->GetCreationMethod() != EComponentCreationMethod::Generated;
		}

		auto IsPartitioned(const AActor& Actor) -> bool
		{
			const auto* Level = Actor.GetLevel();
			const auto* World = Level ? Level->GetWorld() : nullptr;
			return World && World->GetWorldPartition();
		}

		auto TrackActorLayout(IDetailLayoutBuilder& Builder, AActor& Actor, bool Partitioned) -> void
		{
			std::vector<FComponentLayoutDependency> Components;
			Components.reserve(Actor.GetComponents().size());
			for (const auto& Entry : Actor.GetComponents())
			{
				if (!IsAggregatedComponent(Entry.Get())) continue;
				Components.emplace_back(Entry.Get());
			}
			Builder.SetCacheValidator([Actor = TWeakObjectPtr<AActor>(&Actor), Partitioned,
				Root = TWeakObjectPtr<DSceneComponent>(Actor.GetRootComponent()),
				Components = std::move(Components), Revision = DetailsPanelTargeting::GetComponentRevision(Actor)]() mutable {
				const auto* Current = Actor.Get();
				if (!Current || IsPartitioned(*Current) != Partitioned || Root.Get() != Current->GetRootComponent()
					|| Root.GetKey() != FObjectKey(Current->GetRootComponent())) return false;
				const auto CurrentRevision = DetailsPanelTargeting::GetComponentRevision(*Current);
				if (Revision == CurrentRevision) return true;
				size_t Index = 0;
				for (const auto& Entry : Current->GetComponents())
				{
					if (!IsAggregatedComponent(Entry.Get())) continue;
					if (Index == Components.size() || !Components[Index].Matches(Entry.Get())) return false;
					++Index;
				}
				if (Index != Components.size()) return false;
				Revision = CurrentRevision;
				return true;
			});
		}

		class FActorDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder&) -> void override {}

			auto FinalizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto* Host = dynamic_cast<FLevelDetailHostContext*>(Builder.GetHostContext());
				if (!Host) return;
				auto* Actor = Cast<AActor>(Builder.GetObject());
				if (!Actor) return;
				const bool Partitioned = IsPartitioned(*Actor);
				if (!Partitioned) Builder.HideProperty(Builder.GetProperty("bIsSpatiallyLoaded"));
				TrackActorLayout(Builder, *Actor, Partitioned);
				BuildActorComponentDetails(Host->Editor, Actor, Builder);
			}
		};

		class FComponentDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto* Object = Builder.GetObject();
				if (Cast<DCameraComponent>(Object))
				{
					Builder.EditCategory("Camera").SetSortOrder(-90);
					auto& Projection = Builder.EditCategory("Projection");
					Projection.SetSortOrder(-80);
					Projection.AddProperty(Builder.GetProperty("ProjectionSettings"));
					Builder.EditCategory("View Distance").SetSortOrder(-70);
				}
				else if (Cast<DLightComponent>(Object))
				{
					auto& Light = Builder.EditCategory("Light");
					Light.SetSortOrder(-90);
					Light.AddProperty(Builder.GetProperty("Intensity"));
					Light.AddProperty(Builder.GetProperty("Color"));
					Builder.EditCategory("Shadows").SetSortOrder(-80);
					Builder.EditCategory("Cascaded Shadow Maps").SetSortOrder(-70);
				}
				else if (Cast<DVolumetricCloudComponent>(Object))
				{
					Builder.EditCategory("Activation").SetSortOrder(-90);
					Builder.EditCategory("Layer").SetSortOrder(-80);
				}
			}

			auto FinalizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				if (!dynamic_cast<FLevelDetailHostContext*>(Builder.GetHostContext())) return;
				if (auto* Component = Cast<DActorComponent>(Builder.GetObject()))
				{
					Builder.SetCacheValidator([
						Dependency = FComponentLayoutDependency(Component)] {
						return Dependency.Matches(Dependency.Component.Get());
					});
				}
			}
		};

		class FSkyLightDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto* Component = Cast<DSkyLightComponent>(Builder.GetObject());
				if (!Component) return;
				Builder.EditCategory("Light").SetSortOrder(-90);
				Builder.EditCategory("Source").SetSortOrder(-80);
				if (Component->GetClass()->FindPropertyByName("EligibilityStatus"))
				{
					Builder.HideProperty(Builder.GetProperty("EligibilityStatus"));
					Builder.EditCategory("Diagnostics").AddCustomRow("EligibilityStatus Eligibility Status")
						.ObjectText("SkyLight.Eligibility", *Component, "Eligibility Status", [](DObject& Object) {
							auto& Light = static_cast<DSkyLightComponent&>(Object);
							Light.RefreshEligibilityDiagnostic();
							return Light.GetEligibilityStatus();
						});
				}
				Builder.EditCategory("Capture").AddCustomRow("Recapture Sky Light")
					.ValueContent("Recapture", [Component](const FDetailWidgetContext& Context) {
						return Context.Button("Recapture Sky Light", [Component] { Component->Recapture(); });
					});
			}
		};

		// Presents a StaticMeshActor's primary component through task-oriented categories.
		class FStaticMeshActorDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				auto* Actor = Cast<AStaticMeshActor>(Builder.GetObject());
				if (!Actor) return;
				GetLevelDetailHostContext(Builder).ComponentDetailsTargets = std::vector<DActorComponent*>{};
				auto* Component = Actor->GetStaticMeshComponent();
				if (!IsAggregatedComponent(Component) || !Actor->OwnsComponent(Component)) return;
				auto& Mesh = Builder.EditCategory("StaticMesh", "Static Mesh");
				Mesh.SetSortOrder(-90);
				Mesh.AddExternalObjectProperty(*Component, "StaticMesh");
				AddStaticMeshMaterialSlotDetails(Builder, Component, "StaticMesh");
				auto& Rendering = Builder.EditCategory("Rendering");
				Rendering.SetSortOrder(-80);
				Rendering.AddExternalObjectProperty(*Component, "bVisible");
				auto& Collision = Builder.EditCategory("Collision");
				Collision.SetSortOrder(-70);
				Collision.AddExternalObjectProperty(*Component, "BodyInstance");
			}
		};
		// Selects the component that supplies a built-in Actor's primary controls.
		class FActorComponentDetailsCustomization final : public IDetailCustomization
		{
		public:
			explicit FActorComponentDetailsCustomization(std::function<DActorComponent*(AActor*)> InResolve)
				: Resolve(std::move(InResolve)) {}
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				DObject* Object = Builder.GetObject();
				if (auto* Actor = Cast<AActor>(Object))
				{
					const std::array Targets{Resolve(Actor)};
					GetLevelDetailHostContext(Builder).ComponentDetailsTargets = std::vector<DActorComponent*>(Targets.begin(), Targets.end());
				}
			}
		private:
			std::function<DActorComponent*(AActor*)> Resolve;
		};
	}

	auto CreateActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FActorDetailsCustomization>();
	}

	auto CreateComponentDetailsCustomization() -> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FComponentDetailsCustomization>();
	}

	auto CreateActorComponentDetailsCustomization(std::function<DActorComponent*(AActor*)> ResolveComponent)
		-> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FActorComponentDetailsCustomization>(std::move(ResolveComponent));
	}

	auto CreateSkyLightDetailsCustomization() -> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FSkyLightDetailsCustomization>();
	}

	auto CreateStaticMeshActorDetailsCustomization() -> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FStaticMeshActorDetailsCustomization>();
	}

	auto BuildActorComponentDetails(ILevelEditor& Editor, AActor* Actor,
		IDetailLayoutBuilder& Builder) -> void
	{
		if (!Actor) return;
		DSceneComponent* Root = Actor->GetRootComponent();
		if (IsAggregatedComponent(Root) && Actor->OwnsComponent(Root))
		{
			auto& TransformCategory = Builder.EditCategory("Transform");
			TransformCategory.SetSortOrder(-100);
			TransformCategory.AddExternalObjectProperty(*Root, "RelativeLocation", {.Label = "Location"});
			TransformCategory.AddExternalObjectProperty(*Root, "RelativeRotation", {.Label = "Rotation"});
			TransformCategory.AddExternalObjectProperty(*Root, "RelativeScale3D", {.Label = "Scale"});
		}

		std::vector<DActorComponent*> Components;
		Components.reserve(Actor->GetComponents().size());
		std::unordered_set<DActorComponent*> Visited;
		const auto AddComponent = [&](DActorComponent* Component) {
			if (IsAggregatedComponent(Component)
				&& Visited.insert(Component).second) Components.push_back(Component);
		};
		auto* Host = dynamic_cast<FLevelDetailHostContext*>(Builder.GetHostContext());
		if (Host && Host->ComponentDetailsTargets)
		{
			if (Host->ComponentDetailsTargets->empty()) return;
			std::unordered_set<DActorComponent*> Owned;
			Owned.reserve(Actor->GetComponents().size());
			for (const auto& Entry : Actor->GetComponents()) Owned.insert(Entry.Get());
			for (auto* Component : *Host->ComponentDetailsTargets)
				if (Owned.contains(Component)) AddComponent(Component);
		}
		else for (const auto& Entry : Actor->GetComponents()) AddComponent(Entry.Get());
		const bool bShowComponentGroup = Components.size() > 1;
		for (DActorComponent* Component : Components)
		{
			const std::string Label = Component->GetName();
			const std::string TypeName = Component->GetClass()->GetQualifiedName().ToString();
			auto ComponentBuilder = Builder.CreateChildLayout(std::make_shared<FLevelDetailHostContext>(Editor));
			ComponentBuilder->ApplyRegisteredCustomizations(Component);
			if (Component == Root)
				for (const char* Name : {"RelativeLocation", "RelativeRotation", "RelativeScale3D"})
					ComponentBuilder->HideProperty(Component->GetClass()->FindPropertyByName(Name));
			ComponentBuilder->AddDefaultProperties(Component, false);
			ComponentBuilder->AddDefaultFunctions();
			Builder.AddChildLayout(std::move(ComponentBuilder), Label + " " + TypeName,
				bShowComponentGroup ? std::string_view(Label) : std::string_view{});
		}
	}

}
