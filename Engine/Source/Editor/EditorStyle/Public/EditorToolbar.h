#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaDockStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MLabel.h"
#include "Widgets/SMenuAnchor.h"
#include "EditorIcons.h"
#include "Widgets/MIconButton.h"
#include "Widgets/MonaDeclarativeSyntax.h"

namespace Durin
{
	class MEditorIcon final : public MImage
	{
	public:
		struct FArguments { EEditorIcon Icon; };
		auto Construct(FArguments Args) -> void
		{
			Icon = Args.Icon;
			OnStyleChanged();
		}
		auto SetStyleName(FName Value) -> void
		{
			if (!CanChange() || Value.IsNone() || StyleName == Value) return;
			StyleName = Value;
			OnStyleChanged();
		}

	private:
		EEditorIcon Icon;
		auto ApplyStyle(const FMonaLabelStyle& Style) -> void
		{
			SetBrush(EditorIcon(Icon, Style.Text.Foreground));
		}
		FName StyleName = "Label";

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaLabelStyle>(StyleName));
		}
	};

	class MEditorFieldHint final : public MLabel
	{
	public:
		struct FArguments { TAttribute<std::string> Text; };
		auto Construct(FArguments Args) -> void
		{
			MLabel::Construct({.Text = std::move(Args.Text), .Role = "Caption"});
		}
		auto IsSelfHitTestVisible() const -> bool override { return false; }
	};

	inline constexpr FMonaMargin PanelToolbarPadding{6, 3, 6, 3};

	class MEditorDivider final : public MImage
	{
	public:
		struct FArguments { std::optional<FMonaBrush> Style; };
		auto Construct(FArguments Args) -> void
		{
			if (Args.Style && Args.Style->IsValid()) LocalStyle = std::move(Args.Style);
			OnStyleChanged();
		}

	private:
		auto ApplyStyle(const FMonaBrush& Style) -> void
		{
			auto Divider = Style;
			Divider.ScaleTintOpacity(.5f);
			SetBrush(Divider);
		}
		std::optional<FMonaBrush> LocalStyle;

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>("Separator"));
		}
	};

	class MEditorStrip : public MHorizontalBox
	{
	public:
		struct FArguments
		{
			FName Role = "MenuBar";
			bool SquareCorners = false;
		};
		auto Construct(FArguments Args) -> void
		{
			bSquareCorners = Args.SquareCorners;
			StyleName = Args.Role;
			OnStyleChanged();
		}

	private:
		bool bSquareCorners;
		FMonaBrush Brush;
		auto ApplyStyle(const FMonaBrush& Value) -> void
		{
			auto Next = Value;
			if (bSquareCorners) Next.Shape.Radius = 0;
			if (Brush == Next) return;
			Brush = std::move(Next);
			Invalidate(EMonaInvalidateWidgetReason::Paint);
		}
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Brush.Paint(Out, Bounds, Clip);
		}
		FName StyleName = "MenuBar";

	protected:
		auto OnStyleChanged() -> void override
		{
			ApplyStyle(MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaBrush>(StyleName));
		}
	};

	class MEditorTool final : public MIconButton
	{
	public:
		struct FArguments
		{
			MONA_ARGUMENT(FMenuEntryBlock, Entry)
			MONA_ARGUMENT(EEditorIcon, Icon, EEditorIcon::Count)
			MONA_ARGUMENT(EEditorIcon, CheckedIcon, EEditorIcon::Count)
			MONA_ARGUMENT(std::string, Hint)
			MONA_ARGUMENT(std::string, CheckedHint)
			MONA_ARGUMENT(bool, TabIndicator, false)
			MONA_ATTRIBUTE(bool, Compact)
			MONA_ATTRIBUTE(bool, IsEnabled, true)
			MONA_ATTRIBUTE(bool, IsVisible, true)
			MONA_ARGUMENT(FName, LabelStyle)
			MONA_ATTRIBUTE(float, Gap, 4.f)
		};
		auto Construct(FArguments Args) -> void
		{
			Entry = std::move(Args._Entry);
			Icon = Args._Icon;
			CheckedIcon = Args._CheckedIcon == EEditorIcon::Count ? Icon : Args._CheckedIcon;
			bTabIndicator = Args._TabIndicator;
			Hint = Args._Hint;
			CheckedHint = Args._CheckedHint;
			Initialize([this] { Entry.Execute(); }, Args._LabelStyle, Args._Gap);
			Bind(Args);
		}

	private:

		auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor& override
		{
			using F = FMonaAttributeDescriptor;
			static const F Descriptor(MIconButton::GetAttributeDescriptor(), {
				F::Member<&MEditorTool::State>(),
				F::Member<&MEditorTool::Compact>(),
				F::Member<&MEditorTool::Label>(),
				F::Member<&MEditorTool::Chord>(),
				F::Member<&MEditorTool::Shortcut>()
			});
			return Descriptor;
		}

		auto Bind(const FArguments& Args) -> void
		{
			auto Read = [this, Enabled = Args._IsEnabled, Visible = Args._IsVisible] {
				if (!Visible.Get()) return FUIActionState{.bVisible = false};
				auto Value = Entry.GetState();
				Value.bEnabled = Value.bEnabled && Enabled.Get();
				return Value;
			};
			auto Apply = [this](const FUIActionState& Value) {
				SetCollapsed(!Value.bVisible);
				SetEnabled(Value.bEnabled);
				if (!bTabIndicator) SetChecked(Value.bChecked);
				const auto Id = Value.bChecked ? CheckedIcon : Icon;
				SetIcon(Id == EEditorIcon::Count ? FMonaBrush{} : EditorIcon(Id),
					Id == EEditorIcon::Play ? FName("SuccessMark") : FName{});
				UpdateText();
			};
			if (Entry.HasDynamicState() || Args._IsEnabled.IsBound() || Args._IsVisible.IsBound())
				State.Assign(*this, TAttribute<FUIActionState>::CreateLambda(std::move(Read)), Apply);
			else State.Assign(*this, Read());
			Apply(State.Get());
			Compact.Assign(*this, Args._Compact, [this](bool Value) { SetCompact(Value); });
			if (Entry.Label.IsBound())
				Label.Assign(*this, Entry.Label, [this](const std::string&) { UpdateText(); });
			if (Entry.Command)
				Chord.Assign(*this, TAttribute<FInputChord>::CreateLambda([this] { return Entry.Command->ActiveChord; }),
					[this](FInputChord) { UpdateHint(); });
			else Shortcut.Assign(*this, Entry.Shortcut, [this](const std::string&) { UpdateHint(); });
		}

		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			if (!bTabIndicator || !State.Get().bChecked) return MIconButton::OnPaint(Out, Bounds, Clip);
			const auto& Dock = MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaDockStyle>("Dock");
			Dock.Foreground.Background.Paint(Out, Bounds, Clip);
			MIconButton::OnPaint(Out, Bounds, Clip);
			Bounds.Max.y = std::min(Bounds.Max.y, Bounds.Min.y + 2.f);
			Dock.Active.Paint(Out, Bounds, Clip);
		}

		auto UpdateText() -> void
		{
			const bool Checked = State.Get().bChecked;
			auto Text = Entry.Label.IsBound() ? Label.Get() : Entry.GetLabel(Checked);
			if (GetCaption() != Text) SetName(FName(Text));
			SetCaption(std::move(Text), Compact.Get());
			UpdateHint();
		}

		auto UpdateHint() -> void
		{
			const auto& Tip = State.Get().bChecked && !CheckedHint.empty() ? CheckedHint : Hint;
			SetToolTipText(Tip.empty() ? GetCaption() : Tip, Entry.Command ? Chord.Get().ToString() : Shortcut.Get());
		}

		FMenuEntryBlock Entry;
		EEditorIcon Icon, CheckedIcon;
		bool bTabIndicator = false;
		std::string Hint, CheckedHint;
		TMonaAttribute<FUIActionState, EMonaInvalidateWidgetReason::None, true> State;
		TMonaAttribute<bool> Compact;
		TMonaAttribute<std::string> Label, Shortcut;
		TMonaAttribute<FInputChord> Chord;
	};
}
