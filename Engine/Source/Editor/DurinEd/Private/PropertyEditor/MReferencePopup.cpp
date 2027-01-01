#include "PropertyEditor/MReferencePopup.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaCoreStyle.h"

#include "DObject/Class.h"
#include "EditorIcons.h"
#include "PropertyEditor/MObjectReference.h"
#include "Rendering/StaticTextureDisplaySource.h"
#include "Widgets/MSearchBox.h"
#include "Widgets/MBorder.h"
#include "Widgets/MButton.h"
#include "Widgets/MEditableText.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"
#include "Widgets/MSeparator.h"

namespace Durin::PropertyEditor
{
	static auto TypeIcon(std::string_view Type) -> FMonaBrush
	{
		if (Type.contains("Actor")) return EditorIcon(EEditorIcon::Actor, 0xffeed18a);
		if (Type.contains("Mesh")) return EditorIcon(EEditorIcon::Mesh, 0xffffad85);
		if (Type.contains("World")) return EditorIcon(EEditorIcon::Level, 0xff8fc4ff);
		if (Type.contains("Material")) return EditorIcon(EEditorIcon::File, 0xff93db86);
		if (Type.contains("Texture")) return EditorIcon(EEditorIcon::Grid, 0xffcd9df0);
		return EditorIcon(EEditorIcon::File, 0xffb8b8b8);
	}

	auto MReferencePreview::Construct(FArguments Args) -> void
	{
		Size = Args.Size;
		Type = Args.Required ? Args.Required->GetQualifiedName().ToString() : "";
		Icon = TypeIcon(Type);
	}

	auto MReferencePreview::Bind(std::string_view Text) -> void
	{
		FTopLevelAssetPath Next;
		if (!FTopLevelAssetPath::TryCreate(Text, Next)) Next = {};
		if (Path == Next) return;
		Path = std::move(Next);
		ResetPreview();
		Icon = TypeIcon(Type);
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MReferencePreview::ResetPreview() -> void
	{
		Timer.Cancel();
		CatalogRevision.reset();
		Thumbnail.reset();
		Image.reset();
		if (IsMounted() && Path.IsValid())
			Timer = RegisterActiveTimer(.1, [this](double, float) {
				RefreshTexture();
				return EMonaActiveTimerReturn::Continue;
			});
	}

	auto MReferencePreview::RefreshTexture() -> void
	{
		if (!GetArrangedGeometry().IsArranged())
		{
			CatalogRevision.reset();
			Thumbnail.reset();
			Image.reset();
			return;
		}
		const auto Revision = GetAssetCatalogRevision();
		if (CatalogRevision != Revision)
		{
			CatalogRevision = Revision;
			auto Entry = FindAssetExact(Path);
			if (!Entry)
			{
				Thumbnail.reset();
				Image.reset();
				Icon = TypeIcon(Type);
			}
			else
			{
				Icon = TypeIcon(Entry.Asset->AssetClassName);
				if (Thumbnail) Thumbnail->SetAsset(*Entry.Asset);
				else Thumbnail.emplace(*Entry.Asset);
			}
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		if (!Thumbnail) return;
		const auto View = Thumbnail->AccessTexture();
		if (FStaticTextureDisplaySource::Update(Image, View.State == EAssetThumbnailState::Ready ? View.Texture : nullptr))
			Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MReferencePreview::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto Center = (Bounds.Min + Bounds.Max) * .5f;
		const auto Half = std::min({Size, Bounds.Max.x - Bounds.Min.x, Bounds.Max.y - Bounds.Min.y}) * .5f;
		const FVector2f Extent{Half, Half};
		if (Image) Out.push_back({{Center - Extent, Center + Extent}, Clip, 0xffffffff, Image});
		else
		{
			MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaEditableStyle>("Editable").Frame.Resolve(*this).Paint(Out, {Center - Extent, Center + Extent}, Clip);
			Icon.Paint(Out, {Center - Icon.Size * .5f, Center + Icon.Size * .5f}, Clip, GetSurfaceScale());
		}
	}

	auto MReferencePopup::Build(const std::shared_ptr<MObjectReference>& Owner) -> std::shared_ptr<MEditableText>
	{
		Field = Owner;
		const auto Weak = std::weak_ptr(std::static_pointer_cast<MReferencePopup>(shared_from_this()));
		auto Changed = [Weak] { if (auto Self = Weak.lock()) Self->RequestWidgetUpdate(); };
		Picker = std::make_unique<FReferencePicker>(Owner->Required, Owner->Empty, Owner->ContextActor, Owner->Filter, Changed);
		auto Search = MNew<MSearchBox>(MSearchBox::FArguments{}
			.SearchIcon(EditorIcon(EEditorIcon::Search)).ClearIcon(EditorIcon(EEditorIcon::Close))
			.HintText(Picker->IsActorPicker() ? "Search actors…" : "Search assets…")
			.OnTextChanged([Changed](std::string_view) { Changed(); }));
		Input = Search->GetInput();
		Input->SetKeepDraftOnFocusLoss(true);
		Results = MNew<MSizeBox>({});
		Status = MNew<MEllipsisLabel>({.Text = "", .Role = "Caption"});
		auto Body = MNew<MVerticalBox>({});
		Body->AddSlot({.Content = Search, .Layout = {.Padding = {6, 6, 6, 5}}});
		Body->AddSlot({.Content = Results, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {3, 0, 3, 0}}});
		auto Divider = MNew<MSizeBox>({.Height = {.Override = 1}, .Content = MNew<MSeparator>({})});
		Body->AddSlot({.Content = Divider});
		Body->AddSlot({.Content = Status, .Layout = {.Padding = {7, 2, 7, 2}}});
		auto Frame = MNew<MBorder>({});
		Frame->SetContent(Body);
		SetContent(Frame);
		SetConstraints({.Override = 384}, {.Limits = {.Min = 130, .Max = 414}});
		Refresh();
		return Input;
	}

	auto MReferencePopup::Refresh() -> void
	{
		auto Owner = Field.lock();
		if (!Owner) return;
		const bool Clear = Owner->bCanClear && Input->GetCurrentText().empty();
		if (!Picker->Update(Input->GetCurrentText()) && Clear == bClearRow) return;
		const auto Choices = Picker->Choices();
		const bool Actors = Picker->IsActorPicker();
		const auto Current = FReferencePicker::ObjectPath(Owner->Current);
		bClearRow = Clear;
		List = MNew<MScrollBox>({});
		Rows.clear();
		Active = bClearRow && !Choices.empty() ? 1 : 0;
		const auto Weak = std::weak_ptr(std::static_pointer_cast<MReferencePopup>(shared_from_this()));
		auto Add = [&](const std::shared_ptr<MWidget>& Content, std::shared_ptr<MEllipsisLabel> Path = {}) {
			auto Row = MNew<MButton>({.OnClick = [Weak, Index = Rows.size(), Source = std::weak_ptr(List)] {
				if (auto Self = Weak.lock(); Self && Source.lock() == Self->List) Self->Choose(Index);
			}, .Content = Content, .Layout = {.Padding = {6, 3, 6, 3}}});
			Row->SetStyleName("Tool");
			List->AddSlot({.Content = Row});
			Rows.push_back({Row, std::move(Path)});
		};
		if (bClearRow) Add(MNew<MLabel>({.Text = Owner->Reset ? Owner->ResetLabel : "None", .Role = "Caption"}));
		for (const auto& Choice : Choices)
		{
			auto Line = MNew<MHorizontalBox>({});
			auto Preview = MNew<MReferencePreview>({.Size = 40, .Required = Owner->Required});
			if (!Actors) Preview->Bind(Choice.Path);
			Line->AddSlot({.Content = Preview, .Layout = {.Padding = {.Right = 8}, .Vertical = EMonaAlign::Center}});
			auto Text = MNew<MVerticalBox>({});
			Text->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Choice.Name, .Role = "Label", .Align = EMonaAlign::Start, .Padding = 1})});
			const auto Path = Actors ? Choice.Path : Choice.Path.substr(0, Choice.Path.rfind('.'));
			auto Location = MNew<MEllipsisLabel>({.Text = Path, .Role = "Caption", .Align = EMonaAlign::Start, .Padding = 1});
			Location->SetMiddleEllipsis(true, '/');
			Text->AddSlot({.Content = Location});
			Line->AddSlot({.Content = Text, .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
			if (Choice.Path == Current)
			{
				Active = Rows.size();
				Line->AddSlot({.Content = MNew<MImage>({.Brush = EditorIcon(EEditorIcon::Checked)}), .Layout = {.Vertical = EMonaAlign::Center}});
			}
			Add(Line, Location);
		}
		if (Choices.empty()) List->AddSlot({.Content = MNew<MLabel>({.Text = "No matches", .Role = "Caption"})});
		Results->SetContent(List);
		Highlight(Active);
		Status->SetStyleName("Caption");
		Status->SetText(Picker->IsTruncated() ? std::format("First {} matches · Refine your search", Choices.size())
			: std::format("{} {}{}", Choices.size(), Actors ? "actor" : "asset", Choices.size() == 1 ? "" : "s"));
	}

	auto MReferencePopup::FRow::SetHighlighted(bool Highlighted) const -> void
	{
		Button->SetStyleName(Highlighted ? "CheckedTool" : "Tool");
		if (Path) Path->SetStyleName(Highlighted ? "Status" : "Caption");
	}

	auto MReferencePopup::Highlight(size_t Index) -> void
	{
		if (Index >= Rows.size()) return;
		Rows[Active].SetHighlighted(false);
		Active = Index;
		Rows[Active].SetHighlighted(true);
		List->RevealRow(Active);
	}

	auto MReferencePopup::Choose(size_t Index) -> void
	{
		auto Owner = Field.lock();
		if (!Owner || Index >= Rows.size() || (Owner->IsCurrent && !Owner->IsCurrent())) return;
		FReferenceAssignment Request{Owner->Assign};
		const bool Applied = bClearRow && Index == 0 ? Owner->bCanClear && Picker->Clear(Request)
			: Picker->Choose(Index - size_t(bClearRow), Request);
		if (Applied) Owner->Close();
		else
		{
			Status->SetStyleName("ErrorText");
			Status->SetText(Request.Error.empty() ? "Could not assign this reference" : Request.Error);
			if (!Request.Error.empty()) Owner->Error(std::move(Request.Error));
			Input->RequestFocus();
		}
	}

	auto MReferencePopup::OnPreviewKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (Event.IsCancel() || (Event.Key == EKey::Tab))
		{
			if (auto Owner = Field.lock()) Owner->Close();
		}
		else if (Event.IsSubmit())
		{
			if (!Event.bRepeat) Choose(Active);
		}
		else if ((Event.Key == EKey::Down || Event.Key == EKey::Up))
		{
			if (Event.Key == EKey::Down) Highlight(Active + 1);
			else if (Active) Highlight(Active - 1);
		}
		else return FMonaReply::Unhandled();
		return FMonaReply::Handled();
	}
}
