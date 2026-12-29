#include "Misc/Build.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "Materials/MaterialGraphChanges.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpressionSnapshot.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialGraphSnapshot.h"
#include "MaterialExpressionOwnership.h"
#include "DObject/Archive.h"
#include "DObject/Property.h"
#include "DObject/ObjectKey.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	static auto CaptureMaterialOutputBindings(const DMaterial& Root) -> FMaterialOutputBindings
	{
		const auto& Attributes = *Root.GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes);
		FMaterialOutputBindings Result{Root.UsesMaterialAttributes(), Attributes.GetExpressionId(), Attributes.OutputIndex};
		Result.Properties.reserve(FMaterialAttributeDefinitionMap::GetDefinitions().size());
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto Input = Root.GetNumericInputForProperty(Field.Property);
			Result.Properties.push_back({Input->Connection.GetExpressionId(), Input->Connection.OutputIndex,
				Input->UseConstant, {Input->Constant.begin(), Input->Constant.end()}});
		}
		return Result;
	}

	using N = EMaterialGraphNodeChange;
	using G = EMaterialGraphChange;

	auto FMaterialGraphChangeSet::MarkNode(FGuid Id, N Change) -> void
	{
		if (Has(G::Reset) || Change == N::None) return;
		auto It = std::ranges::find(Nodes, Id, &FMaterialGraphNodeChange::NodeId);
		if (It == Nodes.end()) { Nodes.push_back({Id, Change}); return; }
		if ((Change & N::Removed) != N::None)
		{
			if ((It->Flags & N::Added) != N::None) Nodes.erase(It);
			else It->Flags = N::Removed;
		}
		else if ((Change & N::Added) != N::None)
		{
			It->Flags = (It->Flags & N::Removed) != N::None
				? N::Content | N::Interface | N::Inputs | N::Position : N::Added;
		}
		else if ((It->Flags & (N::Added | N::Removed)) == N::None) It->Flags |= Change;
	}
	auto FMaterialGraphChangeSet::MarkGraph(G Change) -> void
	{
		Flags |= Change;
		if (Has(G::Reset)) { Flags = G::Reset; Nodes.clear(); }
	}
	auto FMaterialGraphChangeSet::Merge(const FMaterialGraphChangeSet& Other) -> void
	{
		MarkGraph(Other.Flags);
		for (const auto& Node : Other.Nodes) MarkNode(Node.NodeId, Node.Flags);
	}

	namespace
	{
		auto GetOwnerExpressions(const DObject& Owner, const DMaterial* Material) -> const FMaterialExpressionCollection&
		{
			if (Material) return Material->GetExpressionCollection();
			const auto* Function = Cast<DMaterialFunction>(&Owner);
			check(Function);
			return Function->GetExpressionCollection();
		}

		auto CaptureLayout(const FMaterialExpressionCollection& Expressions, const DMaterial* Material)
			-> FMaterialGraphLayoutSnapshot
		{
			return {Private::CollectExpressionLayout(Expressions), Material ? Material->GetRootPosition() : std::pair<int32, int32>{}};
		}
	}

	auto CaptureMaterialGraphSnapshot(const DObject& Owner, FMaterialGraphSnapshot& Snapshot)
		-> const FMaterialExpressionCollection&
	{
		const auto* Material = Cast<DMaterial>(&Owner);
		const auto& Expressions = GetOwnerExpressions(Owner, Material);
		Snapshot = {.Layout = CaptureLayout(Expressions, Material)};
		if (Material)
		{
			Snapshot.Properties = Material->GetStaticProperties();
			Snapshot.Domain = Material->GetDomain();
			Snapshot.RootInputs = CaptureMaterialOutputBindings(*Material);
		}
		return Expressions;
	}

	namespace
	{
		std::vector<TWeakObjectPtr<DObject>> ObservedOwners;
		struct FNodeState
		{
			DClass* Class = nullptr;
			FObjectKey Identity;
			std::optional<EMaterialTextureDimension> TextureDimension;
			std::vector<FPropertyValueSnapshotPayload> Properties;
		};
		struct FGraphState
		{
			std::unordered_map<FGuid, FNodeState> Nodes;
			std::vector<FGuid> Order;
			FMaterialGraphSnapshot Graph;
			bool bValid = true;
		};
		auto Capture(DObject& Owner) -> FGraphState
		{
			FGraphState State;
			const auto& Collection = CaptureMaterialGraphSnapshot(Owner, State.Graph);
			for (const auto& Expression : Collection.Expressions)
			{
				if (!Expression) { State.bValid = false; continue; }
				State.Order.push_back(Expression->Id);
				auto& Node = State.Nodes[Expression->Id];
				Node.Identity = FObjectKey(Expression.Get());
				Node.Class = Expression->GetClass();
				if (const auto* Texture = Cast<DMaterialExpressionTextureParameter>(Expression.Get())) Node.TextureDimension = Texture->DefaultValue.Dimension;
				State.bValid &= CaptureMaterialExpressionProperties(*Expression, Node.Properties);
			}
			return State;
		}
		auto MarkLayoutNodeDifference(FMaterialGraphChangeSet& Result, FGuid Id,
			const FMaterialGraphNodePresentation* Before, const FMaterialGraphNodePresentation* After) -> void
		{
			if (Before && After && *Before == *After) return;
			const std::string_view OldName = Before ? std::string_view(Before->DisplayName) : std::string_view{};
			const std::string_view NewName = After ? std::string_view(After->DisplayName) : std::string_view{};
			Result.MarkNode(Id, OldName == NewName ? N::Position : N::Position | N::Content);
		}
		auto DifferenceLayout(const FMaterialGraphLayoutSnapshot& Before,
			const FMaterialGraphLayoutSnapshot& After) -> FMaterialGraphChangeSet
		{
			FMaterialGraphChangeSet Result;
			if (Before.RootPosition != After.RootPosition) Result.MarkGraph(G::RootPosition);
			std::unordered_map<FGuid, FMaterialGraphNodePresentation> Positions;
			for (const auto& Position : Before.Presentation.Nodes) Positions.emplace(Position.NodeId, Position);
			for (const auto& Position : After.Presentation.Nodes)
			{
				const auto It = Positions.find(Position.NodeId);
				MarkLayoutNodeDifference(Result, Position.NodeId, It == Positions.end() ? nullptr : &It->second, &Position);
				Positions.erase(Position.NodeId);
			}
			for (const auto& [Id, Position] : Positions)
				MarkLayoutNodeDifference(Result, Id, &Position, nullptr);
			return Result;
		}
		auto UpdateObservedPositions(const DObject& Owner, FMaterialGraphLayoutSnapshot& Observed,
			std::vector<FGuid>& NodeIds, bool bRootPosition) -> FMaterialGraphChangeSet
		{
			FMaterialGraphChangeSet Result;
			const auto* Material = Cast<DMaterial>(&Owner);
			if (Material && bRootPosition && Observed.RootPosition != Material->GetRootPosition())
			{
				Observed.RootPosition = Material->GetRootPosition();
				Result.MarkGraph(G::RootPosition);
			}
			if (NodeIds.empty()) return Result;
			const auto& Expressions = GetOwnerExpressions(Owner, Material).Expressions;
			std::ranges::sort(NodeIds);
			NodeIds.erase(std::ranges::unique(NodeIds).begin(), NodeIds.end());
			auto& Nodes = Observed.Presentation.Nodes;
			for (const auto& Id : NodeIds)
			{
				const auto* Expression = FindMaterialExpression(Expressions, Id);
				if (!Expression || !Expression->EditorLayout.bAuthored) continue;
				const auto& Layout = Expression->EditorLayout;
				FMaterialGraphNodePresentation Position{Id, Layout.X, Layout.Y, Layout.DisplayName};
				const auto It = std::ranges::lower_bound(Nodes, Id, {}, &FMaterialGraphNodePresentation::NodeId);
				const bool bExisting = It != Nodes.end() && It->NodeId == Id;
				MarkLayoutNodeDifference(Result, Id, bExisting ? &*It : nullptr, &Position);
				if (bExisting) *It = std::move(Position);
				else Nodes.insert(It, std::move(Position));
			}
			return Result;
		}
		auto Difference(const FGraphState& Before, const FGraphState& After) -> FMaterialGraphChangeSet
		{
			FMaterialGraphChangeSet Result;
			if (!Before.bValid || !After.bValid) { Result.MarkGraph(G::Reset); return Result; }
			for (const auto& [Id, Old] : Before.Nodes)
				if (!After.Nodes.contains(Id)) Result.MarkNode(Id, N::Removed);
			for (const auto& [Id, Node] : After.Nodes)
			{
				const auto It = Before.Nodes.find(Id);
				if (It == Before.Nodes.end()) { Result.MarkNode(Id, N::Added); continue; }
				const auto& Old = It->second;
				if (Old.Identity != Node.Identity || Old.Class != Node.Class || Old.Properties.size() != Node.Properties.size())
				{
					Result.MarkNode(Id, N::Content | N::Interface | N::Inputs);
					continue;
				}
				for (size_t Index = 0; Index < Node.Properties.size(); ++Index)
				{
					if (Old.Properties[Index] == Node.Properties[Index]) continue;
					const auto Name = Node.Properties[Index].GetProperty()->NamePrivate;
					// Known display/value fields cannot change pin identities or connections.
					// Unknown fields conservatively invalidate the node interface as well.
					const bool bDefinition = Name == FName("Metadata") || Name == FName("bHasRange")
						|| Name == FName("MinimumValue") || Name == FName("MaximumValue");
					if (bDefinition) Result.MarkGraph(G::ParameterDefinitions);
					if (Name == FName("DefaultValue") && Old.TextureDimension == Node.TextureDimension)
						Result.MarkNode(Id, N::Content | N::ParameterValue);
					else if (bDefinition || Name == FName("Value")) Result.MarkNode(Id, N::Content);
					else Result.MarkNode(Id, N::Content | N::Interface | N::Inputs);
				}
			}
			const auto& OldGraph = Before.Graph;
			const auto& NewGraph = After.Graph;
			if (NewGraph.RootInputs && (OldGraph.RootInputs != NewGraph.RootInputs
				|| OldGraph.Properties.ShadingModel != NewGraph.Properties.ShadingModel
				|| OldGraph.Properties.BlendMode != NewGraph.Properties.BlendMode || OldGraph.Domain != NewGraph.Domain))
				Result.MarkGraph(G::RootInputs);
			Result.Merge(DifferenceLayout(OldGraph.Layout, NewGraph.Layout));
			// Unpositioned nodes use collection order for their deterministic fallback layout.
			if (Before.Order != After.Order)
				for (const auto Id : After.Order)
					if (!std::ranges::contains(NewGraph.Layout.Presentation.Nodes, Id, &FMaterialGraphNodePresentation::NodeId)) Result.MarkNode(Id, N::Position);
			return Result;
		}
	}

	struct FMaterialGraphChangeSource::FImpl
	{
		TMulticastDelegate<void(const FMaterialGraphChangeSet&)> Changed;
		std::vector<std::pair<FDelegateHandle, std::shared_ptr<bool>>> Listeners;
		FGraphState Observed;
		uint64 EditRevision = 0;
		uint32 BatchDepth = 0;
		bool bPending = false;
		bool bGraphPending = false;
		bool bPresentationPending = false;
		bool bRootPositionPending = false;
		std::vector<FGuid> PendingPositions;
		TWeakObjectPtr<DObject> Owner;
		bool bDispatching = false;
	};
	FMaterialGraphChangeSource::FMaterialGraphChangeSource() = default;
	FMaterialGraphChangeSource::~FMaterialGraphChangeSource() = default;
	auto FMaterialGraphChangeSource::Subscribe(DObject& Owner,
		std::function<void(const FMaterialGraphChangeSet&)> Callback) -> FDelegateHandle
	{
		check(IsInGameThread());
		if (!Impl) Impl = std::make_unique<FImpl>();
		if (!Impl->Changed.IsBound())
		{
			Impl->Observed = Capture(Owner);
			Impl->Owner = &Owner;
			std::erase_if(ObservedOwners, [](const auto& Entry) { return !Entry.IsValid(); });
			ObservedOwners.emplace_back(&Owner);
		}
		auto Active = std::make_shared<bool>(true);
		const auto Handle = Impl->Changed.AddLambda([Active, Callback = std::move(Callback)](const auto& Changes) {
			if (*Active) Callback(Changes);
		});
		Impl->Listeners.emplace_back(Handle, std::move(Active));
		return Handle;
	}
	auto FMaterialGraphChangeSource::Unsubscribe(FDelegateHandle Handle) -> void
	{
		check(IsInGameThread());
		if (!Impl) return;
		// The delegate takes a listener snapshot. Disable detached callbacks in that
		// snapshot too, so closing another observer during publication is safe.
		std::erase_if(Impl->Listeners, [&](const auto& Listener) {
			if (Listener.first != Handle) return false;
			*Listener.second = false;
			return true;
		});
		Impl->Changed.Remove(Handle);
		if (!Impl->Changed.IsBound())
		{
			Impl->Observed = {};
			std::erase_if(ObservedOwners, [&](const auto& Entry) { return Entry.GetKey() == Impl->Owner.GetKey() || !Entry.IsValid(); });
		}
	}
	auto FMaterialGraphChangeSource::GetEditRevision() -> uint64
	{
		check(IsInGameThread());
		if (!Impl) Impl = std::make_unique<FImpl>();
		return Impl->EditRevision;
	}
	auto FMaterialGraphChangeSource::Publish(DObject& Owner) -> void
	{
		check(IsInGameThread());
		if (Impl) ++Impl->EditRevision;
		Refresh(Owner);
	}
	auto FMaterialGraphChangeSource::Refresh(DObject& Owner) -> void
	{
		if (!Impl || !Impl->Changed.IsBound()) return;
		Impl->bGraphPending = true;
		Impl->bPending = true;
		Flush(Owner);
	}
	auto FMaterialGraphChangeSource::PublishPresentation(DObject& Owner) -> void
	{
		check(IsInGameThread());
		if (Impl) ++Impl->EditRevision;
		if (!Impl || !Impl->Changed.IsBound()) return;
		Impl->bPresentationPending = true;
		Impl->bPending = true;
		Flush(Owner);
	}

	auto FMaterialGraphChangeSource::PublishPositions(DObject& Owner, std::span<const FGuid> NodeIds, bool bRootPosition) -> void
	{
		check(IsInGameThread());
		if (NodeIds.empty() && !bRootPosition) return;
		if (Impl) ++Impl->EditRevision;
		if (!Impl || !Impl->Changed.IsBound()) return;
		Impl->PendingPositions.insert(Impl->PendingPositions.end(), NodeIds.begin(), NodeIds.end());
		Impl->bRootPositionPending |= bRootPosition;
		Impl->bPending = true;
		Flush(Owner);
	}
	auto FMaterialGraphChangeSource::Flush(DObject& Owner) -> void
	{
		if (Impl->BatchDepth || Impl->bDispatching) return;
		Impl->bDispatching = true;
		struct FDispatchGuard
		{
			bool& Dispatching;
			~FDispatchGuard() { Dispatching = false; }
		} Guard{Impl->bDispatching};
		while (Impl->bPending && Impl->Changed.IsBound())
		{
			Impl->bPending = false;
			const bool bPresentation = std::exchange(Impl->bPresentationPending, false);
			const bool bRootPosition = std::exchange(Impl->bRootPositionPending, false);
			auto Positions = std::exchange(Impl->PendingPositions, {});
			FMaterialGraphChangeSet Changes;
			if (std::exchange(Impl->bGraphPending, false))
			{
				auto Current = Capture(Owner);
				Changes = Difference(Impl->Observed, Current);
				Impl->Observed = std::move(Current);
			}
			else if (bPresentation)
			{
				const auto* Material = Cast<DMaterial>(&Owner);
				auto Current = CaptureLayout(GetOwnerExpressions(Owner, Material), Material);
				auto& Observed = Impl->Observed.Graph.Layout;
				Changes = DifferenceLayout(Observed, Current);
				Observed = std::move(Current);
			}
			else Changes = UpdateObservedPositions(Owner, Impl->Observed.Graph.Layout, Positions, bRootPosition);
			if (!Changes.IsEmpty()) Impl->Changed.Broadcast(Changes);
		}
	}
	auto FMaterialGraphChangeSource::BeginBatch() -> void
	{
		check(IsInGameThread());
		if (!Impl) Impl = std::make_unique<FImpl>();
		++Impl->BatchDepth;
	}
	auto FMaterialGraphChangeSource::EndBatch(DObject& Owner) -> void
	{
		check(Impl && Impl->BatchDepth);
		if (--Impl->BatchDepth == 0 && Impl->bPending) Flush(Owner);
	}
	auto RefreshMaterialGraphObservers() -> void
	{
		check(IsInGameThread());
		const auto Owners = ObservedOwners;
		for (const auto& Entry : Owners)
			if (auto* Owner = Entry.Get()) GetMaterialGraphChangeSource(*Owner).Refresh(*Owner);
	}
	auto GetMaterialGraphChangeSource(DObject& Owner) -> FMaterialGraphChangeSource&
	{
		if (auto* Material = Cast<DMaterial>(&Owner)) return Material->GetGraphChanges();
		auto* Function = Cast<DMaterialFunction>(&Owner);
		check(Function);
		return Function->GetGraphChanges();
	}
	FScopedMaterialGraphChange::FScopedMaterialGraphChange(DObject& InOwner) : Owner(InOwner)
		{ GetMaterialGraphChangeSource(Owner).BeginBatch(); }
	FScopedMaterialGraphChange::~FScopedMaterialGraphChange()
		{ GetMaterialGraphChangeSource(Owner).EndBatch(Owner); }
}

#endif
