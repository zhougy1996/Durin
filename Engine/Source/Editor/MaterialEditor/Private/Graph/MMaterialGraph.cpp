#include "Graph/MMaterialGraph.h"
#include "Rendering/MonaDrawContext.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "MaterialGraphSchema.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialGraphEditorCommands.h"
#include "Asset/MAssetDragDrop.h"
#include "Asset/Load.h"
#include "Texture/Texture2D.h"
#include "Rendering/StaticTextureDisplaySource.h"
#include "Widgets/MControls.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		class MActionSearch final : public MTextEntry
		{
		public:
			MActionSearch() : MTextEntry("", {}) {}
			std::vector<FMaterialGraphCreationAction> Actions;
			std::vector<std::string> Recent;
			std::function<void(size_t)> Choose;
			std::shared_ptr<MSizeBox> Results = std::make_shared<MSizeBox>();

			auto Filter(std::string_view Query) -> void
			{
				Matches.clear();
				Selected = 0;
				List = std::make_shared<MScrollBox>();
				size_t RecentCount = 0, ListIndex = 0;
				for (size_t I : RankCreationActions(Actions, Query, Recent, RecentCount))
				{
					if (RecentCount && (Matches.empty() || Matches.size() == RecentCount))
					{
						List->AddChild(std::make_shared<MLabel>(Matches.empty() ? "Recently used" : "All other actions"));
						++ListIndex;
					}
					const auto& A = Actions[I];
					auto Row = MNew<MButton>({.Caption = Caption(I, Matches.empty()), .OnClick = [Select = Choose, I] { Select(I); }});
					Row->SetToolTipText(A.Description);
					Matches.push_back({I, Row, ListIndex++});
					List->AddChild(Row);
				}
				if (Matches.empty()) List->AddChild(std::make_shared<MLabel>("No compatible matches"));
				Results->SetContent(List);
			}

		private:
			auto Caption(size_t I, bool Highlight) const -> std::string
			{
				return (Highlight ? "> " : "  ") + Actions[I].Name + "    " + Actions[I].Category;
			}
			auto AcceptText(const std::string& Text, EMonaTextCommit) -> bool override { SetText(Text); return true; }
			auto OnInput(const FMonaInput& Event) -> FMonaReply override
			{
				if (Event.IsCancel()) return {};
				if (Event.IsSubmit())
				{
					if (!Matches.empty()) Choose(Matches[Selected].Index);
					return {true};
				}
				if (Event.Type == EMonaInput::KeyDown && (Event.Key == EKey::Up || Event.Key == EKey::Down))
				{
					if (Matches.empty()) return {true};
					auto Mark = [&](bool Highlight) {
						Matches[Selected].Row->SetText(Caption(Matches[Selected].Index, Highlight));
					};
					Mark(false);
					if (Event.Key == EKey::Down && Selected + 1 < Matches.size()) ++Selected;
					if (Event.Key == EKey::Up && Selected) --Selected;
					Mark(true);
					List->RevealRow(Matches[Selected].ListIndex);
					return {true};
				}
				if (Event.Type == EMonaInput::FocusReceived || Event.Type == EMonaInput::Down
					|| Event.Type == EMonaInput::Character || Event.Type == EMonaInput::KeyDown) BeginText(GetText(), false);
				const std::string Before(GetDraft());
				auto Reply = MTextEntry::OnInput(Event);
				if (IsEditingText() && Before != GetDraft()) Filter(GetDraft());
				return Reply;
			}
			std::shared_ptr<MScrollBox> List;
			struct FMatch { size_t Index; std::shared_ptr<MButton> Row; size_t ListIndex; };
			std::vector<FMatch> Matches;
			size_t Selected = 0;
		};

		auto Rect(FVector2f A, FVector2f B) -> FMonaRect
		{
			return {{std::min(A.x, B.x), std::min(A.y, B.y)}, {std::max(A.x, B.x), std::max(A.y, B.y)}};
		}
	}

	auto MMaterialGraph::RefreshPreviews() -> void
	{
		std::erase_if(Previews, [&](const auto& Pair) { return !VisibleTextures.contains(Pair.first); });
		for (const auto& Path : VisibleTextures)
		{
			auto [It, Added] = Previews.try_emplace(Path);
			auto& Preview = It->second;
			if (Added || (!Preview.Thumbnail && Preview.CatalogRevision != GetAssetCatalogRevision()))
			{
				auto Record = FindAssetExact(Path);
				Preview.CatalogRevision = Record.Revision;
				if (Record) Preview.Thumbnail.emplace(std::move(*Record.Asset));
			}
			if (!Preview.Thumbnail) continue;
			const auto View = Preview.Thumbnail->AccessTexture();
			auto* Texture = View.State == EAssetThumbnailState::Ready ? View.Texture : nullptr;
			if (FStaticTextureDisplaySource::Update(Preview.Image, Texture)) Repaint();
		}
	}

	auto MMaterialGraph::Refresh() -> void
	{
		auto C = Canvas.lock();
		if (!C) return;
		if (C->PendingFrameTarget && GetArrangedGeometry().GetLocalSize().x > 0)
		{
			C->PendingFrameTarget.reset();
			Frame();
		}
		RefreshPreviews();
		if (Revision != C->Revision)
		{
			if (Menu && !Menu->IsCollapsed()) Menu->Close();
			Revision = C->Revision;
			C->ResetInteraction();
			Repaint();
		}
	}

	auto MMaterialGraph::Frame(bool Selection) -> void
	{
		if (auto C = Canvas.lock())
		{
			C->FrameNodes(GetArrangedGeometry().GetLocalSize(), Selection && C->HasSelection() ? FCanvas::EFrameScope::Selection : FCanvas::EFrameScope::All);
			Repaint();
		}
	}

	auto MMaterialGraph::WithMenu(std::shared_ptr<const FMaterialGraphCommands> InCommands,
		std::weak_ptr<const FUICommandList> Parent) -> std::shared_ptr<MWidget>
	{
		Commands = std::move(InCommands);
		Actions = Commands->Bind(std::static_pointer_cast<MMaterialGraph>(shared_from_this()), std::move(Parent));
		auto Overlay = std::make_shared<MOverlay>();
		Overlay->AddChild(shared_from_this(), 0);
		Menu = std::make_shared<MModalLayer>();
		Overlay->AddChild(Menu, 1);
		return Overlay;
	}

	auto MMaterialGraph::OpenPalette() -> void
	{
		auto C = Canvas.lock();
		if (!C || ReadOnly) return;
		const auto& Geometry = GetArrangedGeometry();
		const auto Center = Geometry.GetLocalSize() * .5f;
		Pointer = Center;
		OpenMenu(Geometry.LocalToSurface(Center), C->ScreenToGraph(Center, {}), nullptr, true);
	}

	auto MMaterialGraph::OpenMenu(FVector2f Anchor, FVector2f Position, const FMaterialGraphPin* Pin, bool Create) -> void
	{
		auto C = Canvas.lock();
		if (!C || !Menu || (Create && ReadOnly)) return;
		auto& Graph = *C->EditorGraph;
		Revision = C->Revision;
		std::optional<FCanvas::FPinHandle> Handle;
		if (Pin) Handle.emplace(*Pin);
		auto Run = [Weak = std::weak_ptr(std::static_pointer_cast<MMaterialGraph>(shared_from_this())),
			Handle, Version = C->Revision, Selection = std::make_shared<const FGraphSelectionManager>(C->SelectionManager)](auto Command) {
			auto View = Weak.lock();
			if (!View || View->Menu->IsCollapsed()) return;
			View->Menu->Close();
			auto Current = View->Canvas.lock();
			if (!Current || Current->Revision != Version || Current->SelectionManager != *Selection) return;
			auto* Live = Handle ? Handle->Resolve(*Current->EditorGraph) : nullptr;
			if (Handle && !Live) return;
			Command(*Current, Live);
			View->Repaint();
		};
		auto Box = std::make_shared<MVerticalBox>();
		std::shared_ptr<MWidget> Focus;
		auto Button = [&](std::string Label, auto Command) {
			auto Row = MNew<MButton>({.Caption = Label, .OnClick = [Run, Command] { Run(Command); }});
			if (!Focus) Focus = Row;
			Box->AddChild(Row);
		};
		auto CommandButton = [&](const std::shared_ptr<const FUICommandInfo>& Command) {
			if (!Actions->CanExecuteAction(Command)) return;
			Button(Command->GetLabel(), [List = Actions, Command](FCanvas&, auto*) {
				List->TryExecuteAction(Command);
			});
		};
		if (Create)
		{
			auto Search = std::make_shared<MActionSearch>();
			Search->Recent = C->RecentCreationMenuEntries;
			Search->Actions = Graph.GetSchema().GetGraphContextActions(Graph, Pin);
			Search->Choose = [Run, Position, Weak = std::weak_ptr(Search)](size_t I) {
				if (auto Field = Weak.lock()) Run([&](FCanvas& Canvas, const FMaterialGraphPin* From) {
					Canvas.CreateNode(Field->Actions[I], Position, From);
				});
			};
			Search->Filter({});
			Focus = Search;
			Box->AddChild(std::make_shared<MLabel>(Pin ? "Find a compatible node" : "Find a node"));
			Box->AddChild(Search);
			if (!Pin) CommandButton(Commands->Paste);
			Box->AddChild(Search->Results, FMonaBoxSize::Fill());
		}
		else
		{
			if (!ReadOnly)
				for (auto& Action : Graph.GetSchema().GetContextMenuActions(Graph, C->ResolveSingleSelectedNode(), Pin))
					Button(Action.Label, [Execute = std::move(Action.Execute)](FCanvas& Canvas, auto* Live) {
						Canvas.CheckCommand(Execute(*Canvas.EditorGraph, Live));
					});
			CommandButton(Commands->Copy);
			CommandButton(Commands->Duplicate);
			CommandButton(Commands->Cut);
			CommandButton(Commands->Delete);
			CommandButton(Commands->Frame);
		}
		auto Size = std::make_shared<MSizeBox>();
		Size->SetConstraints({.Override = Create ? 380.f : 220.f}, {.Override = Create ? std::optional(360.f) : std::nullopt});
		Size->SetContent(Box);
		Menu->Open(Size, Focus, shared_from_this(), shared_from_this(), Anchor);
	}

	auto MMaterialGraph::OnDragOver(const FMonaDragDropEvent& Event) -> bool
	{
		auto Asset = Event.GetOperationAs<FAssetDragDropOp>();
		return !ReadOnly && !Canvas.expired() && Asset && Asset->IsCurrent();
	}

	auto MMaterialGraph::OnDrop(const FMonaDragDropEvent& Event) -> bool
	{
		if (!OnDragOver(Event)) return false;
		auto C = Canvas.lock();
		if (!C) return false;
		auto Op = Event.GetOperationAs<FAssetDragDropOp>();
		const auto Position = C->ScreenToGraph(Event.Pointer.Geometry.SurfaceToLocal(Event.Pointer.Position), {});
		auto* Asset = LoadObject<DObject>(Op->Path);
		if (!Asset || !Op->IsCurrent() || !IsMounted()) return false;
		if (!C->DropAsset(*Asset, Position)) return false;
		Repaint();
		return true;
	}

	auto MMaterialGraph::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto C = Canvas.lock();
		if (!C) return {};
		const auto Type = Event.Type;
		if (Type == EMonaInput::CaptureLost || Type == EMonaInput::FocusLost || Event.IsCancel())
		{
			Panning = false;
			C->ResetInteraction();
			Repaint();
			return {.bHandled = Event.IsCancel(), .bRelease = true};
		}
		auto Local = Event.GetLocalPosition();
		if (!Local) return {};
		const FVector2f Mouse = *Local;
		const auto Previous = std::exchange(Pointer, Mouse);
		if (Type == EMonaInput::Wheel)
		{
			C->ZoomAt(Mouse, Event.WheelDelta);
			Repaint();
			return {.bHandled = true};
		}
		if (Type == EMonaInput::MiddleDown)
		{
			Panning = true;
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		if (Panning)
		{
			C->PanBy(Mouse - Previous);
			Panning = Type != EMonaInput::MiddleUp;
			Repaint();
			return {.bHandled = true, .bRelease = !Panning};
		}
		if (Type == EMonaInput::Move)
		{
			if (C->IsIdle()) return {};
			C->UpdateMove(Mouse, false);
			Repaint();
			return {.bHandled = true};
		}
		if (Type != EMonaInput::ContextMenu && Type != EMonaInput::Down && Type != EMonaInput::Up) return {};
		const auto Hit = C->HitTest(GetArrangedGeometry().GetLocalSize(), Mouse);
		const bool Shift = Event.Has(EKeyModFlags::Shift);
		if (Type == EMonaInput::ContextMenu)
		{
			if (!C->IsIdle())
			{
				C->ResetInteraction();
				Repaint();
				return {.bHandled = true, .bRelease = true};
			}
			if (Hit.Node) C->SelectNode(*Hit.Node);
			OpenMenu(Event.Position, C->ScreenToGraph(Mouse, {}), Hit.Pin, !Hit.Node);
			Repaint();
			return {.bHandled = true};
		}
		if (Type == EMonaInput::Down)
		{
			if (Event.Has(EKeyModFlags::Alt))
			{
				if (!ReadOnly && Hit.Pin) C->CheckCommand(C->EditorGraph->GetSchema().BreakPinLinks(Hit.Pin));
				Repaint();
				return {.bHandled = true};
			}
			if (Hit.bPinExpansion) C->ToggleNodePins(Hit.Node->GetView().Node.Id);
			else if (!ReadOnly && Hit.Pin) C->BeginLink(*Hit.Pin, Mouse);
			else if (Hit.Node)
			{
				if (Event.bDoubleClick && C->OpenNode(*Hit.Node)) return {.bHandled = true};
				const bool Toggle = Shift || Event.Has(EKeyModFlags::Control | EKeyModFlags::Super);
				if (C->SelectNode(*Hit.Node, Toggle) && !ReadOnly) C->BeginMove(Mouse);
			}
			else C->BeginMarquee(Mouse, Shift);
			Repaint();
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		const auto* From = C->FinishDrag(Mouse, Hit.Pin, Shift);
		if (From && !Hit.Node && !Event.bPointerOccluded && Event.Geometry.Contains(Event.Position))
			OpenMenu(Event.Position, C->ScreenToGraph(Mouse, {}), From, true);
		Repaint();
		return {.bHandled = true, .bRelease = true};
	}

	auto MMaterialGraph::PaintPreview(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
		const FTopLevelAssetPath& Path) const -> bool
	{
		if (!Path.IsValid()) return false;
		VisibleTextures.insert(Path);
		const auto It = Previews.find(Path);
		if (It == Previews.end() || !It->second.Image) return false;
		Out.push_back({Bounds, Clip, 0xffffffff, It->second.Image});
		return true;
	}

	auto MMaterialGraph::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		auto C = Canvas.lock();
		if (!C) return;
		auto& Graph = C->UpdateGraphGeometry();
		C->ProjectGraphGeometry(Graph, Bounds.Min);
		VisibleTextures.clear();
		const auto& Styles = FMonaStyleSet::Resolve(GetStyleSet());
		FMonaDrawContext Draw(Out, Clip);
		auto Text = [&](std::string_view Label, FVector2f Start, float Width, bool Right = false) {
			if (Label.empty() || Width <= 0) return;
			auto Style = Styles.Label.Text;
			Style.FontSize = std::clamp(13.f * C->Zoom, 8.f, 20.f);
			Style.LineHeight = Style.FontSize;
			auto Run = MTextBlock::ShapeText(std::string(Label), Style, GetSurfaceScale());
			if (!Run || !Run->Mask) return;
			auto Limit = Clip;
			Limit.Max.x = std::min(Limit.Max.x, Start.x + Width);
			if (Right) Start.x += std::max(0.f, Width - Run->Size.x);
			Start.y -= Run->Size.y * .5f;
			Draw.PushClip(Limit);
			Draw.MakeText(0, Start, Run, 0xfff0efec);
			Draw.PopClip();
		};
		auto Wire = [&](FVector2f A, FVector2f B, int32 Layer) {
			const float Lead = std::clamp(std::abs(B.x - A.x) * .35f, 12.f, 80.f);
			const FVector2f Handle{Lead, 0};
			std::vector<FVector2f> Points;
			Points.reserve(17);
			for (int I = 0; I <= 16; ++I)
			{
				const float T = I / 16.f, S = 1 - T;
				Points.push_back(A * (S*S*S) + (A + Handle) * (3*S*S*T)
					+ (B - Handle) * (3*S*T*T) + B * (T*T*T));
			}
			Draw.MakeLines(Layer, std::move(Points), 0xffebbb70, 2);
		};
		Draw.MakeBox(-2, Bounds, 0xff25211f);
		for (const auto& N : Graph.Nodes)
			for (size_t I = 0; I < N.InputPins.size(); ++I)
			{
				const auto& Link = N.View->Inputs[N.InputOrdinals[I]].Link;
				if (auto It = Graph.Indices.find(Link.SourceNodeId); It != Graph.Indices.end())
					Wire(Graph.Nodes[It->second].OutputPosition(Link), N.InputPins[I], -1);
			}
		for (const auto& N : Graph.Nodes)
		{
			const auto A = N.Minimum, B = N.Maximum;
			if (B.x < Clip.Min.x || B.y < Clip.Min.y || A.x > Clip.Max.x || A.y > Clip.Max.y) continue;
			const bool Active = C->IsNodeSelected(N.View->Node.Id);
			const auto Header = GraphNodeHeaderHeight(*N.View) * C->Zoom;
			const float Width = B.x - A.x;
			Out.push_back({Rect({A.x - 2, A.y - 2}, {B.x + 2, B.y + 2}), Clip, Active ? 0xff55b8ffu : 0xff625951u});
			Out.push_back({Rect(A, B), Clip, 0xff393330});
			Out.push_back({Rect(A, {B.x, A.y + Header}), Clip, N.View->Node.bMaterialOutput ? 0xff664967u : 0xff684b31u});
			auto Display = MakeGraphNodeDisplay(*N.View, *C->EditorGraph);
			Text(Display.Title, {A.x + 8, A.y + Header * .5f}, Width - 16);
			if (C->DetailLevel == EMaterialGraphDetailLevel::Overview) continue;
			float OutputLeft = A.x;
			const float Zoom = C->Zoom;
			if (HasGraphTexturePreview(*N.View))
			{
				const float Side = GraphTexturePreviewSize * Zoom;
				const FVector2f Start{A.x + FMaterialGraphGeometry::GetMetrics().BodyPadding * Zoom,
					A.y + GraphTexturePreviewTop(*N.View, N.InputPins.size()) * Zoom};
				const FMonaRect Tile{Start, Start + FVector2f{Side, Side}};
				OutputLeft = Tile.Max.x + 4 * Zoom;
				if (Start.x < Clip.Max.x && Start.y < Clip.Max.y && Tile.Max.x > Clip.Min.x && Tile.Max.y > Clip.Min.y
					&& !PaintPreview(Out, Tile, Clip, GetGraphTexturePreviewPath(*C->EditorGraph, N.View->Node.Id)))
				{
					Out.push_back({Tile, Clip, 0xff4c433e});
					Text("Texture", Start + FVector2f{16 * Zoom, Side * .5f}, Side - 16 * Zoom);
				}
			}
			else if (!IsHeaderOnlyGraphNode(*N.View) && !IsCompactGraphOperation(*N.View) && !Display.Subtitle.empty())
			{
				float Left = A.x + 8 * Zoom;
				if (Display.Swatch)
				{
					const auto& V = *Display.Swatch;
					auto Byte = [](float Value) { return uint32(std::clamp(Value, 0.f, 1.f) * 255 + .5f); };
					const FVector2f Start{Left, A.y + Header + Zoom};
					Out.push_back({{Start, Start + FVector2f{12, 12} * Zoom}, Clip,
						0xff000000u | Byte(V.X) | Byte(V.Y) << 8 | Byte(V.Z) << 16});
					Left += 18 * Zoom;
				}
				Text(Display.Subtitle, {Left, A.y + Header + 10 * Zoom}, B.x - Left - 8 * Zoom);
			}
			auto Pin = [&](FVector2f P, std::string_view Label, bool Right) {
				Out.push_back({Rect({P.x - 4, P.y - 4}, {P.x + 4, P.y + 4}), Clip, 0xffebbb70});
				float Space = Width * (N.OutputPins.size() > 1 ? .5f : .75f) - 12;
				if (Right) Space = std::min(Space, B.x - OutputLeft - 9);
				Text(Label, {Right ? B.x - Space - 9 : A.x + 9, P.y}, Space, Right);
			};
			for (size_t I = 0; I < N.InputPins.size(); ++I) Pin(N.InputPins[I], N.View->Inputs[N.InputOrdinals[I]].Name, false);
			for (size_t I = 0; I < N.OutputPins.size(); ++I) Pin(N.OutputPins[I], GraphOutputLabel(*N.View, N.OutputOrdinals[I]), true);
			if (N.bCanExpand) Text("...", {(A.x + B.x) * .5f - 6, B.y - 9 * C->Zoom}, 16);
		}
		auto Surface = [&](FVector2f P) { return FVector2f{Bounds.Min.x + P.x, Bounds.Min.y + P.y}; };
		if (auto* Box = std::get_if<FCanvas::FMarqueeInteraction>(&C->Interaction))
			Out.push_back({Rect(Surface(Box->Start), Surface(Pointer)), Clip, 0x606699ff});
		if (auto* Link = std::get_if<FCanvas::FLinkingInteraction>(&C->Interaction))
			Wire(Surface(Link->Start), Surface(Pointer), 1);
	}
}
