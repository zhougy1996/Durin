#include "Widgets/MEditableText.h"
#include "Styling/MonaEditableStyle.h"
#include "Styling/MonaTextStyle.h"
#include "Styling/MonaCoreStyle.h"
#include "Widgets/MTextBlock.h"

#include "Fonts/MonaTextMetrics.h"
#include "Rendering/MonaDrawElements.h"
#include "Misc/StringConvert.h"
#include "Misc/Clipboard.h"

namespace Durin
{
	static auto SingleLine(std::string Text) -> std::string
	{
		std::erase_if(Text, [](char Ch) { return Ch == '\r' || Ch == '\n'; });
		return Text;
	}

	struct MTextEntry::FDraft
	{
		struct FState
		{
			std::string Text;
			size_t Anchor = 0, Caret = 0;
			bool Leading = false;
		};
		explicit FDraft(std::string Text, bool SelectAll = false)
		{
			const size_t End = Text.size();
			Current = {std::move(Text), SelectAll ? 0 : End, End};
		}

		FState Current;
		std::string Baseline;
		std::vector<FState> Undo, Redo;
		bool Selecting = false, Invalid = false;
		bool bShowCaret = true;
		Mona::FTextLine Line;
		std::optional<FState> BeforeComposition;
		size_t MarkBegin = 0, MarkEnd = 0;
		float Scroll = 0;
		FMonaTextStyle Metrics;

		auto Measure(const FMonaEditableStyle& Edit) -> FVector2f
		{
			const auto& Style = Edit.Label;
			if (Line.Run && Line.Run->IsCurrent() && Metrics.SameMetrics(Style.Text))
				return DesiredSize(Edit);
			Metrics = Style.Text;
			Line.Shape(Current.Text, Style.Text);
			Current.Caret = Line.Run->Stop(Current.Caret)->Byte;
			Current.Anchor = Line.Run->Stop(Current.Anchor)->Byte;
			return DesiredSize(Edit);
		}

		auto DesiredSize(const FMonaEditableStyle& Edit) const -> FVector2f
		{
			const auto& Style = Edit.Label;
			return Line.Run->Size + Style.Insets() * 2.f + FVector2f{Edit.Caret.Size.x * 2, 0};
		}

		auto Remember(FState Before) -> void
		{
			if (Undo.size() == 64) Undo.erase(Undo.begin());
			Undo.push_back(std::move(Before));
			Redo.clear();
		}

		auto Replace(std::string_view Insert, std::optional<size_t> Other = {}) -> void
		{
			const size_t Anchor = Other.value_or(Current.Anchor);
			const size_t From = std::min(Anchor, Current.Caret);
			const size_t To = std::max(Anchor, Current.Caret);
			if (From == To && Insert.empty()) return;
			Remember(Current);
			Current.Text.replace(From, To - From, Insert);
			Current.Anchor = Current.Caret = From + Insert.size();
			Current.Leading = false;
		}

		auto Command(const FMonaKeyEvent& Event) -> bool
		{
			auto& [Text, Anchor, Caret, Leading] = Current;
			const auto Key = Event.Key;
			const bool Shift = Event.Has(EKeyModFlags::Shift);
			if (Event.Has(EKeyModFlags::Control | EKeyModFlags::Super))
			{
				if (Key == EKey::A)
				{
					Anchor = 0;
					Caret = Text.size();
					Leading = false;
					return true;
				}
				if (Key == EKey::C || Key == EKey::X)
				{
					const auto [First, Last] = std::minmax(Anchor, Caret);
					if (First != Last && Clipboard::Copy(Text.substr(First, Last - First)) && Key == EKey::X)
						Replace({});
					return true;
				}
				if (Key == EKey::V)
				{
					if (auto Paste = Clipboard::Paste())
					{
						auto Insert = SingleLine(std::move(*Paste));
						if (!Insert.empty()) Replace(Insert);
					}
					return true;
				}
				if (Key != EKey::Z && Key != EKey::Y) return false;
				const bool Forward = Key == EKey::Y || Shift;
				auto& From = Forward ? Redo : Undo;
				auto& To = Forward ? Undo : Redo;
				if (!From.empty())
				{
					To.push_back(std::move(Current));
					Current = std::move(From.back());
					From.pop_back();
				}
				return true;
			}
			const auto It = Line.Run->Stop(Caret);
			const size_t Left = It == Line.Run->GetCaretStops().begin() ? 0 : std::prev(It)->Byte;
			const size_t Right = std::next(It) == Line.Run->GetCaretStops().end() ? Text.size() : std::next(It)->Byte;
			switch (Key)
			{
			case EKey::Home: Caret = 0; Leading = true; break;
			case EKey::End: Caret = Text.size(); Leading = false; break;
			case EKey::Left:
			case EKey::Right:
			{
				const bool Forward = Key == EKey::Right;
				auto Next = Line.Run->MoveVisual({Caret, Leading}, Forward);
				if (!Shift && Caret != Anchor)
				{
					const bool AnchorOnRight = Line.Run->Caret({Anchor}) > Line.Run->Caret({Caret, Leading});
					Next = AnchorOnRight == Forward ? Mona::FTextLocation{Anchor} : Mona::FTextLocation{Caret, Leading};
				}
				Caret = Next.Byte;
				Leading = Next.Leading;
				break;
			}
			case EKey::Backspace:
			case EKey::Delete:
				Replace({}, Caret != Anchor ? Anchor : Key == EKey::Backspace ? Left : Right);
				return true;
			default: return false;
			}
			if (!Shift) Anchor = Caret;
			return true;
		}
	};

	auto MTextEntry::ApplyStyle(const FMonaEditableStyle& Style) -> void
	{
		if (EditStyle == Style) return;
		const bool Resize = Draft && EditStyle.Caret.Size.x != Style.Caret.Size.x;
		EditStyle = Style;
		ApplyLabel(Style.Label);
		Invalidate(Resize ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
	}

	auto MTextEntry::BeginText(std::string Initial, bool SelectAll) -> void
	{
		if (Draft) return;
		Draft = std::make_shared<FDraft>(std::move(Initial), SelectAll);
		Draft->Baseline = Draft->Current.Text;
		RestartBlink();
		Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
	}

	auto MTextEntry::ReplaceDraft(std::string Text) -> void
	{
		if (!CanChange()) return;
		Text = SingleLine(std::move(Text));
		const bool Changed = Text != GetCurrentText();
		auto Next = std::make_shared<FDraft>(std::move(Text));
		Next->Baseline = Draft ? Draft->Baseline : GetText();
		Draft = std::move(Next);
		RestartBlink();
		Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
		if (Changed && OnTextChanged) OnTextChanged(GetCurrentText());
	}

	auto MTextEntry::GetDraft() const -> std::string_view
	{
		if (!Draft) return {};
		return Draft->BeforeComposition ? Draft->BeforeComposition->Text : Draft->Current.Text;
	}

	auto MTextEntry::GetInputText() const -> std::string_view
	{
		return Draft ? std::string_view(Draft->Current.Text) : GetCurrentText();
	}

	static auto NativeRange(std::string_view Text, size_t A, size_t B) -> FTextInputRange
	{
		const auto [First, Last] = std::minmax(A, B);
		return {Mona::ToUTF16(Text, First), Mona::ToUTF16(Text.substr(First), Last - First)};
	}

	auto MTextEntry::GetSelectionRange() const -> FTextInputRange
	{
		if (!Draft) return {Mona::ToUTF16(GetText(), GetText().size()), 0};
		const auto& State = Draft->Current;
		return NativeRange(State.Text, State.Anchor, State.Caret);
	}

	auto MTextEntry::GetMarkedRange() const -> std::optional<FTextInputRange>
	{
		if (!Draft || !Draft->BeforeComposition) return {};
		return NativeRange(Draft->Current.Text, Draft->MarkBegin, Draft->MarkEnd);
	}

	auto MTextEntry::GetTextBounds(FTextInputRange Range) const -> FTextInputBounds
	{
		const auto Geometry = GetArrangedGeometry();
		auto Origin = GetStyle().Insets();
		float Width = EditStyle.Caret.Size.x;
		float Height = GetStyle().Text.FontSize;
		if (Draft)
		{
			Draft->Measure(EditStyle);
			const auto Text = GetInputText();
			const auto Begin = Mona::FromUTF16(Text, Range.Start);
			const auto End = Begin + Mona::FromUTF16(Text.substr(Begin), Range.Length);
			float X = Draft->Line.Run->Caret({Begin, Begin == Draft->Current.Caret && Draft->Current.Leading});
			if (End > Begin)
			{
				const auto Spans = Draft->Line.Run->SelectionSpans(Begin, End);
				if (!Spans.empty())
				{
					X = Spans.front().Left;
					Width = Spans.back().Right - X;
				}
			}
			Origin.x += X - Draft->Scroll;
			Height = Draft->Line.Run->Size.y;
		}
		const auto Box = Geometry.LocalToSurfaceRect({Origin, Origin + FVector2f{Width, Height}});
		const auto TopLeft = Geometry.SurfaceToPixels(Box.Min);
		const auto Size = Geometry.SurfaceToPixels(Box.Max - Box.Min);
		return {TopLeft.x, TopLeft.y, std::max(Size.x, 1.f), std::max(Size.y, 1.f)};
	}

	auto MTextEntry::GetCharacterIndex(float X, float Y) const -> size_t
	{
		if (!Draft) return GetSelectionRange().Start;
		Draft->Measure(EditStyle);
		const auto Geometry = GetArrangedGeometry();
		const auto Local = Geometry.SurfaceToLocal(Geometry.PixelsToSurface({X, Y}));
		return Mona::ToUTF16(GetInputText(), Draft->Line.Run->HitTest(Local.x - GetStyle().Insets().x + Draft->Scroll).Byte);
	}

	auto MTextEntry::ReplaceInput(std::string_view Text, std::optional<FTextInputRange> Range) -> bool
	{
		if (!HasFocus() || !IsTextInputActive() || !CanChange()) return false;
		if (!Draft) BeginText(GetText(), false);
		auto& State = Draft->Current;
		const bool Marked = Draft->BeforeComposition.has_value();
		if (!Marked) Draft->BeforeComposition = State;
		State.Leading = false;
		if (Range)
		{
			Draft->Measure(EditStyle);
			auto First = Mona::FromUTF16(State.Text, Range->Start);
			auto Last = First + Mona::FromUTF16(std::string_view(State.Text).substr(First), Range->Length);
			State.Anchor = Draft->Line.Run->Stop(First)->Byte;
			State.Caret = Draft->Line.Run->Stop(Last)->Byte;
		}
		else if (Marked)
		{
			State.Anchor = Draft->MarkBegin;
			State.Caret = Draft->MarkEnd;
		}
		Draft->MarkBegin = std::min(State.Anchor, State.Caret);
		Draft->MarkEnd = Draft->MarkBegin + Text.size();
		State.Text.replace(Draft->MarkBegin, std::max(State.Anchor, State.Caret) - Draft->MarkBegin, Text);
		Draft->Line.Run.reset();
		return true;
	}

	auto MTextEntry::SetMarkedText(std::string Text, FTextInputRange Selection,
		std::optional<FTextInputRange> Replacement) -> void
	{
		Text = SingleLine(std::move(Text));
		if (!ReplaceInput(Text, Replacement)) return;
		auto& State = Draft->Current;
		const auto Offset = Mona::FromUTF16(Text, Selection.Start);
		State.Anchor = Draft->MarkBegin + Offset;
		State.Caret = State.Anchor + Mona::FromUTF16(std::string_view(Text).substr(Offset), Selection.Length);
		RestartBlink();
		Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
	}

	auto MTextEntry::CommitText(std::string Text, std::optional<FTextInputRange> Replacement) -> void
	{
		// A native key command can also arrive as a text commit after the deletion.
		if (Text == "\b" || Text == "\x7f") return;
		if (!ReplaceInput(SingleLine(std::move(Text)), Replacement)) return;
		auto& State = Draft->Current;
		auto Before = std::move(*Draft->BeforeComposition);
		Draft->BeforeComposition.reset();
		State.Anchor = State.Caret = Draft->MarkEnd;
		const bool Changed = Before.Text != State.Text;
		if (Changed) Draft->Remember(std::move(Before));
		else Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
		FinishEdit(Changed);
	}

	auto MTextEntry::CancelComposition() -> void
	{
		if (!Draft || !Draft->BeforeComposition) return;
		Draft->Current = std::move(*Draft->BeforeComposition);
		Draft->BeforeComposition.reset();
		Draft->Line.Run.reset();
		Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
	}

	auto MTextEntry::HasValidationError() const -> bool { return Draft && Draft->Invalid; }

	auto MTextEntry::CancelText() -> void
	{
		const bool Changed = Draft && GetDraft() != GetText();
		Draft.reset();
		Blink.Cancel();
		if (CanChange()) Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
		if (Changed && OnTextChanged) OnTextChanged(GetCurrentText());
	}

	auto MTextEntry::ComputeDesiredSize() const -> FVector2f
	{
		auto Size = Draft ? Draft->Measure(EditStyle) : MTextBlock::ComputeDesiredSize();
		// An empty field has no shaped run but still needs a full line for the caret and hit target.
		const auto& Label = EditStyle.Label;
		const float Height = Label.Text.LineHeight > 0 ? Label.Text.LineHeight : Label.Text.FontSize;
		Size.y = std::max(Size.y, Height + 2 * Label.Padding);
		return Size;
	}

	auto MTextEntry::OnFocusReceived(const FMonaGeometry& Geometry, const FMonaFocusEvent& Event) -> FMonaReply
	{
		if (!Draft) return FMonaReply::Unhandled();
		RestartBlink();
		return FMonaReply::Handled();
	}

	auto MTextEntry::OnFocusLost(const FMonaFocusEvent& Event) -> void
	{
		if (!Draft) return;
		if (Draft->BeforeComposition) CancelComposition();
		Draft->Selecting = false;
		if (bKeepDraftOnFocusLoss) Blink.Cancel();
		else if (Event.FocusCause == EMonaFocusCause::Cancel) CancelText();
		else CommitDraft(EMonaTextCommit::FocusTransfer);
	}

	auto MTextEntry::OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void
	{
		if (!Draft || !Draft->Selecting) return;
		Draft->Selecting = false;
		if (!bKeepDraftOnFocusLoss) CancelText();
		else if (HasFocus()) RestartBlink();
	}

	auto MTextEntry::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (!Draft) return FMonaReply::Unhandled();
		if (Draft->BeforeComposition)
		{
			if (Event.IsCancel()) CancelComposition();
			return FMonaReply::Handled();
		}
		if (Event.IsCancel())
		{
			CancelText();
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		if (Event.IsSubmit())
		{
			CommitDraft(Event.Action == EMonaAction::Accept ? EMonaTextCommit::Accept : EMonaTextCommit::Enter);
			return FMonaReply::Handled().ReleaseMouseCapture();
		}
		Draft->Measure(EditStyle);
		auto& State = Draft->Current;
		const auto Before = State.Text;
		if (!Draft->Command(Event)) return FMonaReply::Unhandled();
		FinishEdit(Before != State.Text);
		return FMonaReply::Handled();
	}

	auto MTextEntry::OnKeyChar(const FMonaGeometry& Geometry, const FMonaTextEvent& Event) -> FMonaReply
	{
		if (!Draft) return FMonaReply::Unhandled();
		if (Draft->BeforeComposition) return FMonaReply::Handled();
		const auto Code = Event.Codepoint;
		if (Code < 32 || (Code >= 127 && Code <= 159) || Code == 0x2028 || Code == 0x2029) return FMonaReply::Handled();
		const auto Before = Draft->Current.Text;
		Draft->Replace(StringUtils::CodepointToUtf8(Code));
		FinishEdit(Before != Draft->Current.Text);
		return FMonaReply::Handled();
	}

	auto MTextEntry::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (!Draft) return FMonaReply::Unhandled();
		if (Draft->BeforeComposition) CancelComposition();
		PlaceCaret(Geometry, Event);
		Draft->Current.Anchor = Draft->Current.Caret;
		Draft->Selecting = true;
		return FMonaReply::Handled().SetUserFocus(shared_from_this()).CaptureMouse(shared_from_this());
	}

	auto MTextEntry::OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (!Draft || !Draft->Selecting) return FMonaReply::Unhandled();
		PlaceCaret(Geometry, Event);
		return FMonaReply::Handled();
	}

	auto MTextEntry::OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left || !HasCapture()) return FMonaReply::Unhandled();
		if (!Draft || !Draft->Selecting) return FMonaReply::Handled().ReleaseMouseCapture();
		PlaceCaret(Geometry, Event);
		Draft->Selecting = false;
		return FMonaReply::Handled().ReleaseMouseCapture();
	}

	auto MTextEntry::PlaceCaret(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> void
	{
		Draft->Measure(EditStyle);
		auto& State = Draft->Current;
		const auto Local = Geometry.SurfaceToLocal(Event.Position);
		const auto X = Local.x - GetStyle().Insets().x + Draft->Scroll;
		const auto Hit = Draft->Line.Run->HitTest(X);
		State.Caret = Hit.Byte;
		State.Leading = Hit.Leading;
		RestartBlink();
		Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MTextEntry::CommitDraft(EMonaTextCommit Reason) -> void
	{
		auto Editing = Draft;
		const auto& State = Editing->Current;
		const bool Accepted = State.Text == Editing->Baseline || AcceptText(State.Text, Reason);
		if (Editing == Draft)
		{
			if (Accepted || Reason == EMonaTextCommit::FocusTransfer) CancelText();
			else
			{
				Draft->Invalid = true;
				RestartBlink();
				Invalidate(EMonaInvalidateWidgetReason::Paint);
			}
		}
	}

	auto MTextEntry::FinishEdit(bool Changed) -> void
	{
		RestartBlink();
		if (Changed)
		{
			Draft->Invalid = false;
			Draft->Line.Run.reset();
			Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
			if (OnTextChanged) OnTextChanged(GetCurrentText());
		}
		else Invalidate(EMonaInvalidateWidgetReason::Paint);
	}

	auto MTextEntry::RestartBlink() -> void
	{
		Blink.Cancel();
		Draft->bShowCaret = true;
		if (Draft->Selecting) return;
		Blink = RegisterActiveTimer(.5, [this, Start = GetCurrentTime()](double Now, float) {
			if (!Draft || !HasFocus()) return EMonaActiveTimerReturn::Stop;
			const bool Show = std::fmod(Now - Start, 1.) < .5;
			if (std::exchange(Draft->bShowCaret, Show) != Show) Invalidate(EMonaInvalidateWidgetReason::Paint);
			return EMonaActiveTimerReturn::Continue;
		});
	}

	auto MTextEntry::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		const auto& Style = GetStyle();
		EditStyle.Frame.Resolve(*this).Paint(Out, Bounds, Clip);
		if (!Draft)
		{
			MTextBlock::OnPaint(Out, Bounds, Clip);
			return;
		}
		const auto& State = Draft->Current;
		Draft->Measure(EditStyle);
		const auto X = Draft->Line.Run->Caret({State.Caret, State.Leading});
		const auto Start = Bounds.Min + Style.Insets();
		const float Width = std::max(0.f, Bounds.Max.x - Style.Insets().x - Start.x - EditStyle.Caret.Size.x * 2);
		Draft->Scroll = std::clamp(Draft->Scroll, std::max(0.f, X - Width), std::max(0.f, X));
		const float Left = Start.x - Draft->Scroll;
		const float End = Bounds.Max.y - Style.Padding;
		if (State.Caret != State.Anchor)
			for (auto Span : Draft->Line.Run->SelectionSpans(State.Caret, State.Anchor))
				EditStyle.Selection.Paint(Out, {{Left + Span.Left, Start.y}, {Left + Span.Right, End}}, Clip);
		if (Draft->BeforeComposition)
			for (auto Span : Draft->Line.Run->SelectionSpans(Draft->MarkBegin, Draft->MarkEnd))
				Out.push_back({.Bounds = {{Left + Span.Left, End - 1}, {Left + Span.Right, End}},
					.Clip = Clip, .Color = Style.Text.Foreground});
		FMonaDrawElement::MakeShapedText(Out, 0, GetArrangedGeometry().ToPaintGeometry({Left, Start.y}, Draft->Line.Run->Size), Draft->Line.Run,
			EMonaDrawEffect::None, IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled);
		if (HasFocus())
		{
			if (Draft->bShowCaret) EditStyle.Caret.PaintLeft(Out, {{Left + X, Start.y}, {Bounds.Max.x, End}}, Clip);
			if (Draft->Invalid) EditStyle.Error.PaintBottom(Out, Bounds, Clip);
			else EditStyle.Frame.PaintFocus(Out, Bounds, Clip, true);
		}
	}

	auto MEditableText::Construct(FArguments Args) -> void
	{
		MTextEntry::Construct(std::move(Args.Text).Transform(SingleLine), std::move(Args.Style));
		Commit = std::move(Args.OnCommit);
	}

	auto MEditableText::SetText(TAttribute<std::string> Value) -> void
	{
		MTextBlock::SetText(std::move(Value).Transform(SingleLine));
	}

	auto MEditableText::OnTextUpdated() -> void
	{
		// Compare the draft against the new committed value, never the old baseline.
		if (IsEditingText()) CancelText();
		else if (OnTextChanged) OnTextChanged(GetCurrentText());
	}

	auto MEditableText::ResetText(std::string Value) -> void
	{
		if (!CanChange()) return;
		SetText(std::move(Value));
		if (IsEditingText()) CancelText();
	}

	auto MEditableText::SetReadOnly(TAttribute<bool> Value) -> void
	{
		ReadOnly.Assign(*this, std::move(Value), [this](bool Locked) {
			if (Locked && IsEditingText()) CancelText();
		});
	}

	auto MEditableText::OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply
	{
		if (ReadOnly.Get()) return FMonaReply::Unhandled();
		if (bBubbleUnchangedEscape && Event.IsCancel() && !GetMarkedRange() && !HasCapture() && GetCurrentText() == GetText()) return FMonaReply::Unhandled();
		if (!IsEditingText() && !Event.IsCancel()) BeginText(GetText(), false);
		auto Reply = MTextEntry::OnKeyDown(Geometry, Event);
		if (Reply.IsEventHandled() && (Event.IsSubmit() || Event.IsCancel()) && !IsEditingText() && OnEditFinished)
			OnEditFinished();
		return Reply;
	}

	auto MEditableText::OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply
	{
		if (Event.Button != EMouseButton::Left) return FMonaReply::Unhandled();
		if (ReadOnly.Get()) return FMonaReply::Unhandled();
		if (!IsEditingText()) BeginText(GetText(), false);
		return MTextEntry::OnMouseButtonDown(Geometry, Event);
	}

	auto MEditableText::OnFocusReceived(const FMonaGeometry& Geometry, const FMonaFocusEvent& Event) -> FMonaReply
	{
		if (ReadOnly.Get()) return FMonaReply::Unhandled();
		if (!IsEditingText()) BeginText(GetText(), false);
		return MTextEntry::OnFocusReceived(Geometry, Event);
	}

	auto MEditableText::OnKeyChar(const FMonaGeometry& Geometry, const FMonaTextEvent& Event) -> FMonaReply
	{
		if (ReadOnly.Get()) return FMonaReply::Unhandled();
		if (!IsEditingText()) BeginText(GetText(), false);
		return MTextEntry::OnKeyChar(Geometry, Event);
	}

	auto MEditableText::AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool
	{
		if (Commit && !Commit(Text, Reason)) return false;
		if (IsEditingText()) ApplyText(Text);
		return true;
	}

	auto MEditableText::OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void
	{
		MTextEntry::OnPaint(Out, Bounds, Clip);
		if (HasFocus() && !IsEditingText()) EditStyle.Frame.PaintFocus(Out, Bounds, Clip, true);
		if (ReadOnly.Get()) EditStyle.ReadOnly.PaintLeft(Out, Bounds, Clip);
	}

	auto MTextEntry::SetStyle(FMonaEditableStyle Value) -> void
	{
		if (!CanChange() || !Value.IsValid() || (LocalStyle && *LocalStyle == Value)) return;
		LocalStyle = std::make_unique<FMonaEditableStyle>(std::move(Value));
		ApplyStyle(*LocalStyle);
	}

	auto MTextEntry::ClearStyle() -> void
	{
		if (!CanChange() || !LocalStyle) return;
		LocalStyle.reset();
		OnStyleChanged();
	}

	auto MTextEntry::InitializeStyle(std::optional<FMonaEditableStyle> Value) -> void
	{
		if (Value && Value->IsValid()) LocalStyle = std::make_unique<FMonaEditableStyle>(std::move(*Value));
		OnStyleChanged();
	}

	auto MTextEntry::OnStyleChanged() -> void
	{
		ApplyStyle(LocalStyle ? *LocalStyle : MonaCoreStyle::Resolve(GetStyleSet()).GetWidgetStyle<FMonaEditableStyle>("Editable"));
	}
}
