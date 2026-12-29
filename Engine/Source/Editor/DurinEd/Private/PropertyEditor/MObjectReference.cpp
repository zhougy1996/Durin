#include "PropertyEditor/MObjectReference.h"

#include "PropertyEditor/MReferencePopup.h"
#include "EditorIcons.h"
#include "Misc/Clipboard.h"
#include "Widgets/MControls.h"

namespace Durin::PropertyEditor
{
	class MReferenceResetIcon final : public TMonaStyled<MImage, &FMonaStyles::InfoMark>
	{
	public:
		MReferenceResetIcon() { InitializeStyle({}); }

	private:
		auto ApplyStyle(const FMonaBrush& Style) -> void override
		{
			SetBrush(EditorIcon(EEditorIcon::Reset, Style.Tint));
		}
	};

	class MReferenceLine final : public MHorizontalBox
	{
	public:
		std::shared_ptr<MSizeBox> Preview = std::make_shared<MSizeBox>();
		std::shared_ptr<MHorizontalBox> Tools = std::make_shared<MHorizontalBox>();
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

	class MReferenceField final : public TMonaStyled<MPressable, &FMonaStyles::Combo>
	{
	public:
		explicit MReferenceField(std::function<void()> InOpen) : Open(std::move(InOpen)) { InitializeStyle({}); }
		using MWidget::ShowPopup;
		using MWidget::DismissPopup;
		auto IsOpen() const -> bool { return bool(GetOpenPopup()); }
		std::shared_ptr<MImage> Arrow = std::make_shared<MImage>();
	private:
		auto ApplyStyle(const FMonaComboStyle& Style) -> void override
		{
			ApplyFrame(Style.Button.Frame);
			Arrow->SetBrush(Style.Arrow.Normal);
		}
		auto Activate(EMonaInputSource) -> void override { Open(); }
		std::function<void()> Open;
	};

	auto MObjectReference::Create(std::string Label, const DClass* Required, const FReferenceDisplay& Initial,
		FAssign Assign, std::function<void()> OnLoad, std::function<void(std::string)> Error,
		TObjectKey<AActor> ContextActor, std::function<bool()> IsCurrent, FReferenceActions Actions,
		FReferenceAssetFilter Filter, FReferencePresentation Presentation) -> std::shared_ptr<MObjectReference>
	{
		auto Row = std::make_shared<MObjectReference>();
		Row->Required = Required;
		Row->Filter = std::move(Filter);
		Row->ContextActor = ContextActor;
		Row->IsCurrent = std::move(IsCurrent);
		if (!Actions.Copy) Actions.Copy = Clipboard::Copy;
		if (!Actions.Paste) Actions.Paste = Clipboard::Paste;
		Row->Actions = std::move(Actions);
		Row->Assign = std::move(Assign);
		Row->Error = std::move(Error);
		Row->Load = std::move(OnLoad);
		Row->Empty = std::visit([](const auto& Ref) -> FReferenceValue {
			return std::decay_t<decltype(Ref)>{};
		}, Initial.Value);
		const auto Weak = std::weak_ptr(Row);
		if (!Label.empty()) Row->AddChild(std::make_shared<MEllipsisLabel>(Label));
		auto Line = std::make_shared<MReferenceLine>();
		Row->AddChild(Line);
		Row->Value = std::make_shared<MReferenceField>([Weak] { if (auto Self = Weak.lock()) Self->Open(); });
		auto Content = std::make_shared<MHorizontalBox>();
		const bool HasCaption = !Presentation.Caption.empty();
		if (HasCaption) Line->CompactSize = 32.f;
		const float Size = HasCaption ? 48.f : (Label.empty() ? 40.f : 24.f);
		Row->Preview = std::make_shared<MReferencePreview>(Size, Required);
		Line->Preview->SetContent(Row->Preview);
		Content->AddChild(Line->Preview, {}, {.Padding = {.Right = 5}, .Vertical = EMonaAlign::Center});
		Row->NameLabel = std::make_shared<MEllipsisLabel>("");
		Row->NameLabel->SetMiddleEllipsis(true, '_');
		std::shared_ptr<MWidget> Text = Row->NameLabel;
		if (HasCaption)
		{
			auto Stack = std::make_shared<MVerticalBox>();
			Stack->AddChild(Row->NameLabel);
			Stack->AddChild(std::make_shared<MEllipsisLabel>(Presentation.Caption, &FMonaStyles::Caption));
			Text = Stack;
		}
		Content->AddChild(Text, FMonaBoxSize::Fill(), {.Vertical = EMonaAlign::Center});
		Content->AddChild(Row->Value->Arrow, {}, {.Padding = {3, 0, 5, 0}, .Vertical = EMonaAlign::Center});
		Row->Value->SetContent(Content, {.Padding = {2, 2, 2, 2}});
		Line->AddChild(Row->Value, FMonaBoxSize::Fill());
		const bool Actors = FReferencePicker(Required, Row->Empty, ContextActor, Row->Filter).IsActorPicker();
		auto Tool = [&](EEditorIcon Icon, const char* Hint, EReferenceAction Action) {
			auto Execute = [Weak, Action] { if (auto Self = Weak.lock()) Self->Execute(Action); };
			Line->Commands.push_back({Hint, {.Execute = Execute}});
			auto Button = MNew<MButton>({.OnClick = Execute,
				.Content = std::make_shared<MImage>(EditorIcon(Icon)), .Layout = {.Padding = {4, 4, 4, 4}}});
			Button->SetStyleRole(&FMonaStyles::Tool);
			Button->SetName(Hint);
			Button->SetToolTipText(Action == EReferenceAction::UseSelected && !Actors
				? "Use the first compatible asset selected in the Content Browser" : Hint);
			Line->Tools->AddChild(Button);
		};
		if (Actors ? bool(Row->Actions.SelectedActor) : bool(Row->Actions.SelectedAssets))
			Tool(EEditorIcon::Back, "Use Selected", EReferenceAction::UseSelected);
		if (Actors ? bool(Row->Actions.FocusActor) : bool(Row->Actions.RevealAsset))
			Tool(EEditorIcon::Locate, Actors ? "Focus Actor" : "Browse to Target", EReferenceAction::Browse);

		auto ActionsRow = Presentation.ResetLabel.empty() ? Line : std::make_shared<MHorizontalBox>();
		ActionsRow->AddChild(Line->Tools, {}, {.Vertical = EMonaAlign::Center});
		Row->ResetLabel = std::move(Presentation.ResetLabel);
		Row->Menu = SMenuAnchor::CreateMenu("…", [Weak, Host = std::weak_ptr(Line)] {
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
		});
		Line->Menu = Row->Menu;
		Row->Menu->SetName("ReferenceActions");
		Row->Menu->SetToolTipText("Reference actions");
		ActionsRow->AddChild(Row->Menu, {}, {.Vertical = EMonaAlign::Center});
		if (!Row->ResetLabel.empty())
		{
			Row->Reset = MNew<MButton>({.OnClick = [Weak] { if (auto Self = Weak.lock()) Self->Clear(); },
				.Content = std::make_shared<MReferenceResetIcon>(),
				.Layout = {.Padding = {4, 2, 4, 2}}});
			Row->Reset->SetStyleRole(&FMonaStyles::Tool);
			Row->Reset->SetToolTipText(Row->ResetLabel);
			auto Stack = std::make_shared<MVerticalBox>();
			Stack->AddChild(ActionsRow, {}, {.Padding = {.Top = 2}});
			Stack->AddChild(Row->Reset, FMonaBoxSize::Fill(), {.Horizontal = EMonaAlign::End, .Vertical = EMonaAlign::Center});
			Line->AddChild(Stack);
		}
		Row->Display(Initial);
		return Row;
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

	auto MObjectReference::OnDragOver(const FMonaDragDropEvent& Event) -> bool
	{
		return (!IsCurrent || IsCurrent()) && FReferencePicker(Required, Empty, ContextActor, Filter).Drop(Event, nullptr);
	}

	auto MObjectReference::OnDrop(const FMonaDragDropEvent& Event) -> bool
	{
		if (IsCurrent && !IsCurrent()) return false;
		FReferenceAssignment Request{Assign};
		const bool Applied = FReferencePicker(Required, Empty, ContextActor, Filter).Drop(Event, &Request);
		if (Applied && Value->IsOpen()) Close();
		if (!Request.Error.empty()) Error(std::move(Request.Error));
		return Applied;
	}

	auto MObjectReference::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (Event.Type == EMonaInput::KeyDown && Event.Has(EKeyModFlags::Control | EKeyModFlags::Super)
			&& (Event.Key == EKey::C || Event.Key == EKey::V) && !Value->IsOpen() && !Menu->IsOpen())
		{
			if (!Event.bRepeat) Execute(Event.Key == EKey::C ? EReferenceAction::Copy : EReferenceAction::Paste);
			return {.bHandled = true};
		}
		return {};
	}
}
