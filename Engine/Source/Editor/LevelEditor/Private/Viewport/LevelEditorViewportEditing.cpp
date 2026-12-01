#include "Viewport/SelectViewportEditMode.h"

#include "Transactions/Transaction.h"
#include "Viewport/LevelEditorViewportClient.h"
#include "Viewport/TransformGizmo.h"
#include "LevelEditorTransformTargets.h"
#include "ILevelEditor.h"
#include "ComponentElementSelection.h"
#include "Actors/EditorActorSubsystem.h"

namespace Durin::LevelEditor
{
	namespace
	{
		class FSelectViewportEditMode final : public ILevelViewportEditMode
		{
		public:
			auto Exit(ILevelEditor& Host, bool) -> void override
			{
				if (LastClient) LastClient->GetTransformGizmo().CancelUpdate();
				if (LastClient && LastClient->GetTransformGizmo().IsDragging())
					throw std::runtime_error("Unable to restore the transform gesture.");
				LastClient = nullptr;
			}
			auto Tick(ILevelEditor& Host, FLevelEditorViewportClient& Client, const FSceneView& View,
				FLevelEditorViewportInput& Input, DTransactor* Transactions) -> bool override
			{
				auto* Selection = Host.GetMutableSelectionSet();
				if (!Selection) return false;
				if (!Host.IsReadOnly() && Host.GetLevel() && !Selection->GetSelectedActors().empty() && (Input.bDuplicate || Input.bDelete))
				{
					std::vector<AActor*> Actors;
					for (const auto& Actor : Selection->GetSelectedActors()) Actors.push_back(Actor.Get());
					const bool bDuplicate = Input.bDuplicate;
                    auto* Editor = Host.GetActorEditor();
                    if (!Editor) Host.ReportEditError("Actor editing service is unavailable.");
                    else if (bDuplicate)
                    {
                        const auto Copies = Editor->DuplicateActors(*Host.GetLevel(), Actors, {Host.IsReadOnly()});
                        if (Copies.empty()) Host.ReportEditError("Actor duplication failed.");
                        else
                        {
                            Actors.clear();
                            for (const auto& Actor : Copies) Actors.push_back(Actor.Get());
                            Selection->SetSelectedActors(Actors);
                        }
                    }
                    else if (Editor->DestroyActors(*Host.GetLevel(), Actors, {Host.IsReadOnly()})) Selection->SetSelectedActors({});
                    else Host.ReportEditError("Actor deletion failed.");
					Input.bDuplicate = Input.bDelete = false;
					return true;
				}
				const FTransformGizmoTargetSet Targets = GetGizmoTargets(Host);
				if (!Client.GetTransformGizmo().Update(Targets, View, Input, Transactions))
					Host.ReportEditError("Unable to apply or restore the transform gesture.");
				LastClient = Client.GetTransformGizmo().IsDragging() ? &Client : nullptr;
				if (Client.GetTransformGizmo().IsHovered() || Client.GetTransformGizmo().IsDragging())
				{
					return true;
				}
				if (!Input.bRequestSelection) return false;
				ApplyResult(Host, Client.PickViewport(Host.GetLevel(), View, Input.MousePosition), Input.bCtrl);
				return true;
			}

			auto GetGizmoTargets(const ILevelEditor& Host) const -> FTransformGizmoTargetSet override
			{
				const auto* Selection = Host.GetSelectionSet();
				return Selection ? MakeActorTransformGizmoTargets(*Selection) : FTransformGizmoTargetSet{};
			}

		private:
			FLevelEditorViewportClient* LastClient = nullptr;
			static auto ApplyResult(ILevelEditor& Host, const FViewportPickResult& Result, bool bCtrl) -> bool
			{
				auto* Selection = Host.GetMutableSelectionSet();
				if (!Selection || Result.Status != EViewportPickStatus::Completed) return false;
				if (!Result.Hit)
				{
					Selection->ClearSelection();
					return true;
				}
				AActor* Actor = Result.Hit->Actor.Get();
				DActorComponent* Component = Result.Hit->Component.Get();
				if (!Actor || !Component) return false;
				if (Result.Hit->Kind == EViewportPickHitKind::SceneGeometry)
				{
					if (bCtrl) Selection->ToggleActorSelection(Actor);
					else Selection->SelectActor(Actor);
					return true;
				}
				if (!Selection->IsActorSelected(Actor)) Selection->SelectActor(Actor);
				if (auto* Elements = Host.GetMutableElementSelection(); Elements && Result.Hit->Element.IsValid())
					Elements->Select(Component, Result.Hit->Element);
				else
					Selection->SelectComponent(Component);
				return true;
			}

		};

	} // namespace

	auto RegisterSelectViewportEditMode() -> FLevelViewportEditModeHandle
	{
		return FLevelViewportEditModeRegistry::Get().Register({
			.Id = "Select", .DisplayName = "Select", .Priority = std::numeric_limits<int32>::min(),
			.CanActivate = [](const ILevelEditor& Host) { return Host.GetSelectionSet() != nullptr; },
			.Factory = [] { return std::make_unique<FSelectViewportEditMode>(); },
		});
	}
} // namespace Durin::LevelEditor
