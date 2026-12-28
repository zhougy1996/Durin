#include "MaterialGraph.h"
#include "DObject/Package.h"
#include "MaterialExpressionParameters.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/Material.h"
#include "MaterialGraphEditInternals.h"
#include "MaterialGraphCommands.h"
#include "Materials/MaterialExpressionInputs.h"

namespace Durin::MaterialEditor
{
	using namespace GraphEditInternals;

	auto DMaterialGraph::CopySelection(std::span<const FGuid> NodeIds) const
		-> std::optional<FMaterialGraphClipboardPayload>
	{
		if (!Owner.IsValid()) return std::nullopt;
		const auto* Material = Cast<DMaterial>(Owner.Get());
		const auto& Expressions = FMaterialExpressionEditing::GetExpressions(*Owner.Get());
		const auto& Presentation = Material ? Material->GetMaterialGraphPresentation().Nodes
			: Cast<DMaterialFunction>(Owner.Get())->GetFunctionPresentation().Nodes;
		if (NodeIds.empty() || NodeIds.size() > MaterialProgramMaxNodeCount + (Material ? 1u : 0u))
			return std::nullopt;
		std::unordered_set<FGuid> Selected(NodeIds.begin(), NodeIds.end());
		if (Selected.size() != NodeIds.size()) return std::nullopt;
		if (Material) Selected.erase(RootViewId);
		if (Selected.empty()) return std::nullopt;
		std::unordered_map<FGuid, FMaterialGraphNodePresentation> Positions;
		for (const auto& Position : Presentation) Positions.emplace(Position.NodeId, Position);
		int32 MinimumX = MaterialGraphPresentationCoordinateLimit, MinimumY = MaterialGraphPresentationCoordinateLimit;
		for (const auto& Id : Selected)
		{
			if (std::ranges::none_of(Expressions, [&](const auto& Expression) { return Expression->Id == Id; }))
				return std::nullopt;
			const auto It = Positions.find(Id);
			if (It == Positions.end()) return std::nullopt;
			MinimumX = std::min(MinimumX, It->second.X); MinimumY = std::min(MinimumY, It->second.Y);
		}
		std::vector<FGuid> Ordered(Selected.begin(), Selected.end());
		std::ranges::sort(Ordered);
		FMaterialGraphClipboardPayload Payload;
		Payload.SourceRoot = Owner.Get();
		std::unordered_map<DMaterialExpression*, DMaterialExpression*> CopiedExpressions;
		for (const auto& Id : Ordered)
		{
			const auto It = std::ranges::find(Expressions, Id, [](const auto& Expression) { return Expression->Id; });
			const auto& Position = Positions.at(Id);
			const auto Duplicated = DuplicateObject(It->Get(), GetTransientPackage(), NAME_None);
			if (!Duplicated) return std::nullopt;
			auto* Copy = *Duplicated;
			CopiedExpressions.emplace(It->Get(), Copy);
			Payload.Nodes.push_back({TStrongObjectPtr<DMaterialExpression>(Copy), Position.DisplayName, Position.X - MinimumX, Position.Y - MinimumY});
		}
		for (const auto& Node : Payload.Nodes)
			VisitStoredMaterialInputs(*Node.Expression, [&](FMaterialExpressionInput& Input) {
				const auto It = CopiedExpressions.find(Input.Expression.Get());
				if (It != CopiedExpressions.end()) Input.Expression = It->second;
			});
		if (Material)
		{
			const auto& Surface = *Material->GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes);
			if (const auto It = CopiedExpressions.find(Surface.Expression.Get()); It != CopiedExpressions.end())
				Payload.AggregateSurface.Connect(Surface.OutputIndex, It->second);
		}
		return Payload;
	}

	auto DMaterialGraph::CanPaste(const FMaterialGraphClipboardPayload& Payload) const -> bool
	{
		if (!Owner.IsValid() || Payload.Nodes.empty() || Payload.Nodes.size() > MaterialProgramMaxNodeCount) return false;
		if (FMaterialExpressionEditing::GetExpressions(*Owner.Get()).size() + Payload.Nodes.size() > MaterialProgramMaxNodeCount)
			return false;
		return std::ranges::all_of(Payload.Nodes, [&](const auto& Node) {
			return Node.Expression.IsValid() && Node.Expression->IsAllowedIn(Owner.Get());
		});
	}

	auto DMaterialGraph::Paste(const FMaterialGraphClipboardPayload& Payload,
		int32 X, int32 Y, bool bShouldTransact) -> std::vector<FGuid>
	{
		if (!CanApplyEditorEdit() || !CanPaste(Payload)) return {};
		FMaterialExpressionCollection Candidate{FMaterialExpressionEditing::GetExpressions(*Owner.Get())};
		const bool bSameRoot = Payload.SourceRoot.Get() == Owner.Get();
		std::unordered_set<FGuid> ClipboardIds;
		std::unordered_set<DMaterialExpression*> ExternalSources;
		std::unordered_set<FGuid> UsedIds;
		for (const auto& Expression : Candidate.Expressions)
		{
			if (bSameRoot) ExternalSources.insert(Expression.Get());
			UsedIds.insert(Expression->Id);
			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get())) UsedIds.insert(Parameter->Metadata.Id);
		}
		std::vector<FMaterialParameterDefinition> Definitions;
		for (const auto& Node : Payload.Nodes)
		{
			if (!Node.Expression || !Node.Expression->Id.IsValid() || !ClipboardIds.insert(Node.Expression->Id).second)
				return {};
			if (Node.RelativeX < 0 || Node.RelativeY < 0 || Node.RelativeX > MaterialGraphPresentationCoordinateLimit * 2
				|| Node.RelativeY > MaterialGraphPresentationCoordinateLimit * 2)
				return {};
			if (const auto* Parameter = Cast<DMaterialExpressionParameter>(Node.Expression.Get()))
			{
				const auto Definition = Parameter->GetParameterDefinition();
				const auto Existing = std::ranges::find(Definitions, Definition.Id, &FMaterialParameterDefinition::Id);
				if (Existing == Definitions.end()) Definitions.push_back(Definition);
				else if (*Existing != Definition) return {};
			}
		}
		const auto Validation = ValidateMaterialParameterDefinitions(Definitions);
		if (!Validation) return {};
		if (!GetSchema().CanOwnParameters() && !Definitions.empty()) return {};
		std::unordered_map<FGuid, FMaterialFunctionPort> PortRemap;
		for (bool bOutput : {false, true})
		{
			const auto GetPort = [bOutput](DMaterialExpression* Expression) -> const FMaterialFunctionPort* {
				if (bOutput)
				{
					const auto* Terminal = Cast<DMaterialExpressionFunctionOutput>(Expression);
					return Terminal ? &Terminal->Port : nullptr;
				}
				const auto* Terminal = Cast<DMaterialExpressionFunctionInput>(Expression);
				return Terminal ? &Terminal->Port : nullptr;
			};
			std::unordered_set<std::string> Names;
			for (const auto& Expression : Candidate.Expressions)
				if (const auto* Port = GetPort(Expression.Get())) Names.insert(Port->Name);
			for (const auto& Node : Payload.Nodes)
			{
				const auto* Source = GetPort(Node.Expression.Get());
				if (!Source) continue;
				auto Port = *Source;
				const auto OldId = Port.Id;
				if (!OldId.IsValid() || PortRemap.contains(OldId)) return {};
				Port.Id = FGuid::NewGuid();
				const auto BaseName = Port.Name;
				for (uint32 Suffix = 2; Names.contains(Port.Name); ++Suffix) Port.Name = std::format("{} {}", BaseName, Suffix);
				Names.insert(Port.Name);
				PortRemap.emplace(OldId, std::move(Port));
			}
		}
		for (auto& [OldId, Port] : PortRemap)
			if (Port.Default.Kind == EMaterialFunctionDefaultKind::Input)
			{
				if (const auto It = PortRemap.find(Port.Default.InputId); It != PortRemap.end()) Port.Default.InputId = It->second.Id;
				else if (!bSameRoot) return {};
			}
		std::unordered_map<DMaterialExpression*, DMaterialExpression*> Copies;
		UsedIds.insert(ClipboardIds.begin(), ClipboardIds.end());
		std::vector<FGuid> Generated;
		for (const auto& Entry : Payload.Nodes)
		{
			const auto Duplicated = DuplicateObject(Entry.Expression.Get(), GetTransientPackage(), NAME_None);
			if (!Duplicated) return {};
			TStrongObjectPtr<DMaterialExpression> Expression(*Duplicated);
			do Expression->Id = FGuid::NewGuid(); while (!UsedIds.insert(Expression->Id).second);
			if (auto* Input = Cast<DMaterialExpressionFunctionInput>(Expression.Get())) Input->Port = PortRemap.at(Input->Port.Id);
			if (auto* Output = Cast<DMaterialExpressionFunctionOutput>(Expression.Get())) Output->Port = PortRemap.at(Output->Port.Id);
			if (auto* Parameter = Cast<DMaterialExpressionParameter>(Expression.Get()))
			{
				Parameter->Metadata.Id = FGuid::NewGuid();
				if (!ResolveParameterExpression(*Owner.Get(), Candidate.Expressions, *Parameter)) return {};
			}
			Copies.emplace(Entry.Expression.Get(), Expression.Get());
			const int64 PositionX = static_cast<int64>(X) + Entry.RelativeX, PositionY = static_cast<int64>(Y) + Entry.RelativeY;
			if (PositionX < -MaterialGraphPresentationCoordinateLimit || PositionX > MaterialGraphPresentationCoordinateLimit
				|| PositionY < -MaterialGraphPresentationCoordinateLimit || PositionY > MaterialGraphPresentationCoordinateLimit)
				return {};
			Generated.push_back(Expression->Id);
			SetNodeLayout(*Expression, static_cast<int32>(PositionX), static_cast<int32>(PositionY), Entry.DisplayName);
			Candidate.Expressions.emplace_back(Expression.Get());
		}
		for (const auto& [SourceExpression, Copy] : Copies)
		{
			bool Valid = true;
			VisitStoredMaterialInputs(*Copy, [&](FMaterialExpressionInput& Input) {
				if (!Input.IsConnected()) return;
				auto* Source = Input.Expression.Get();
				if (const auto It = Copies.find(Source); It != Copies.end()) Input.Expression = It->second;
				else if (!ExternalSources.contains(Source)) Valid = false;
			});
			if (!Valid) return {};
		}
		std::optional<FMaterialRootInputs> Root;
		if (Payload.AggregateSurface.IsConnected())
		{
			const auto Source = Copies.find(Payload.AggregateSurface.Expression.Get());
			if (Source == Copies.end()) return {};
			if (const auto* Material = Cast<DMaterial>(Owner.Get()))
			{
				Root = Material->CaptureRootInputs();
				Root->Attributes.Connect(Payload.AggregateSurface.OutputIndex, Source->second);
			}
		}
		auto Result = CommitGraphEdit(*Owner.Get(), bShouldTransact, "Paste Graph Nodes", Candidate, Root ? &*Root : nullptr);
		if (!Result) return {};
		return Generated;
	}

	auto DMaterialGraph::DuplicateNodes(std::span<const FGuid> NodeIds,
		int32 OffsetX, int32 OffsetY, bool bShouldTransact) -> std::vector<FGuid>
	{
		if (!CanApplyEditorEdit()) return {};
		auto Payload = CopySelection(NodeIds);
		if (!Payload) return {};
		const auto* Material = Cast<DMaterial>(Owner.Get());
		const auto& Presentation = Material ? Material->GetMaterialGraphPresentation().Nodes
			: Cast<DMaterialFunction>(Owner.Get())->GetFunctionPresentation().Nodes;
		int32 MinimumX = MaterialGraphPresentationCoordinateLimit;
		int32 MinimumY = MaterialGraphPresentationCoordinateLimit;
		std::unordered_set<FGuid> Selected;
		for (const auto& Entry : Payload->Nodes) Selected.insert(Entry.Expression->Id);
		for (const FMaterialGraphNodePresentation& Position : Presentation)
			if (Selected.contains(Position.NodeId))
			{
				MinimumX = std::min(MinimumX, Position.X);
				MinimumY = std::min(MinimumY, Position.Y);
			}
		const int64 AnchorX = static_cast<int64>(MinimumX) + OffsetX;
		const int64 AnchorY = static_cast<int64>(MinimumY) + OffsetY;
		if (AnchorX < -MaterialGraphPresentationCoordinateLimit
			|| AnchorX > MaterialGraphPresentationCoordinateLimit
			|| AnchorY < -MaterialGraphPresentationCoordinateLimit
			|| AnchorY > MaterialGraphPresentationCoordinateLimit)
			return {};
		return Paste(*Payload, static_cast<int32>(AnchorX), static_cast<int32>(AnchorY), bShouldTransact);
	}

	auto DMaterialGraph::CutSelection(std::span<const FGuid> NodeIds, bool bShouldTransact)
		-> std::optional<FMaterialGraphClipboardPayload>
	{
		if (!CanApplyEditorEdit()) return std::nullopt;
		auto Payload = CopySelection(NodeIds);
		if (!Payload || !RemoveNodes(NodeIds, bShouldTransact).DidChange()) return std::nullopt;
		return Payload;
	}
}
