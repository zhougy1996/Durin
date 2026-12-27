#pragma once

#include "CoreMinimal.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Math/Vector.h"
#include "Graph/MaterialGraphInteraction.h"
#include "Graph/MaterialGraphSelectionManager.h"

#include "MaterialGraphOperations.h"
#include "MaterialGraph.h"

namespace Durin::MaterialEditor
{
	struct FMaterialGraphEditorServices
	{
		std::function<void(std::string)> ReportError = [](std::string) {};
		std::function<void(std::string_view)> OpenFunction;
	};

	// Owns one document's transient material graph viewport and interaction state.
	class FMaterialGraphCanvas
	{
	public:
		friend class MMaterialGraph;
		friend class FMaterialEditor;
		// One immutable document binding for the canvas lifetime; never rebound on tab activation.
		explicit FMaterialGraphCanvas(DMaterialGraph& Graph, FMaterialGraphEditorServices Services = {});
		MATERIALEDITOR_API ~FMaterialGraphCanvas();
		// Release shared clipboard object references before the object system shuts down.
		static auto ClearSharedClipboard() -> void;

		auto SelectAndFrame(const FGuid& NodeId) -> bool;
		auto SelectAndFrameDiagnostic(
			const FMaterialProgramDiagnostic& Diagnostic) -> bool;
		auto SetViewport(float InZoom, const FVector2f& InPan) -> void
		{
			Zoom = std::clamp(InZoom, 0.25f, 2.0f);
			Pan = InPan;
			DetailLevel = FMaterialGraphGeometry::SelectDetailLevel(
				Zoom, EMaterialGraphDetailLevel::Editing);
		}
		auto GetViewport() const -> std::pair<float, FVector2f> { return {Zoom, Pan}; }
		auto HasSelection() const -> bool { return !SelectionManager.IsEmpty(); }
		auto IsNodeSelected(const FGuid& NodeId) const -> bool { return SelectionManager.Contains(SelectionKey(NodeId)); }
		auto IsMaterialRootSelected() const -> bool { return SelectionManager.Contains(EMaterialGraphEndpoint::MaterialRoot); }
		auto GetSingleSelectedNode() const -> const DMaterialGraphNode* { return ResolveSingleSelectedNode(); }
		auto RestoreSelectionFrom(const FMaterialGraphCanvas& PreviousCanvas) -> void;

	private:
		uint64 Revision = 0;
		auto ReportError(std::string Message) const -> void;
		auto ConvertConstant(FGuid Id) -> void;
		auto CheckCommand(const FMaterialGraphCommandResult& Result) const -> bool;
		TStrongObjectPtr<DMaterialGraph> EditorGraph;
		const FMaterialGraphEditorServices Services;
		struct FVisualNode
		{
			const FMaterialGraphNodeView* View = nullptr;
			FVector2f GraphPosition{};
			FVector2f GraphSize{};
			bool bCanExpand = false;
			std::vector<size_t> InputOrdinals;
			std::vector<size_t> OutputOrdinals;
			// Screen geometry is projected from the graph geometry for drawing and hit testing.
			FVector2f Minimum{};
			FVector2f Maximum{};
			FVector2f OutputPin{};
			std::vector<FVector2f> OutputPins;
			std::vector<FVector2f> InputPins;
			auto OutputIndex(const FMaterialProgramLink& Link) const -> size_t
			{
				for (size_t Index = 0; Index < OutputOrdinals.size(); ++Index)
					if (View->Outputs[OutputOrdinals[Index]].PortId == Link.SourceOutputId
						&& View->Outputs[OutputOrdinals[Index]].OutputIndex == Link.SourceOutputIndex) return Index;
				return 0;
			}
			auto OutputPosition(const FMaterialProgramLink& Link) const -> FVector2f
			{
				return OutputPins.empty() ? OutputPin : OutputPins[OutputIndex(Link)];
			}
		};

		struct FVisualGraph
		{
			std::vector<FVisualNode> Nodes;
			std::unordered_map<FGuid, size_t> Indices;
		};
		struct FPointerHit
		{
			const FVisualNode* Node = nullptr;
			const FVisualNode* InputNode = nullptr;
			const FVisualNode* OutputNode = nullptr;
			uint32 InputIndex = 0;
			size_t OutputIndex = 0;
			bool bPinExpansion = false;
		};

		auto GraphToScreen(const FVector2f& GraphPosition, const FVector2f& CanvasMinimum) const -> FVector2f;
		auto ScreenToGraph(const FVector2f& ScreenPosition, const FVector2f& CanvasMinimum) const -> FVector2f;
		auto HitTest(const FVisualGraph& VisualGraph, const FVector2f& Minimum,
			const FVector2f& Maximum, const FVector2f& Mouse) const -> FPointerHit;

		struct FIdleInteraction {};
		struct FMovingInteraction
		{
			FVector2f StartMouse{};
			uint64 SemanticRevision = 0;
			std::vector<FMaterialGraphNodePosition> StartPositions;
			std::vector<FMaterialGraphNodePosition> Draft;
		};
		struct FPinHandle
		{
			TWeakObjectPtr<DMaterialGraphNode> Node;
			FGuid PinId;
			explicit FPinHandle(const FMaterialGraphPin& Pin) : Node(Pin.GetOwningNode()), PinId(Pin.GetId()) {}
			auto Resolve(const DMaterialGraph& Graph) const -> const FMaterialGraphPin*
			{
				const auto* Owner = Node.Get();
				return Owner && Graph.FindNode(Owner->GetView().Node.Id) == Owner ? Owner->FindPinById(PinId) : nullptr;
			}
			auto operator==(const FPinHandle& Other) const -> bool { return PinId == Other.PinId && Node.Get() == Other.Node.Get(); }
		};
		struct FLinkingInteraction { FPinHandle Source; };
		struct FReconnectingInputInteraction
		{
			FPinHandle Destination;
		};

		struct FMarqueeInteraction { FVector2f Start{}; };
		using FInteraction = std::variant<
			FIdleInteraction,
			FMovingInteraction,
			FLinkingInteraction,
			FReconnectingInputInteraction,
			FMarqueeInteraction>;

		auto UpdateGraphGeometry() -> FVisualGraph&;
		auto ProjectGraphGeometry(FVisualGraph& Graph, const FVector2f& CanvasMinimum) const -> void;
		enum class EFrameScope { All, Selection };
		auto GetSelectedProgramNodes() const -> std::vector<FGuid>;
		auto ReplaceNodeSelection(std::span<const FGuid> NodeIds) -> void;
		auto FrameNodes(const FVector2f& CanvasSize, EFrameScope Scope) -> void;
		auto CopyNodes(std::span<const FGuid> NodeIds) -> void;
		auto CutNodes(std::span<const FGuid> NodeIds) -> void;
		auto DuplicateNodes(std::span<const FGuid> NodeIds) -> void;
		auto PasteNodes(const FVector2f& GraphPosition) -> void;
		auto RemoveNodes(std::span<const FGuid> NodeIds) -> void;
		auto RememberCreation(const FMaterialGraphCreationAction& Node) -> void;
		auto HasClipboard() const -> bool;
		auto ResetInteraction() -> void;
		auto ToggleNodePins(const FGuid& NodeId) -> void;
		auto ValidateInteraction() -> void;
		auto ResolveSingleSelectedNode() const -> DMaterialGraphNode*;

		FVector2f Pan{40.0f, 40.0f};
		float Zoom = 1.0f;
		FGuid OutputNodeId;
		auto SelectionKey(FGuid Id) const -> FMaterialGraphNodeAddress
		{
			if (OutputNodeId.IsValid() && Id == OutputNodeId) return EMaterialGraphEndpoint::MaterialRoot;
			return Id;
		}
		EMaterialGraphDetailLevel DetailLevel = EMaterialGraphDetailLevel::Editing;
		FGraphSelectionManager SelectionManager;
		std::optional<FMaterialGraphNodeAddress> PendingFrameTarget;
		std::vector<std::string> RecentCreationMenuEntries;
		FDelegateHandle GraphSynchronizedHandle;
		std::optional<FVector2f> LastPasteAnchor;
		uint32 RepeatedPasteCount = 0;
		FVisualGraph CachedVisualGraph;
		bool bVisualGraphTopologyStale = true;
		std::unordered_set<FGuid> ExpandedPinNodes;
		static auto IsCollapsibleInput(const FMaterialGraphPinView& Pin) -> bool;
		static auto IsCollapsibleOutput(const DMaterialGraphNode& Node, size_t Ordinal) -> bool;
		FInteraction Interaction = FIdleInteraction{};
	};
}
