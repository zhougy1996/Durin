#include "PropertyEditor/MObjectReference.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaComboStyle.h"
#include "Styling/MonaCoreStyle.h"

#include "PropertyEditor/MReferencePopup.h"
#include "EditorIcons.h"
#include "Misc/Clipboard.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MPressable.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin::PropertyEditor
{
	class MReferenceResetIcon final : public MImage
	{
	public:
		MReferenceResetIcon() { OnStyleChanged(); }

	private:
		auto ApplyStyle(const FMonaBrush& Style) -> void
		{
			SetBrush(EditorIcon(EEditorIcon::Reset, Style.Tint));
		}

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("InfoMark"));
		}
	};

	class MReferenceLine final : public MHorizontalBox
	{
	public:
		std::shared_ptr<MSizeBox> Preview = MNew<MSizeBox>({});
		std::shared_ptr<MHorizontalBox> Tools = MNew<MHorizontalBox>({});
		std::shared_ptr<SMenuAnchor> Menu;
		FMenuEntries Commands;
		float CompactSize = 24.f;

	private:
		auto HasDynamicChildren() const -> bool override { return true; }
		auto UpdateChildrenAfterLayout() -> void override
		{
			const float Width = GetArrangedGeometry().GetLocalSize().x;
			if (Width <= 0) return;
			// Reserve room for the preview, name and arrow before exposing shortcuts.
			const bool Compact = Width < 180.f + Menu->GetCachedDesiredSize().x + 24.f * Commands.size();
			if (Tools->IsCollapsed() == Compact) return;
			if (Compact && Tools->HasFocusWithin()) Menu->RequestFocus();
			Tools->SetCollapsed(Compact);
			const FMonaDimension Limit = Compact ? FMonaDimension{.Limits = {.Max = CompactSize}} : FMonaDimension{};
			Preview->SetConstraints(Limit, Limit);
		}
	};

	class MReferenceField final : public MPressable
	{
	public:
		explicit MReferenceField(std::function<void()> InOpen) : Open(std::move(InOpen)) { OnStyleChanged(); }
		using MWidget::ShowPopup;
		using MWidget::DismissPopup;
		auto IsOpen() const -> bool { return bool(GetOpenPopup()); }
		std::shared_ptr<MImage> Arrow = MNew<MImage>({});
	private:
		auto ApplyStyle(const FMonaComboStyle& Style) -> void
		{
			ApplyFrame(Style.Button.Frame);
			Arrow->SetBrush(Style.Arrow.Normal);
		}
		auto Activate(EMonaInputSource) -> void override { Open(); }
		std::function<void()> Open;

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaComboStyle>("Combo"));
		}
	};

	auto MObjectReference::Construct(FArguments Args) -> void
	{
		auto& Label = Args.Label;
		auto& Presentation = Args.Presentation;
		Required = Args.Required;
		Filter = std::move(Args.Filter);
		ContextActor = Args.ContextActor;
		IsCurrent = std::move(Args.IsCurrent);
		Actions = std::move(Args.Actions);
		if (!Actions.Copy) Actions.Copy = Clipboard::Copy;
		if (!Actions.Paste) Actions.Paste = Clipboard::Paste;
		Assign = std::move(Args.Assign);
		Error = std::move(Args.Error);
		Load = std::move(Args.Load);
		Empty = std::visit([](const auto& Ref) -> FReferenceValue {
			return std::decay_t<decltype(Ref)>{};
		}, Args.Initial.Value);
		const auto Weak = std::weak_ptr(std::static_pointer_cast<MObjectReference>(shared_from_this()));
		if (!Label.empty()) AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Label})});
		auto Line = std::make_shared<MReferenceLine>();
		AddSlot({.Content = Line});
		Value = std::make_shared<MReferenceField>([Weak] { if (auto Self = Weak.lock()) Self->Open(); });
		auto Content = MNew<MHorizontalBox>({});
		const bool HasCaption = !Presentation.Caption.empty();
		if (HasCaption) Line->CompactSize = 32.f;
		const float Size = HasCaption ? 48.f : (Label.empty() ? 40.f : 24.f);
		Preview = MNew<MReferencePreview>({.Size = Size, .Required = Required});
		Line->Preview->SetContent(Preview);
		Content->AddSlot({.Content = Line->Preview, .Layout = {.Padding = {.Right = 5}, .Vertical = EMonaAlign::Center}});
		NameLabel = MNew<MEllipsisLabel>({.Text = ""});
		NameLabel->SetMiddleEllipsis(true, '_');
		std::shared_ptr<MWidget> Text = NameLabel;
		if (HasCaption)
		{
			auto Stack = MNew<MVerticalBox>({});
			Stack->AddSlot({.Content = NameLabel});
			Stack->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Presentation.Caption, .Role = "Caption"})});
			Text = Stack;
		}
		Content->AddSlot({.Content = Text, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
		Content->AddSlot({.Content = Value->Arrow, .Layout = {.Padding = {3, 0, 5, 0}, .Vertical = EMonaAlign::Center}});
		Value->SetContent(Content, {.Padding = {2, 2, 2, 2}});
		Line->AddSlot({.Content = Value, .Placement = FMonaBoxSize::Fill()});
		const bool Actors = FReferencePicker(Required, Empty, ContextActor, Filter).IsActorPicker();
		auto Tool = [&](EEditorIcon Icon, const char* Hint, EReferenceAction Action) {
			auto Execute = [Weak, Action] { if (auto Self = Weak.lock()) Self->Execute(Action); };
			Line->Commands.push_back({Hint, {.Execute = Execute}});
			auto Button = MNew<MButton>({.OnClick = Execute,
				.Content = MNew<MImage>({.Brush = EditorIcon(Icon)}), .Layout = {.Padding = {4, 4, 4, 4}}});
			Button->SetStyleName("Tool");
			Button->SetName(Hint);
			Button->SetToolTipText(Action == EReferenceAction::UseSelected && !Actors
				? "Use the first compatible asset selected in the Content Browser" : Hint);
			Line->Tools->AddSlot({.Content = Button});
		};
		if (Actors ? bool(Actions.SelectedActor) : bool(Actions.SelectedAssets))
			Tool(EEditorIcon::Back, "Use Selected", EReferenceAction::UseSelected);
		if (Actors ? bool(Actions.FocusActor) : bool(Actions.RevealAsset))
			Tool(EEditorIcon::Locate, Actors ? "Focus Actor" : "Browse to Target", EReferenceAction::Browse);

		auto ActionsRow = Presentation.ResetLabel.empty() ? Line : MNew<MHorizontalBox>({});
		ActionsRow->AddSlot({.Content = Line->Tools, .Layout = {.Vertical = EMonaAlign::Center}});
		ResetLabel = std::move(Presentation.ResetLabel);
		Menu = MNew<SMenuAnchor>({.Caption = "…", .OnGetEntries = [Weak, Host = std::weak_ptr(Line)] {
			FMenuEntries Items;
			auto Self = Weak.lock();
			if (!Self) return Items;
			if (auto Line = Host.lock(); Line && Line->Tools->IsCollapsed()) Items = Line->Commands;
			if (Self->Load && Self->bCanLoad) Items.push_back({"Load", {.Execute = [Weak] {
				if (auto Row = Weak.lock(); Row && Row->bCanLoad && (!Row->IsCurrent || Row->IsCurrent()))
				{
					Row->Value->RequestFocus();
					Row->Load();
				}
			}}});
			if (Self->bCanClear)
				Items.push_back({Self->Reset ? Self->ResetLabel : "Clear", {.Execute = [Weak] {
					if (auto Row = Weak.lock()) Row->Clear();
				}}});
			auto Add = [&](const char* Name, EReferenceAction Action) {
				Items.push_back({Name, {.Execute = [Weak, Action] { if (auto Row = Weak.lock()) Row->Execute(Action); }}});
			};
			Add("Copy Reference", EReferenceAction::Copy);
			Add("Paste Reference", EReferenceAction::Paste);
			if (Self->Actions.LockDetails) Add("Lock Details", EReferenceAction::Lock);
			return Items;
		}});
		Line->Menu = Menu;
		Menu->SetName("ReferenceActions");
		Menu->SetToolTipText("Reference actions");
		ActionsRow->AddSlot({.Content = Menu, .Layout = {.Vertical = EMonaAlign::Center}});
		if (!ResetLabel.empty())
		{
			Reset = MNew<MButton>({.OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Clear(); },
				.Content = std::make_shared<MReferenceResetIcon>(),
				.Layout = {.Padding = {4, 2, 4, 2}}});
			Reset->SetStyleName("Tool");
			Reset->SetToolTipText(ResetLabel);
			auto Stack = MNew<MVerticalBox>({});
			Stack->AddSlot({.Content = ActionsRow, .Layout = {.Padding = {.Top = 2}}});
			Stack->AddSlot({.Content = Reset, .Placement = FMonaBoxSize::Fill(), .Layout = {.Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center}});
			Line->AddSlot({.Content = Stack});
		}
		Display(Args.Initial);
	}

	auto MObjectReference::Display(const FReferenceDisplay& State, std::string_view Hint) -> void
	{
		Current = State.Value;
		bCanClear = State.bCanClear;
		bCanLoad = State.bCanLoad;
		const auto Path = FReferencePicker::ObjectPath(Current);
		Preview->Bind(Path);
		NameLabel->SetText(State.Label == Path ? AssetPicker::GetAssetPathDisplayName(Path) : State.Label);
		const auto& Target = Path.empty() || Path == "None" ? State.Label : Path;
		Value->SetToolTipText(Hint.empty() ? Target : std::format("{}\n{}", Hint, Target));
		if (Reset) Reset->SetCollapsed(!bCanClear);
	}

	auto MObjectReference::Open() -> void
	{
		if (Value->IsOpen()) return Close();
		auto Popup = std::make_shared<MReferencePopup>();
		auto Input = Popup->Build(std::static_pointer_cast<MObjectReference>(shared_from_this()));
		Value->ShowPopup(Popup, Input);
	}

	auto MObjectReference::Close() -> void
	{
		Value->DismissPopup();
		Value->RequestFocus();
	}

	auto MObjectReference::Clear() -> void
	{
		if (!bCanClear || (IsCurrent && !IsCurrent())) return;
		FReferenceAssignment Request{Assign};
		if (FReferencePicker(Required, Empty, ContextActor, Filter).Clear(Request)) Close();
		if (!Request.Error.empty()) Error(std::move(Request.Error));
	}

	auto MObjectReference::Execute(EReferenceAction Action) -> void
	{
		if (IsCurrent && !IsCurrent()) return;
		if (Action == EReferenceAction::Lock)
		{
			if (Actions.LockDetails) Actions.LockDetails();
			return;
		}
		FReferenceAssignment Request{Assign};
		FReferencePicker Picker(Required, Empty, ContextActor, Filter);
		if (!Picker.Execute(Action, Actions, Current, Request) && !Request.Error.empty()) Error(std::move(Request.Error));
	}

	auto MObjectReference::OnDragOver(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply
	{
		return (!IsCurrent || IsCurrent()) && FReferencePicker(Required, Empty, ContextActor, Filter).Drop(Event, nullptr) ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MObjectReference::OnDrop(const FMonaGeometry& Geometry, const FMonaDragDropEvent& Event) -> FMonaReply
	{
		if (IsCurrent && !IsCurrent()) return FMonaReply::Unhandled();
		FReferenceAssignment Request{Assign};
		const bool Applied = FReferencePicker(Required, Empty, ContextActor, Filter).Drop(Event, &Request);
		if (Applied && Value->IsOpen()) Close();
		if (!Request.Error.empty()) Error(std::move(Request.Error));
		return Applied ? FMonaReply::Handled() : FMonaReply::Unhandled();
	}

	auto MObjectReference::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (Event.Has(EKeyModFlags::Control | EKeyModFlags::Super)
			&& (Event.Key == EKey::C || Event.Key == EKey::V) && !Value->IsOpen() && !Menu->IsOpen())
		{
			if (!Event.bRepeat) Execute(Event.Key == EKey::C ? EReferenceAction::Copy : EReferenceAction::Paste);
			return FMonaReply::Handled();
		}
		return FMonaReply::Unhandled();
	}
}
