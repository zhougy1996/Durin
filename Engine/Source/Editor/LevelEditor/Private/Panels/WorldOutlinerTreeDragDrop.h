#pragma once

#include "CoreMinimal.h"
#include "Widgets/MTreeView.h"
#include "Workspace/ActorHierarchyDropTarget.h"
#include "Actors/SceneOutlinerDragDrop.h"
#include "Engine/Actor.h"
#include "Panels/WorldOutlinerHierarchy.h"
#include "Workspace/LevelEditorContext.h"

namespace Durin::LevelEditor
{
	// The view owner retains the binding only while the context and hierarchy are alive.
	class FWorldOutlinerTreeDragDrop
	{
		using EPhase = MTreeView<FOutlinerItem>::EDropPhase;

	public:
		FWorldOutlinerTreeDragDrop(FLevelEditorContext& InContext, FWorldOutlinerHierarchy& InHierarchy)
			: Context(InContext), Hierarchy(InHierarchy) {}

		enum class EAccess { SourceOnly, Edit };

		[[nodiscard]] static auto Bind(MTreeView<FOutlinerItem>& Tree, FLevelEditorContext& Context, FWorldOutlinerHierarchy& Hierarchy,
			EAccess Access = EAccess::Edit) -> std::shared_ptr<FWorldOutlinerTreeDragDrop>
		{
			auto Binding = std::make_shared<FWorldOutlinerTreeDragDrop>(Context, Hierarchy);
			const std::weak_ptr Weak = Binding;
			MTreeView<FOutlinerItem>::FDropHandler Receive;
			if (Access == EAccess::Edit)
			{
				Receive = [Weak](const FMonaDragDropEvent& Event, FOutlinerItem Target, EMonaItemDropZone Zone, EPhase Phase) {
					auto Owner = Weak.lock();
					if (!Owner || Zone != EMonaItemDropZone::OntoItem || !Owner->Hierarchy.IsCurrent()
						|| !Owner->Context.IsCurrentLevel(Owner->Hierarchy.GetLevelKey().ResolveObjectPtr())) return false;
					return Owner->Receive(*Event.Operation, Target, Phase);
				};
			}
			Tree.SetDragDrop([Weak](FOutlinerItem Item) -> std::shared_ptr<FMonaDragDropOperation> {
				auto Current = [Weak] {
					auto View = Weak.lock();
					return View && View->CanEdit();
				};
				auto Owner = Weak.lock();
				if (!Owner || !Current()) return {};
				auto& Model = Owner->Hierarchy;
				const auto Level = Model.GetLevelKey();
				if (auto Folder = Model.ResolveFolder(Item))
				{
					if (!Folder->IsValid()) return {};
					return std::make_shared<FActorFolderDragDropOp>(Level, *Folder, Item->Name, Current);
				}
				auto* Actor = Model.Resolve(Item);
				if (!Actor || !Owner->Context.IsActorSelected(Actor)) return {};
				std::vector<TObjectKey<AActor>> Actors;
				for (const auto& Selected : Owner->Context.GetSelectedActors())
				{
					if (!Model.FindActor(Selected.Get())) return {};
					Actors.emplace_back(Selected.Get());
				}
				auto Label = Actors.size() == 1 ? Actor->GetActorLabel() : std::to_string(Actors.size()) + " actors";
				return std::make_shared<FActorDragDropOp>(Level, std::move(Actors), std::move(Label), Current);
			}, std::move(Receive));
			return Binding;
		}

		static constexpr std::array AttachNames{"Keep World", "Keep Relative", "Snap to Target"};
		static constexpr std::array DetachNames{"Keep World", "Keep Relative"};
		std::function<bool()> BeforeDrop;
		EAttachmentTransformRule AttachmentRule = EAttachmentTransformRule::KeepWorld;
		EDetachmentTransformRule DetachmentRule = EDetachmentTransformRule::KeepWorld;

	private:
		auto CanEdit() const -> bool
		{
			return Hierarchy.IsCurrent() && Context.IsCurrentLevel(Hierarchy.GetLevelKey().ResolveObjectPtr())
				&& !Context.IsReadOnly() && Context.GetActorEditor();
		}

		auto Receive(FMonaDragDropOperation& Operation, FOutlinerItem Target, EPhase Phase) const -> bool
		{
			const auto Folder = Hierarchy.ResolveFolder(Target);
			using FDestination = FActorHierarchyDropTarget::FDestination;
			FActorHierarchyDropTarget Receiver(Context, Folder ? FDestination(*Folder)
				: FDestination(TObjectKey<AActor>(Hierarchy.Resolve(Target))));
			Receiver.AttachmentRule = AttachmentRule;
			Receiver.DetachmentRule = DetachmentRule;
			if (Phase == EPhase::Drop) return Receiver.Deliver(Operation, Hierarchy, BeforeDrop);
			const auto Validation = Receiver.Preview(Operation);
			using EResult = ESceneOutlinerDropCompatibility;
			if (auto* Drag = dynamic_cast<FActorDragDropOp*>(&Operation); Drag && (Validation.Result == EResult::Attach
				|| (Validation.Result == EResult::MoveActors && Validation.IsLevelRoot)))
			{
				const auto* Rule = Validation.Result == EResult::Attach
					? AttachNames[static_cast<size_t>(AttachmentRule)] : DetachNames[static_cast<size_t>(DetachmentRule)];
				Drag->SetToolTip(std::format("{} · {}", Validation.GetText(), Rule));
			}
			else Validation.UpdateDecorator(Operation);
			return Validation.IsValid();
		}

		FLevelEditorContext& Context;
		FWorldOutlinerHierarchy& Hierarchy;
	};
}
