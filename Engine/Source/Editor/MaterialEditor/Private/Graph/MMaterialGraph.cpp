#include "Graph/MMaterialGraph.h"
#include "Graph/MaterialGraphNodeDisplay.h"
#include "MaterialGraphSchema.h"
#include "Graph/MaterialGraphCatalog.h"
#include "Graph/MaterialEditingOperations.h"
#include "Graph/MaterialGraphCreationShortcuts.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Asset/MAssetDragDrop.h"
#include "Asset/Load.h"
#include "Texture/Texture2D.h"
#include "Rendering/StaticTextureDisplaySource.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Widgets/MControls.h"
#include "Graph/MaterialGraphValueTypes.h"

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
					auto Row = MButton::Create(Caption(I, Matches.empty()), [Select = Choose, I] { Select(I); });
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

	auto MMaterialGraph::Layout() -> void
	{
		auto C = Canvas.lock();
		if (!C || ReadOnly) return;
		std::string Error;
		if (!C->EditorGraph->Layout(C->GetSelectedProgramNodes(), true, &Error)) C->ReportError(Error);
		else Frame(false);
	}

	auto MMaterialGraph::WithMenu() -> std::shared_ptr<MWidget>
	{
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
		auto Center = Geometry.GetLocalSize() * .5f;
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
			Handle, Version = C->Revision](auto Command) {
			auto View = Weak.lock();
			if (!View || View->Menu->IsCollapsed()) return;
			View->Menu->Close();
			auto Current = View->Canvas.lock();
			if (!Current || Current->Revision != Version) return;
			auto* Live = Handle ? Handle->Resolve(*Current->EditorGraph) : nullptr;
			if (Handle && !Live) return;
			Command(*Current, Live);
			View->Repaint();
		};
		auto Box = std::make_shared<MVerticalBox>();
		std::shared_ptr<MWidget> Focus;
		auto Button = [&](std::string Label, auto Command) {
			auto Row = MButton::Create(Label, [Run, Command] { Run(Command); });
			if (!Focus) Focus = Row;
			Box->AddChild(Row);
		};
		if (Create)
		{
			auto Search = std::make_shared<MActionSearch>();
			Search->Recent = C->RecentCreationMenuEntries;
			Search->Actions = Graph.GetSchema().GetGraphContextActions(Graph, Pin);
			Search->Choose = [Run, Position, Weak = std::weak_ptr(Search)](size_t I) {
				if (auto Field = Weak.lock()) Run([&](FCanvas& Canvas, const FMaterialGraphPin* From) {
					const auto& Action = Field->Actions[I];
					if (auto* Node = Action.PerformAction(*Canvas.EditorGraph, int32(std::round(Position.x)), int32(std::round(Position.y)), From))
					{
						Canvas.SelectionManager.SelectOnly(Node->GetView().Node.Id);
						Canvas.RememberCreation(Action);
					}
					else Canvas.ReportError("Unable to create " + Action.Name);
				});
			};
			Search->Filter({});
			Focus = Search;
			Box->AddChild(std::make_shared<MLabel>(Pin ? "Find a compatible node" : "Find a node"));
			Box->AddChild(Search);
			if (!Pin && C->HasClipboard())
				Button("Paste here", [Position](FCanvas& Canvas, auto*) { Canvas.PasteNodes(Position); });
			Box->AddChild(Search->Results, FMonaBoxSize::Fill());
		}
		else
		{
			if (Pin && !ReadOnly)
			{
				if (!Pin->LinkedTo.empty())
					Button("Break links", [](FCanvas& Canvas, auto* Live) { Canvas.EditorGraph->GetSchema().BreakPinLinks(Live); });
				if (Pin->Direction == EMaterialGraphPinDirection::Input)
				{
					const auto& Input = Pin->GetOwningNode()->GetView().Inputs[Pin->DisplayIndex];
					auto* Material = Cast<DMaterial>(Graph.GetMaterialOrFunction());
					if (Material && Pin->LinkedTo.empty() && Input.SourceType <= EMaterialProgramValueType::Float4
						&& (!Input.MaterialProperty || MaterialEditing::CanPromoteSurfaceOutput(*Material, *Input.MaterialProperty)))
						Button("Promote to parameter", [](FCanvas& Canvas, auto* Live) {
							Canvas.CheckCommand(Canvas.EditorGraph->PromoteInputToParameter(Live));
						});
					if (Material && Input.MaterialProperty && MaterialEditing::SurfaceTextureOutput(*Material, *Input.MaterialProperty))
						Button("Add texture", [Property = *Input.MaterialProperty](FCanvas& Canvas, auto* Live) {
							const auto& Root = Live->GetOwningNode()->GetView().Presentation;
							auto* Owner = Cast<DMaterial>(Canvas.EditorGraph->GetMaterialOrFunction());
							Canvas.CheckCommand(MaterialEditing::AddTextureToSurfaceOutput(*Owner, {Property, Root.X - 320, Root.Y}));
						});
					if (Input.MaterialProperty && Input.bUseConstant)
						Button("Reset default", [](FCanvas& Canvas, auto* Live) {
							Canvas.CheckCommand(Live->GetOwningNode()->SetPinUseConstant(Live, false));
						});
				}
			}
			const auto Ids = C->GetSelectedProgramNodes();
			if (!Ids.empty() && !std::ranges::contains(Ids, C->OutputNodeId))
			{
				Button("Copy", [Ids](FCanvas& Canvas, auto*) { Canvas.CopyNodes(Ids); });
				if (!ReadOnly)
				{
					if (!Pin && Ids.size() == 1 && Graph.FindNode(Ids.front())->GetView().Node.IsConstant())
					{
						const auto& Node = Graph.FindNode(Ids.front())->GetView().Node;
						for (auto Type : {EMaterialProgramValueType::Float, EMaterialProgramValueType::Float2,
							EMaterialProgramValueType::Float3, EMaterialProgramValueType::Float4})
							if (Node.ResultType != Type)
								Button(std::string("Change to ") + GetProgramTypeName(Type), [Id = Node.Id, Type](FCanvas& Canvas, auto*) {
									auto* Target = Canvas.EditorGraph->FindNode(Id);
									Canvas.CheckCommand(Target->SetConstantValue(MakeParameterValue(Type, Target->GetView().Node.GetConstantLiteral())));
								});
						if (Graph.GetSchema().CanOwnParameters())
							Button("Convert to parameter", [Id = Node.Id](FCanvas& Canvas, auto*) { Canvas.ConvertConstant(Id); });
					}
					Button("Duplicate", [Ids](FCanvas& Canvas, auto*) { Canvas.DuplicateNodes(Ids); });
					Button("Cut", [Ids](FCanvas& Canvas, auto*) { Canvas.CutNodes(Ids); });
					Button("Delete", [Ids](FCanvas& Canvas, auto*) { Canvas.RemoveNodes(Ids); });
				}
			}
			Button("Frame selection", [Weak = weak_from_this()](FCanvas&, auto*) {
				if (auto View = Weak.lock()) std::static_pointer_cast<MMaterialGraph>(View)->Frame();
			});
		}
		auto Size = std::make_shared<MSizeBox>();
		Size->SetConstraints({.Override = Create ? 380.f : 220.f}, {.Override = Create ? std::optional(360.f) : std::nullopt});
		Size->SetContent(Box);
		Menu->Open(Size, Focus, shared_from_this(), shared_from_this(), Anchor);
	}

	auto MMaterialGraph::Shortcut(EKey Key) -> bool
	{
		auto C = Canvas.lock();
		if (!C || ReadOnly) return false;
		for (const auto& Shortcut : MaterialGraphCreationShortcuts)
		{
			if (Shortcut.Key != Key) continue;
			const auto Catalog = EnumerateCatalog();
			auto Entry = std::ranges::find(Catalog, Shortcut.GetExpressionClass(), &FMaterialGraphCatalogEntry::ExpressionClass);
			if (Entry == Catalog.end()) return false;
			auto Position = C->ScreenToGraph(Pointer, {});
			if (auto* Created = MakeCreationAction(*Entry).PerformAction(*C->EditorGraph, int32(Position.x), int32(Position.y)))
				C->SelectionManager.SelectOnly(Created->GetView().Node.Id);
			return true;
		}
		return false;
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
		auto& Graph = *C->EditorGraph;
		DMaterialGraphNode* Node = nullptr;
		if (Cast<DMaterialFunctionInterface>(Asset))
			Node = MakeFunctionCreationAction(Op->Path.ToString()).PerformAction(Graph, int32(Position.x), int32(Position.y));
		else if (auto* Texture = Cast<DTexture2D>(Asset))
		{
			auto* Base = Cast<DMaterial>(Graph.GetMaterialOrFunction());
			if (!Base) return false;
			TStrongObjectPtr<DMaterialExpressionTextureSampleParameter2D> Sample(NewObject<DMaterialExpressionTextureSampleParameter2D>());
			Sample->Metadata.Id = FGuid::NewGuid();
			Sample->Metadata.Name = FName(Texture->GetName());
			for (int I = 1; Base->FindParameterDefinition(Sample->Metadata.Name); ++I)
				Sample->Metadata.Name = FName(std::format("{}{}", Texture->GetName(), I));
			Sample->Metadata.DisplayName = Sample->Metadata.Name.ToString();
			Sample->DefaultValue.Texture = Texture;
			Sample->TextureUsage = Texture->GetUsage();
			if (Texture->GetUsage() == ETextureUsage::Normal) Sample->DefaultValue.TextureFallback = EMaterialTextureFallback::FlatRGNormal;
			Node = Graph.CreateExpression(*Sample, int32(Position.x), int32(Position.y));
		}
		if (!Node) return false;
		C->SelectionManager.SelectOnly(Node->GetView().Node.Id);
		Repaint();
		return true;
	}

	auto MMaterialGraph::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		auto C = Canvas.lock();
		if (!C) return {};
		auto& Graph = *C->EditorGraph;
		auto& Gesture = C->Interaction;
		auto& Selection = C->SelectionManager;
		const auto Type = Event.Type;
		const bool Shift = Event.Has(EKeyModFlags::Shift);
		const bool Command = Event.Has(EKeyModFlags::Control | EKeyModFlags::Super);
		if (Type == EMonaInput::CaptureLost || Type == EMonaInput::FocusLost || Event.IsCancel())
		{
			Panning = false;
			C->ResetInteraction();
			Repaint();
			return {.bHandled = Event.IsCancel(), .bRelease = true};
		}
		if (Type == EMonaInput::KeyDown)
		{
			if (Panning || !std::holds_alternative<FCanvas::FIdleInteraction>(Gesture)) return {};
			const auto Ids = C->GetSelectedProgramNodes();
			if (Event.Key == EKey::F) Frame();
			else if (Command && Event.Key == EKey::A)
				for (const auto& Node : Graph.GetNodes()) Selection.Add(C->SelectionKey(Node->GetView().Node.Id));
			else if (Command && Event.Key == EKey::C) C->CopyNodes(Ids);
			else if (ReadOnly) return {};
			else if (!Command && !Shift && !Event.Has(EKeyModFlags::Alt) && !Event.bRepeat && Shortcut(Event.Key))
			{
				Repaint();
				return {.bHandled = true};
			}
			else if (Command && Event.Key == EKey::X) C->CutNodes(Ids);
			else if (Command && Event.Key == EKey::D) C->DuplicateNodes(Ids);
			else if (Command && Event.Key == EKey::V) C->PasteNodes(C->ScreenToGraph(Pointer, {}));
			else if (Event.Key == EKey::Delete || Event.Key == EKey::Backspace) C->RemoveNodes(Ids);
			else return {};
			Repaint();
			return {.bHandled = true};
		}
		auto Local = Event.GetLocalPosition();
		if (!Local) return {};
		const FVector2f Mouse = *Local;
		const auto Previous = std::exchange(Pointer, Mouse);
		if (Type == EMonaInput::Wheel)
		{
			auto Anchor = C->ScreenToGraph(Mouse, {});
			float Zoom = std::clamp(C->Zoom * std::pow(1.15f, Event.WheelDelta), .25f, 2.f);
			C->SetViewport(Zoom, {Mouse.x - Anchor.x * Zoom, Mouse.y - Anchor.y * Zoom});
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
			C->Pan.x += Mouse.x - Previous.x;
			C->Pan.y += Mouse.y - Previous.y;
			Panning = Type != EMonaInput::MiddleUp;
			Repaint();
			return {.bHandled = true, .bRelease = !Panning};
		}
		if (Type == EMonaInput::Move && std::holds_alternative<FCanvas::FIdleInteraction>(Gesture)) return {};
		auto& Visual = C->UpdateGraphGeometry();
		C->ProjectGraphGeometry(Visual, {});
		auto Hit = C->HitTest(Visual, {}, GetArrangedGeometry().GetLocalSize(), Mouse);
		const auto* Input = Hit.InputNode ? Graph.FindNode(Hit.InputNode->View->Node.Id)->FindInputPin(Hit.InputNode->View->Inputs[Hit.InputIndex]) : nullptr;
		const auto* Output = Hit.OutputNode ? Graph.FindNode(Hit.OutputNode->View->Node.Id)->GetOutputPin(int32(Hit.OutputIndex)) : nullptr;
		if (Type == EMonaInput::ContextMenu)
		{
			if (!std::holds_alternative<FCanvas::FIdleInteraction>(Gesture))
			{
				C->ResetInteraction();
				Repaint();
				return {.bHandled = true, .bRelease = true};
			}
			const auto* Pin = Input ? Input : Output;
			if (Pin || Hit.Node)
			{
				auto Key = C->SelectionKey(Pin ? Pin->GetOwningNode()->GetView().Node.Id : Hit.Node->View->Node.Id);
				if (!Selection.Contains(Key)) Selection.SelectOnly(Key);
			}
			OpenMenu(Event.Position, C->ScreenToGraph(Mouse, {}), Pin, !Pin && !Hit.Node);
			Repaint();
			return {.bHandled = true};
		}
		if (Type == EMonaInput::Down && Event.Has(EKeyModFlags::Alt))
		{
			if (!ReadOnly && (Input || Output)) Graph.GetSchema().BreakPinLinks(Input ? Input : Output);
			Repaint();
			return {.bHandled = true};
		}
		if (Type == EMonaInput::Down)
		{
			LinkStart = Mouse;
			if (Hit.bPinExpansion) C->ToggleNodePins(Hit.Node->View->Node.Id);
			else if (!ReadOnly && Output) Gesture = FCanvas::FLinkingInteraction{FCanvas::FPinHandle(*Output)};
			else if (!ReadOnly && Input) Gesture = FCanvas::FReconnectingInputInteraction{FCanvas::FPinHandle(*Input)};
			else if (Hit.Node)
			{
				auto Address = C->SelectionKey(Hit.Node->View->Node.Id);
				if (Event.bDoubleClick && C->Services.OpenFunction)
				{
					auto* Call = Cast<DMaterialExpressionFunctionCall>(Graph.ResolveNode(Address)->GetMaterialExpression());
					if (Call && Call->Function)
					{
						C->Services.OpenFunction(Call->Function->GetObjectPath());
						return {.bHandled = true};
					}
				}
				if (Command || Shift) Selection.Toggle(Address);
				else if (!Selection.Contains(Address)) Selection.SelectOnly(Address);
				if (!ReadOnly && Selection.Contains(Address))
				{
					auto* Owner = Graph.GetMaterialOrFunction();
					auto* Base = Cast<DMaterial>(Owner);
					FCanvas::FMovingInteraction Move{.StartMouse = Mouse,
						.SemanticRevision = Base ? Base->GetMaterialContentRevision() : Cast<DMaterialFunction>(Owner)->GetFunctionRevision()};
					for (const auto& Node : Visual.Nodes)
						if (C->IsNodeSelected(Node.View->Node.Id))
							Move.StartPositions.push_back({C->SelectionKey(Node.View->Node.Id), Node.View->Presentation.X, Node.View->Presentation.Y});
					Gesture = std::move(Move);
				}
			}
			else
			{
				if (!Shift) Selection.Clear();
				Gesture = FCanvas::FMarqueeInteraction{Mouse};
			}
			Repaint();
			return {.bHandled = true, .bFocus = true, .bCapture = true};
		}
		if (Type != EMonaInput::Move && Type != EMonaInput::Up) return {};
		const bool Released = Type == EMonaInput::Up;
		if (auto* Move = std::get_if<FCanvas::FMovingInteraction>(&Gesture))
		{
			Move->Draft = Move->StartPositions;
			for (auto& Position : Move->Draft)
			{
				Position.X += int32(std::round((Mouse.x - Move->StartMouse.x) / C->Zoom));
				Position.Y += int32(std::round((Mouse.y - Move->StartMouse.y) / C->Zoom));
			}
			if (Released && (Mouse.x != Move->StartMouse.x || Mouse.y != Move->StartMouse.y))
			{
				auto Draft = std::move(Move->Draft);
				C->ResetInteraction();
				std::string Error;
				if (!Graph.MoveSelection(Draft, true, &Error)) C->ReportError(Error);
			}
		}
		if (Released)
		{
			if (auto* Box = std::get_if<FCanvas::FMarqueeInteraction>(&Gesture))
			{
				auto Area = Rect(Box->Start, Mouse);
				for (const auto& Node : Visual.Nodes)
					if (Node.Minimum.x < Area.Max.x && Node.Maximum.x > Area.Min.x && Node.Minimum.y < Area.Max.y && Node.Maximum.y > Area.Min.y)
						Selection.Add(C->SelectionKey(Node.View->Node.Id));
			}
			const bool Blank = !Input && !Output && !Hit.Node && !Event.bPointerOccluded
				&& Event.Geometry.Clip.Contains(Event.Position);
			const bool Reconnect = std::holds_alternative<FCanvas::FReconnectingInputInteraction>(Gesture);
			if (auto* Link = std::get_if<FCanvas::FLinkingInteraction>(&Gesture)) Output = Link->Source.Resolve(Graph);
			else if (auto* Link = std::get_if<FCanvas::FReconnectingInputInteraction>(&Gesture)) Input = Link->Destination.Resolve(Graph);
			else Input = nullptr;
			C->ResetInteraction();
			if (Blank && (Input || Output))
				OpenMenu(Event.Position, C->ScreenToGraph(Mouse, {}), Input ? Input : Output, true);
			else if (Input && Output && !Graph.GetSchema().TryCreateConnection(Input, Output, Reconnect || Shift))
				C->ReportError("Incompatible pins or occupied input. Shift allows replacing a link.");
		}
		Repaint();
		return {.bHandled = true, .bRelease = Released};
	}

	auto MMaterialGraph::PaintPreview(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
		const DMaterialGraphNode* Node) const -> bool
	{
		const auto* Parameter = Node ? Cast<DMaterialExpressionTextureParameter>(Node->GetMaterialExpression()) : nullptr;
		FTopLevelAssetPath Path;
		if (!Parameter || !Parameter->DefaultValue.Texture.IsValid()
			|| !FTopLevelAssetPath::TryCreate(Parameter->DefaultValue.Texture->GetObjectPath(), Path)) return false;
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
			if (Limit.Max.x > Limit.Min.x) Out.push_back({.Bounds = {Start, Start + Run->Size}, .Clip = Limit, .Color = 0xfff0efec, .Text = Run});
		};
		auto Wire = [&](FVector2f A, FVector2f B) {
			const float Mid = (A.x + B.x) * .5f;
			const uint32 Color = 0xffebbb70;
			Out.push_back({Rect({A.x, A.y - 1}, {Mid, A.y + 1}), Clip, Color});
			Out.push_back({Rect({Mid - 1, A.y}, {Mid + 1, B.y}), Clip, Color});
			Out.push_back({Rect({Mid, B.y - 1}, {B.x, B.y + 1}), Clip, Color});
		};
		Out.push_back({Bounds, Clip, 0xff25211f});
		for (const auto& N : Graph.Nodes)
			for (size_t I = 0; I < N.InputPins.size(); ++I)
			{
				const auto& Link = N.View->Inputs[N.InputOrdinals[I]].Link;
				if (auto It = Graph.Indices.find(Link.SourceNodeId); It != Graph.Indices.end())
					Wire(Graph.Nodes[It->second].OutputPosition(Link), N.InputPins[I]);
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
			auto Display = MakeGraphNodeDisplay(*N.View, Cast<DMaterial>(C->EditorGraph->GetMaterialOrFunction()));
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
					&& !PaintPreview(Out, Tile, Clip, C->EditorGraph->FindNode(N.View->Node.Id)))
				{
					Out.push_back({Tile, Clip, 0xff4c433e});
					Text("Texture", Start + FVector2f{16 * Zoom, Side * .5f}, Side - 16 * Zoom);
				}
			}
			else if (!IsHeaderOnlyGraphNode(*N.View) && !IsCompactGraphOperation(*N.View) && !Display.Subtitle.empty())
			{
				float Left = A.x + 8 * Zoom;
				if (Display.Value && (N.View->Node.ResultType == EMaterialProgramValueType::Float3
					|| N.View->Node.ResultType == EMaterialProgramValueType::Float4))
				{
					const auto& V = *Display.Value;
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
		if (std::holds_alternative<FCanvas::FLinkingInteraction>(C->Interaction)
			|| std::holds_alternative<FCanvas::FReconnectingInputInteraction>(C->Interaction))
			Wire(Surface(LinkStart), Surface(Pointer));
	}
}
