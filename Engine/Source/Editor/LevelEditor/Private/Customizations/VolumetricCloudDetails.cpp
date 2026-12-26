#include "LevelDetailCustomization.h"
#include "PropertyEditor/DetailCustomizationRegistry.h"
#include "VolumetricCloudDetails.h"

#include "Components/VolumetricCloudComponent.h"
#include "DObject/Object.h"
#include "Engine/Actor.h"
#include "Engine/Level.h"
#include "LevelEditorCustomizations.h"
#include "MonaImGui.h"
#include "ILevelEditor.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto DrawFact(const char* Label, std::string_view Value) -> void
		{
			MonaImGui::PropertyEdit::BeginRow(Label, true);
			ImGui::TextWrapped("%.*s", static_cast<int>(Value.size()), Value.data());
			MonaImGui::PropertyEdit::EndRow(true);
		}

		auto IsEligible(const DVolumetricCloudComponent* Component) -> bool
		{
			return Component && Component->IsRegistered() && Component->IsEnabled()
				&& Component->GetOwner() && !Component->GetOwner()->IsHidden()
				&& Component->GetEligibilityStatus() == "Ready";
		}

		auto IsPreferred(const DVolumetricCloudComponent* A,
			const DVolumetricCloudComponent* B) -> bool
		{
			if (!B) return true;
			if (A->GetPriority() != B->GetPriority())
				return A->GetPriority() > B->GetPriority();
			return std::pair(A->GetVolumetricCloudSceneId(), A->GetObjectPath())
				< std::pair(B->GetVolumetricCloudSceneId(), B->GetObjectPath());
		}

		auto FindActive(DLevel* Level) -> DVolumetricCloudComponent*
		{
			DVolumetricCloudComponent* Active = nullptr;
			if (!Level) return nullptr;
			for (const TObjectPtr<AActor>& ActorPtr : Level->GetActors())
			{
				AActor* Actor = ActorPtr.Get();
				if (!Actor) continue;
				for (const TObjectPtr<DActorComponent>& ComponentPtr : Actor->GetComponents())
				{
					auto* Cloud = Cast<DVolumetricCloudComponent>(ComponentPtr.Get());
					if (IsEligible(Cloud) && IsPreferred(Cloud, Active)) Active = Cloud;
				}
			}
			return Active;
		}

		auto GetCloudStatus(const DVolumetricCloudComponent* Component,
			const DVolumetricCloudComponent* Active) -> std::string
		{
			if (Active == Component) return "Active: selected for rendering.";
			if (IsEligible(Component))
				return "Ignored: another eligible cloud has higher priority.";
			return Component->GetEligibilityStatus();
		}

		class FVolumetricCloudDetailsCustomization final
			: public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				DObject* Object = Builder.GetObject();
				auto& Editor = GetLevelDetailHostContext(Builder).Editor;
				auto* Component = Cast<DVolumetricCloudComponent>(Object);
				if (!Component) return;
				Builder.HideProperty(Builder.GetProperty("EligibilityStatus"));

				auto Status = [&Editor](DObject& Target) {
					auto& Cloud = static_cast<DVolumetricCloudComponent&>(Target);
					Cloud.RefreshEligibilityDiagnostic();
					return GetCloudStatus(&Cloud, FindActive(Editor.GetLevel()));
				};
				Builder.EditCategory("Diagnostics").AddCustomRow(
					"Volumetric Cloud Active Ignored Ineligible Eligibility Status",
					[Status, Component](FPropertyView&, const FPropertyViewContext&) {
						DrawFact("Cloud status", Status(*Component));
						return false;
					}).ObjectText("VolumetricCloud.Status", *Component, "Cloud status", Status);
			}
		};
	}

	auto CreateVolumetricCloudDetailsCustomization()
		-> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FVolumetricCloudDetailsCustomization>();
	}
}
