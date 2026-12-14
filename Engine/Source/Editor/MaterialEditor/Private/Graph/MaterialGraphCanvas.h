#pragma once

#include "CoreMinimal.h"
#include "DObject/ObjectKey.h"
#include "Graph/MaterialGraphInteraction.h"
#include "Graph/MaterialEditorPreviewParameter.h"
#include "Graph/MaterialGraphSelectionManager.h"

#include "MaterialGraphOperations.h"
#include "MaterialGraph.h"
#include "MonaImGui.h"
#include "PropertyEditor/DetailPanel.h"
#include "PropertyEditor/PropertyEditSession.h"
#include "PropertyEditor/PropertyControlFrame.h"

namespace Durin
{
	class DTransactor;
	class DMaterialFunction;
	class DMaterialExpressionParameter;
}

namespace Durin::MaterialEditor
{
	struct FMaterialGraphEditorServices
	{
		std::function<void(std::string)> ReportError = [](std::string) {};
		std::function<void(std::string_view)> OpenFunction;
		std::function<void(uint64)> RootInputCommitted;
	};

	// Owns one document's transient material graph viewport and interaction state.
	class FMaterialGraphCanvas
	{
	public:
		// One immutable document binding for the canvas lifetime; never rebound on tab activation.
		explicit FMaterialGraphCanvas(DMaterialGraph& Graph, FMaterialGraphEditorServices Services = {});
		MATERIALEDITOR_API ~FMaterialGraphCanvas();
		// Release shared clipboard object references before the object system shuts down.
		static auto ClearSharedClipboard() -> void;

		auto Draw(
			DTransactor& Transactions,
			float Height) -> void;
		auto SelectAndFrame(const FGuid& NodeId) -> bool;
		auto DrawSelectionDetails() -> void;
		auto CommitPendingEdits() -> bool;
		auto DrawParameterValue(const FMaterialParameterDefinition& Parameter) -> void;
		enum class EParameterTextField { Name, DisplayName, Group, Binding };
		auto DrawParameterText(const char* Label, EParameterTextField Field, const FGuid& TargetId,
			std::string_view Value) -> void;
		auto ReplaceParameterDefinition(const DMaterialExpressionParameter& Expression,
			const FMaterialParameterDefinition& Definition) -> FMaterialGraphCommandResult;
		// Once per frame after drawing the graph's property controls.
		auto EndEditFrame() -> void;
		auto GetRootInputDraft() const -> const std::optional<std::pair<EMaterialProperty, FMaterialInputDefault>>&
		{
			return RootInputDraft;
		}
		auto SelectAndFrameDiagnostic(
			const FMaterialProgramDiagnostic& Diagnostic) -> bool;
		auto CancelPendingEdits() -> bool;
		// Sets detached viewport state for editor automation and rendered qualification.
		auto SetViewport(float InZoom, const ImVec2& InPan) -> void
		{
			Zoom = std::clamp(InZoom, 0.25f, 2.0f);
			Pan = InPan;
			DetailLevel = FMaterialGraphGeometry::SelectDetailLevel(
				Zoom, EMaterialGraphDetailLevel::Editing);
		}
		auto GetViewport() const -> std::pair<float, ImVec2> { return {Zoom, Pan}; }
		auto HasSelection() const -> bool { return !SelectionManager.IsEmpty(); }
		auto IsNodeSelected(const FGuid& NodeId) const -> bool { return SelectionManager.Contains(SelectionKey(NodeId)); }
		auto IsMaterialRootSelected() const -> bool { return SelectionManager.Contains(EMaterialGraphEndpoint::MaterialRoot); }
		auto GetSingleSelectedNode() const -> const DMaterialGraphNode* { return ResolveSingleSelectedNode(); }
		auto RestoreSelectionFrom(const FMaterialGraphCanvas& PreviousCanvas) -> void;
		auto GetSelectedSurfaceOutput() const
			-> std::optional<EMaterialProperty>
		{
			return SelectedSurfaceOutput;
		}

	private:
		auto CommitParameterValue(const FMaterialParameterDefinition& Parameter, const FMaterialParameterValue& Value) -> std::expected<void, std::string>;
		auto DrawParameterTexture(const FMaterialParameterDefinition& Parameter) -> bool;
		auto ApplyParameterFrame(std::string& Error) -> bool;
		auto CommitParameterEdit(std::string& Error) -> bool;
		auto CommitParameterText() -> bool;
		auto CommitNodeLiteral() -> bool;
		auto ApplyRootInputFrame() -> bool;
		auto FinishRootInputEdit(bool bCancel) -> bool;
		auto DrawRootInputValue(const FMaterialGraphPinView& Pin, uint64 Revision,
			FMaterialInputDefault Value, float Width) -> void;
		auto DrawNodeLiteral(const FMaterialGraphPin* Pin,
			EMaterialProgramValueType Type, const FMaterialProgramLiteral& Value) -> void;
		friend struct FMaterialGraphCanvasTestAccess;
		auto ReportError(std::string Message) const -> void;
		auto CheckCommand(const FMaterialGraphCommandResult& Result) const -> bool;
		TStrongObjectPtr<DMaterialGraph> EditorGraph;
		const FMaterialGraphEditorServices Services;
		struct FVisualNode
		{
			const FMaterialGraphNodeView* View = nullptr;
			ImVec2 GraphPosition{};
			ImVec2 GraphSize{};
			bool bCanExpand = false;
			std::vector<size_t> InputOrdinals;
			std::vector<size_t> OutputOrdinals;
			// Screen geometry is projected from the graph geometry for drawing and hit testing.
			ImVec2 Minimum{};
			ImVec2 Maximum{};
			ImVec2 OutputPin{};
			std::vector<ImVec2> OutputPins;
			std::vector<ImVec2> InputPins;
			auto OutputIndex(const FMaterialProgramLink& Link) const -> size_t
			{
				for (size_t Index = 0; Index < OutputOrdinals.size(); ++Index)
					if (View->Outputs[OutputOrdinals[Index]].PortId == Link.SourceOutputId
						&& View->Outputs[OutputOrdinals[Index]].OutputIndex == Link.SourceOutputIndex) return Index;
				return 0;
			}
			auto OutputPosition(const FMaterialProgramLink& Link) const -> ImVec2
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

		auto GraphToScreen(const ImVec2& GraphPosition, const ImVec2& CanvasMinimum) const -> ImVec2;
		auto ScreenToGraph(const ImVec2& ScreenPosition, const ImVec2& CanvasMinimum) const -> ImVec2;
		auto HandleViewportInput(const ImVec2& CanvasMinimum, const ImVec2& Mouse, bool bHovered) -> void;
		auto HitTest(const FVisualGraph& VisualGraph, const ImVec2& Minimum,
			const ImVec2& Maximum, const ImVec2& Mouse) const -> FPointerHit;
		auto HandlePointerInput(DObject& Owner, DTransactor& Transactions,
			const FVisualGraph& VisualGraph, const FPointerHit& Hit,
			const ImVec2& Minimum, const ImVec2& Maximum, const ImVec2& Size,
			const ImVec2& Mouse, bool bPointerAvailable) -> void;
		struct FTexturePreviewState;
		auto UpdateTexturePreviews(DMaterial& Material) -> void;
		auto DrawTexturePreview(const FGuid& NodeId, const ImVec2& Position, float Size) -> void;
		auto AcceptTextureDrop(DMaterial& Material, DTransactor& Transactions,
			const ImVec2& CanvasMinimum) -> void;

		struct FIdleInteraction {};
		struct FMovingInteraction
		{
			ImVec2 StartMouse{};
			FObjectKey Transactor;
			uint64 SemanticRevision = 0;
			bool bReleased = false;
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

		struct FMarqueeInteraction { ImVec2 Start{}; };
		struct FNodeCreationMenuInteraction
		{
			std::optional<FPinHandle> Source;
			ImVec2 GraphPosition{};
			bool bOpenRequested = true;
			int32 Selection = 0;
			std::array<char, 96> Search{};
			std::array<char, 96> ParameterFilter{};
		};
		struct FContextMenuInteraction
		{
			FGuid ContextNode;
			std::optional<FPinHandle> InputPin;
		};
		using FInteraction = std::variant<
			FIdleInteraction,
			FMovingInteraction,
			FLinkingInteraction,
			FReconnectingInputInteraction,
			FMarqueeInteraction,
			FNodeCreationMenuInteraction,
			FContextMenuInteraction>;

		auto UpdateGraphGeometry() -> FVisualGraph&;
		auto ProjectGraphGeometry(FVisualGraph& Graph, const ImVec2& CanvasMinimum) const -> void;
		enum class EFrameScope { All, Selection };
		auto GetSelectedProgramNodes() const -> std::vector<FGuid>;
		auto ReplaceNodeSelection(std::span<const FGuid> NodeIds) -> void;
		auto FrameNodes(const ImVec2& CanvasSize, EFrameScope Scope) -> void;
		auto DrawLinks(const FVisualGraph& VisualGraph,
			const ImVec2& CanvasMinimum, const ImVec2& CanvasMaximum,
			ImDrawList& DrawList) const -> void;
		auto HandleKeyboardInput(const ImVec2& CanvasMinimum, const ImVec2& CanvasSize,
			const ImVec2& Mouse, bool bInputAvailable) -> void;
		auto CopyNodes(std::span<const FGuid> NodeIds) -> void;
		auto CutNodes(std::span<const FGuid> NodeIds) -> void;
		auto DuplicateNodes(std::span<const FGuid> NodeIds) -> void;
		auto PasteNodes(const ImVec2& GraphPosition) -> void;
		auto RemoveNodes(std::span<const FGuid> NodeIds) -> void;
		auto DrawContextMenu(DObject& Owner) -> void;
		auto RememberCreation(const FMaterialGraphCreationAction& Node) -> void;
		auto HasClipboard() const -> bool;
		auto DrawCreationMenu() -> void;
		auto ResetInteraction() -> void;
		auto ToggleNodePins(const FGuid& NodeId) -> void;
		auto ValidateInteraction() -> void;
		auto ResolveSingleSelectedNode() const -> DMaterialGraphNode*;
		auto DrawFunctionPortDetails(DMaterialGraphNode& Node, DMaterialFunction& Function,
			const FMaterialFunctionPort& Port, bool bOutput) -> void;
		auto CommitFunctionPortEdit() -> bool;
		auto HandleCreationShortcut(const ImVec2& Position) -> bool;
		auto DrawNodeHeading(const FVisualNode& Visual, ImDrawList& DrawList,
			const DMaterial* Material = nullptr) const -> void;

		ImVec2 Pan{40.0f, 40.0f};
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
		std::optional<FMaterialProgramDiagnostic> SelectedDiagnostic;
		std::optional<EMaterialProperty> SelectedSurfaceOutput;
		std::vector<std::string> RecentCreationMenuEntries;
		FDelegateHandle GraphSynchronizedHandle;
		std::optional<ImVec2> LastPasteAnchor;
		uint32 RepeatedPasteCount = 0;
		bool bCreationMenuResultsDirty = true;
		std::string CachedCreationMenuQuery;
		std::optional<EMaterialProgramValueType> CachedCreationMenuSourceType;
		std::vector<FMaterialGraphCreationAction> CachedCreationActions;
		std::vector<size_t> CachedCreationMenuResults;
		size_t CachedCreationMenuRecentCount = 0;
		std::vector<FMaterialGraphCatalogEntry> Catalog;
		FVisualGraph CachedVisualGraph;
		std::shared_ptr<FTexturePreviewState> TexturePreviews;
		bool bVisualGraphTopologyStale = true;
		std::unordered_set<FGuid> ExpandedPinNodes;
		static auto IsCollapsibleInput(const FMaterialGraphPinView& Pin) -> bool;
		static auto IsCollapsibleOutput(const DMaterialGraphNode& Node, size_t Ordinal) -> bool;
		std::array<char, 129> PromotionNameDraft{};
		std::array<char, 256> NodeTextureSearch{};
		FInteraction Interaction = FIdleInteraction{};
		FMaterialEditorPreviewParameters PreviewParameters;
		struct FParameterWidget
		{
			std::shared_ptr<PropertyEditor::IPropertyHandle> Handle;
			bool bPreview = false;
		};
		using FParameterInput = std::variant<float, FVector4>;
		PropertyEditor::TPropertyControlFrame<ImGuiID, FParameterWidget, FParameterInput> ParameterFrame;
		PropertyEditor::FPropertyEditSession ParameterSession;
		struct FParameterTextDraft
		{
			EParameterTextField Field;
			FGuid TargetId;
			std::string Original;
			std::string Text;
			int ActiveFrame = -1;
		};
		std::optional<FParameterTextDraft> ParameterTextDraft;
		struct FNodeLiteralDraft
		{
			FPinHandle Pin;
			FMaterialInputDefault Value;
			uint64 Revision = 0;
			int ActiveFrame = -1;
		};
		std::optional<FNodeLiteralDraft> NodeLiteralDraft;
		std::unique_ptr<IDetailsView> ExpressionDetails = CreateDetailView();
		int ExpressionDetailsFrame = -1;
		struct FFunctionPortControlEdit
		{
			FGuid NodeId;
			FMaterialFunctionPort Baseline;
			FMaterialFunctionPort Value;
			int ActiveFrame = -1;
		};
		std::optional<FFunctionPortControlEdit> FunctionPortControlEdit;
		using FRootInputControlId = std::pair<EMaterialProperty, ImGuiID>;
		PropertyEditor::TPropertyControlFrame<FRootInputControlId, uint64, FMaterialInputDefault> RootInputFrame;
		std::optional<std::pair<EMaterialProperty, FMaterialInputDefault>> RootInputDraft;
		uint64 RootInputRevision = 0;
	};
}
