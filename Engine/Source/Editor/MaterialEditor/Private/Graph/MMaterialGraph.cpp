#include "Graph/MMaterialGraph.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Fonts/MonaTextMetrics.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Rendering/MonaDrawElements.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "MaterialGraphSchema.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialGraphEditorCommands.h"
#include "Asset/MAssetDragDrop.h"
#include "Asset/Load.h"
#include "Texture/Texture2D.h"
#include "Rendering/StaticTextureDisplaySource.h"
#include "Framework/Commands/UICommandList.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin::MaterialEditor
{
	namespace
	{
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
		if (std::exchange(C->bNeedsRepaint, false))
		{
			if (!C->MenuSelection)
				if (auto Active = Menu.lock()) Active->Dismiss();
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
		return shared_from_this();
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
		if (!C || !Commands || (Create && ReadOnly)) return;
		auto& Graph = *C->EditorGraph;
		C->MenuSelection = std::make_shared<const FGraphSelectionManager>(C->SelectionManager);
		std::optional<FCanvas::FPinHandle> Handle;
		if (Pin) Handle.emplace(*Pin);
		auto Resolve = [Weak = std::weak_ptr(std::static_pointer_cast<MMaterialGraph>(shared_from_this())),
			Handle, Selection = std::weak_ptr(C->MenuSelection)]
			() -> std::shared_ptr<FCanvas> {
			auto View = Weak.lock();
			if (!View || !View->IsMounted()) return {};
			auto Current = View->Canvas.lock();
			auto Selected = Selection.lock();
			if (!Current || !Selected || Current->SelectionManager != *Selected) return {};
			if (Handle && !Handle->Resolve(*Current->EditorGraph)) return {};
			return Current;
		};
		auto Run = [Resolve, Handle, Weak = weak_from_this()](auto Command) {
			if (auto Current = Resolve())
			{
				Command(*Current, Handle ? Handle->Resolve(*Current->EditorGraph) : nullptr);
				if (auto View = Weak.lock()) std::static_pointer_cast<MMaterialGraph>(View)->Repaint();
			}
		};
		FMenuBuilder Builder(true, Actions);
		auto CommandButton = [&](const std::shared_ptr<const FUICommandInfo>& Command) {
			if (Actions->CanExecuteAction(Command))
				Builder.AddMenuEntry(FMenuEntryBlock::FromCommand(Actions, Command, [Resolve] { return bool(Resolve()); }));
		};
		if (Create)
		{
			auto Catalog = std::make_shared<const std::vector<FMaterialGraphCreationAction>>(Graph.GetSchema().GetGraphContextActions(Graph, Pin));
			Builder.AddSearchWidget(Pin ? "Find a compatible node" : "Find a node",
				[Catalog, Recent = C->RecentCreationMenuEntries, Run, Position](FMenuBuilder& Results, std::string_view Query) {
					size_t RecentCount = 0, Count = 0;
					for (size_t Index : RankCreationActions(*Catalog, Query, Recent, RecentCount))
					{
						if (RecentCount && (Count == 0 || Count == RecentCount))
							Results.BeginSection(Count ? "Others" : "Recent", Count ? "All other actions" : "Recently used");
						const auto& Action = (*Catalog)[Index];
						Results.AddMenuEntry(Action.Name, Action.Description, {}, {[Catalog, Index, Position, Run] {
							Run([&](FCanvas& Canvas, const FMaterialGraphPin* From) {
								Canvas.CreateNode((*Catalog)[Index], Position, From);
							});
						}}, {}, EUserInterfaceActionType::Button, {}, Action.Category);
						++Count;
					}
					if (!Count) Results.AddMenuEntry("No compatible matches", {}, {}, {});
				});
			if (!Pin) CommandButton(Commands->Paste);
		}
		else
		{
			if (!ReadOnly)
				for (auto& Action : Graph.GetSchema().GetContextMenuActions(Graph, C->ResolveSingleSelectedNode(), Pin))
					Builder.AddMenuEntry(Action.Label, {}, {}, {[Run, Execute = std::move(Action.Execute)] {
						Run([&](FCanvas& Canvas, auto* Live) { Canvas.CheckCommand(Execute(*Canvas.EditorGraph, Live)); });
					}});
			CommandButton(Commands->Copy);
			CommandButton(Commands->Duplicate);
			CommandButton(Commands->Cut);
			CommandButton(Commands->Delete);
			CommandButton(Commands->Frame);
		}
		Menu = PushMenu(Builder.MakeWidget(), Anchor);
	}

	auto MMaterialGraph::OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply
	{
		auto Asset = Event.GetOperationAs<FAssetDragDropOp>();
		return !ReadOnly && !Canvas.expired() && Asset && Asset->IsCurrent() ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MMaterialGraph::OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply
	{
		if (!OnDragOver(Geometry, Event).IsEventHandled()) return FMonaReply::Unhandled();
		auto C = Canvas.lock();
		if (!C) return FMonaReply::Unhandled();
		auto Op = Event.GetOperationAs<FAssetDragDropOp>();
		const auto Position = C->ScreenToGraph(Geometry.SurfaceToLocal(Event.Pointer.Position), {});
		auto* Asset = LoadObject<DObject>(Op->Path);
		if (!Asset || !Op->IsCurrent() || !IsMounted()) return FMonaReply::Unhandled();
		if (!C->DropAsset(*Asset, Position)) return FMonaReply::Unhandled();
		Repaint();
		return FMonaReply::Handled();
	}

	auto MMaterialGraph::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!Event.IsCancel()) return FMonaReply::Unhandled();
		CancelGesture();
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MMaterialGraph::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		if (auto C = Canvas.lock(); Panning || (C && !C->IsIdle())) CancelGesture();
	}

	auto MMaterialGraph::OnFocusLost(const FMonaFocusEvent& Event) -> void
	{
		CancelGesture();
	}

	auto MMaterialGraph::CancelGesture() -> void
	{
		Panning = false;
		if (auto C = Canvas.lock()) C->ResetInteraction();
		Repaint();
	}

	auto MMaterialGraph::OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (auto C = Canvas.lock(); C && Event.Button == EMouseButton::Left && !Event.Has(EKeyModFlags::Alt))
		{
			const auto Hit = C->HitTest(Geometry.GetLocalSize(), Geometry.SurfaceToLocal(Event.Position));
			if (!Hit.bPinExpansion && !Hit.Pin && Hit.Node && C->OpenNode(*Hit.Node)) return FMonaReply::Handled();
		}
		return OnMouseButtonDown(Geometry, Event);
	}

	auto MMaterialGraph::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto C = Canvas.lock();
		if (!C) return FMonaReply::Unhandled();
		const auto Mouse = Geometry.SurfaceToLocal(Event.Position);
		Pointer = Mouse;
		if (Event.Button == EMouseButton::Middle)
		{
			Panning = true;
			return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
		}
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		const auto Hit = C->HitTest(GetArrangedGeometry().GetLocalSize(), Mouse);
		const bool Shift = Event.Has(EKeyModFlags::Shift);
		if (Event.Has(EKeyModFlags::Alt))
		{
			if (!ReadOnly && Hit.Pin) C->CheckCommand(C->EditorGraph->GetSchema().BreakPinLinks(Hit.Pin));
			Repaint();
			return FMonaReply::Handled();
		}
		if (Hit.bPinExpansion) C->ToggleNodePins(Hit.Node->GetView().Node.Id);
		else if (!ReadOnly && Hit.Pin) C->BeginLink(*Hit.Pin, Mouse);
		else if (Hit.Node)
		{
			const bool Toggle = Shift || Event.Has(EKeyModFlags::Control | EKeyModFlags::Super);
			if (C->SelectNode(*Hit.Node, Toggle) && !ReadOnly) C->BeginMove(Mouse);
		}
		else C->BeginMarquee(Mouse, Shift);
		Repaint();
		return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
	}

	auto MMaterialGraph::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!HasCapture() || Event.Button == EMouseButton::Right) return FMonaReply::Unhandled();
		auto C = Canvas.lock();
		if (!C) return FMonaReply::Handled().ReleaseMouseCapture();
		const auto Mouse = Geometry.SurfaceToLocal(Event.Position);
		if (Event.Button == EMouseButton::Middle && Panning)
		{
			C->PanBy(Mouse - Pointer);
			Panning = false;
			Repaint();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		if (Panning) return FMonaReply::Unhandled();
		if (Event.Button != EMouseButton::Left) return FMonaReply::Handled().ReleaseMouseCapture();
		const auto Hit = C->HitTest(GetArrangedGeometry().GetLocalSize(), Mouse);
		const bool Shift = Event.Has(EKeyModFlags::Shift);
		const auto* From = C->FinishDrag(Mouse, Hit.Pin, Shift);
		if (From && !Hit.Node && !Event.bPointerOccluded && Geometry.Contains(Event.Position))
			OpenMenu(Event.Position, C->ScreenToGraph(Mouse, {}), From, true);
		Repaint();
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MMaterialGraph::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto C = Canvas.lock();
		if (!C) return FMonaReply::Unhandled();
		const auto Mouse = Geometry.SurfaceToLocal(Event.Position);
		const auto Previous = std::exchange(Pointer, Mouse);
		if (Panning) C->PanBy(Mouse - Previous);
		else
		{
			if (C->IsIdle()) return FMonaReply::Unhandled();
			C->UpdateMove(Mouse, false);
		}
		Repaint();
		return FMonaReply::Handled();
	}

	auto MMaterialGraph::OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto C = Canvas.lock();
		if (!C) return FMonaReply::Unhandled();
		const auto Mouse = Geometry.SurfaceToLocal(Event.Position);
		Pointer = Mouse;
		C->ZoomAt(Mouse, Event.WheelDelta);
		Repaint();
		return FMonaReply::Handled();
	}

	auto MMaterialGraph::OnContextMenu(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		auto C = Canvas.lock();
		if (!C) return FMonaReply::Unhandled();
		const auto Mouse = Geometry.SurfaceToLocal(Event.Position);
		const auto Hit = C->HitTest(GetArrangedGeometry().GetLocalSize(), Mouse);
		if (!C->IsIdle())
		{
			C->ResetInteraction();
			Repaint();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		if (Hit.Node) C->SelectNode(*Hit.Node);
		OpenMenu(Event.Position, C->ScreenToGraph(Mouse, {}), Hit.Pin, !Hit.Node);
		Repaint();
		return FMonaReply::Handled();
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
		const auto& Styles = MonaCoreStyle::Resolve(GetStyleSet());
		const auto& LabelStyle = Styles.GetWidgetStyle<FMonaLabelStyle>("Label");
		const auto Geometry = GetArrangedGeometry();
		auto Text = [&](std::string_view Label, FVector2f Start, float Width, bool Right = false) {
			if (Label.empty() || Width <= 0) return;
			auto Style = LabelStyle.Text;
			Style.FontSize = std::clamp(13.f * C->Zoom, 8.f, 20.f);
			Style.LineHeight = Style.FontSize;
			auto Run = Mona::ShapeText(Label, Style);
			if (!Run) return;
			auto Limit = Clip;
			Limit.Max.x = std::min(Limit.Max.x, Start.x + Width);
			if (Right) Start.x += std::max(0.f, Width - Run->Size.x);
			Start.y -= Run->Size.y * .5f;
			Out.PushClip(Limit);
			FMonaDrawElement::MakeShapedText(Out, 0, Geometry.ToPaintGeometry(Start, Run->Size), Run,
				EMonaDrawEffect::None, 0xfff0efec);
			Out.PopClip();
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
			FMonaDrawElement::MakeLines(Out, Layer, {}, std::move(Points), 0xffebbb70, 2);
		};
		FMonaDrawElement::MakeBox(Out, -2, {Bounds}, 0xff25211f);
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
