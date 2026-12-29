#include "Widgets/MControls.h"

#include "Fonts/MonaTextMetrics.h"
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
		float MeasuredScale = 0;

		auto Measure(const FMonaEditableStyle& Edit, float Scale) -> FVector2f
		{
			const auto& Style = Edit.Label;
			if (!Line.Stops.empty() && Metrics.SameMetrics(Style.Text) && MeasuredScale == Scale)
				return DesiredSize(Edit);
			Metrics = Style.Text;
			MeasuredScale = Scale;
			Line.Shape(Current.Text, Style.Text, Scale);
			Current.Caret = Line.Stop(Current.Caret)->Byte;
			Current.Anchor = Line.Stop(Current.Anchor)->Byte;
			return DesiredSize(Edit);
		}

		auto DesiredSize(const FMonaEditableStyle& Edit) const -> FVector2f
		{
			const auto& Style = Edit.Label;
			return Line.Size + Style.Insets() * 2.f + FVector2f{Edit.Caret.Size.x * 2, 0};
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

		auto Command(const FMonaInput& Event) -> bool
		{
			auto& [Text, Anchor, Caret, Leading] = Current;
			const auto Key = Event.Key;
			const bool Shift = Event.Has(EKeyModFlags::Shift);
			if (Event.Type == EMonaInput::Character)
			{
				const auto Code = Event.Codepoint;
				if (Code < 32 || (Code >= 127 && Code <= 159) || Code == 0x2028 || Code == 0x2029) return true;
				Replace(StringUtils::CodepointToUtf8(Code));
				return true;
			}
			if (Event.Type != EMonaInput::KeyDown) return false;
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
			const auto It = Line.Stop(Caret);
			const size_t Left = It == Line.Stops.begin() ? 0 : std::prev(It)->Byte;
			const size_t Right = std::next(It) == Line.Stops.end() ? Text.size() : std::next(It)->Byte;
			switch (Key)
			{
			case EKey::Home: Caret = 0; Leading = true; break;
			case EKey::End: Caret = Text.size(); Leading = false; break;
			case EKey::Left:
			case EKey::Right:
			{
				const bool Forward = Key == EKey::Right;
				auto Next = Line.MoveVisual({Caret, Leading}, Forward);
				if (!Shift && Caret != Anchor)
				{
					const bool AnchorOnRight = Line.Caret({Anchor}) > Line.Caret({Caret, Leading});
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
			Draft->Measure(EditStyle, GetSurfaceScale());
			const auto Text = GetInputText();
			const auto Begin = Mona::FromUTF16(Text, Range.Start);
			const auto End = Begin + Mona::FromUTF16(Text.substr(Begin), Range.Length);
			float X = Draft->Line.Caret({Begin, Begin == Draft->Current.Caret && Draft->Current.Leading});
			if (End > Begin)
			{
				const auto Spans = Mona::SelectionSpans(Draft->Line.Stops, Begin, End);
				if (!Spans.empty())
				{
					X = Spans.front().Left;
					Width = Spans.back().Right - X;
				}
			}
			Origin.x += X - Draft->Scroll;
			Height = Draft->Line.Size.y;
		}
		const auto Box = Geometry.LocalToSurfaceRect({Origin, Origin + FVector2f{Width, Height}});
		const auto TopLeft = Geometry.SurfaceToPixels(Box.Min);
		const auto Size = Geometry.SurfaceToPixels(Box.Max - Box.Min);
		return {TopLeft.x, TopLeft.y, std::max(Size.x, 1.f), std::max(Size.y, 1.f)};
	}

	auto MTextEntry::GetCharacterIndex(float X, float Y) const -> size_t
	{
		if (!Draft) return GetSelectionRange().Start;
		Draft->Measure(EditStyle, GetSurfaceScale());
		const auto Geometry = GetArrangedGeometry();
		const auto Local = Geometry.SurfaceToLocal(Geometry.PixelsToSurface({X, Y}));
		return Mona::ToUTF16(GetInputText(), Draft->Line.HitTest(Local.x - GetStyle().Insets().x + Draft->Scroll).Byte);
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
			Draft->Measure(EditStyle, GetSurfaceScale());
			auto First = Mona::FromUTF16(State.Text, Range->Start);
			auto Last = First + Mona::FromUTF16(std::string_view(State.Text).substr(First), Range->Length);
			State.Anchor = Draft->Line.Stop(First)->Byte;
			State.Caret = Draft->Line.Stop(Last)->Byte;
		}
		else if (Marked)
		{
			State.Anchor = Draft->MarkBegin;
			State.Caret = Draft->MarkEnd;
		}
		Draft->MarkBegin = std::min(State.Anchor, State.Caret);
		Draft->MarkEnd = Draft->MarkBegin + Text.size();
		State.Text.replace(Draft->MarkBegin, std::max(State.Anchor, State.Caret) - Draft->MarkBegin, Text);
		Draft->MeasuredScale = 0;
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
		Draft->MeasuredScale = 0;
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
		auto Size = Draft ? Draft->Measure(EditStyle, GetSurfaceScale()) : MTextBlock::ComputeDesiredSize();
		// An empty field has no shaped run but still needs a full line for the caret and hit target.
		const auto& Label = EditStyle.Label;
		const float Height = Label.Text.LineHeight > 0 ? Label.Text.LineHeight : Label.Text.FontSize;
		Size.y = std::max(Size.y, Height + 2 * Label.Padding);
		return Size;
	}

	auto MTextEntry::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (!Draft) return {};
		if (Draft->BeforeComposition)
		{
			if (Event.IsCancel()) { CancelComposition(); return {.bHandled = true}; }
			if (Event.Type == EMonaInput::KeyDown || Event.Type == EMonaInput::Character || Event.IsSubmit())
				return {.bHandled = true};
			if (Event.Type == EMonaInput::FocusLost || Event.Type == EMonaInput::CaptureLost || Event.Type == EMonaInput::Down)
				CancelComposition();
		}
		if (Event.Type == EMonaInput::FocusReceived) RestartBlink();
		auto& State = Draft->Current;
		if (bKeepDraftOnFocusLoss && (Event.Type == EMonaInput::FocusLost || Event.Type == EMonaInput::CaptureLost))
		{
			Draft->Selecting = false;
			if (Event.Type == EMonaInput::FocusLost) Blink.Cancel();
			else if (HasFocus()) RestartBlink();
			return {.bHandled = true, .bRelease = true};
		}
		if (Event.Type == EMonaInput::CaptureLost || Event.IsCancel()
			|| (Event.Type == EMonaInput::FocusLost && Event.FocusCause == EMonaFocusCause::Cancel))
		{
			CancelText();
			return {.bHandled = true, .bRelease = true};
		}
		const bool Transfer = Event.Type == EMonaInput::FocusLost;
		if (Transfer || Event.IsSubmit())
		{
			auto Editing = Draft;
			const auto Reason = Transfer ? EMonaTextCommit::FocusTransfer
				: Event.Type == EMonaInput::Action ? EMonaTextCommit::Accept : EMonaTextCommit::Enter;
			const bool Accepted = State.Text == Editing->Baseline || AcceptText(State.Text, Reason);
			if (Editing == Draft)
			{
				if (Accepted || Transfer) CancelText();
				else
				{
					Draft->Invalid = true;
					RestartBlink();
					Invalidate(EMonaInvalidateWidgetReason::Paint);
				}
			}
			return {.bHandled = true, .bRelease = true};
		}
		Draft->Measure(EditStyle, GetSurfaceScale());
		if (Event.Type == EMonaInput::Down || (Draft->Selecting && (Event.Type == EMonaInput::Move || Event.Type == EMonaInput::Up)))
		{
			const auto Local = Event.GetLocalPosition();
			if (!Local)
			{
				Draft->Selecting = false;
				return {.bHandled = true, .bRelease = true};
			}
			const auto X = Local->x - GetStyle().Insets().x + Draft->Scroll;
			const auto Hit = Draft->Line.HitTest(X);
			State.Caret = Hit.Byte;
			State.Leading = Hit.Leading;
			const bool Down = Event.Type == EMonaInput::Down;
			if (Down) State.Anchor = State.Caret;
			Draft->Selecting = Event.Type != EMonaInput::Up;
			RestartBlink();
			Invalidate(EMonaInvalidateWidgetReason::Paint);
			return {.bHandled = true, .bFocus = Down, .bCapture = Down, .bRelease = !Draft->Selecting};
		}
		if (Event.Type != EMonaInput::KeyDown && Event.Type != EMonaInput::Character) return {};
		const auto Before = State.Text;
		if (!Draft->Command(Event)) return {};
		FinishEdit(Before != State.Text);
		return {.bHandled = true};
	}

	auto MTextEntry::FinishEdit(bool Changed) -> void
	{
		RestartBlink();
		if (Changed)
		{
			Draft->Invalid = false;
			Draft->MeasuredScale = 0;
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
		Draft->Measure(EditStyle, GetSurfaceScale());
		const auto X = Draft->Line.Caret({State.Caret, State.Leading});
		const auto Start = Bounds.Min + Style.Insets();
		const float Width = std::max(0.f, Bounds.Max.x - Style.Insets().x - Start.x - EditStyle.Caret.Size.x * 2);
		Draft->Scroll = std::clamp(Draft->Scroll, std::max(0.f, X - Width), std::max(0.f, X));
		const float Left = Start.x - Draft->Scroll;
		const float End = Bounds.Max.y - Style.Padding;
		if (State.Caret != State.Anchor)
			for (auto Span : Mona::SelectionSpans(Draft->Line.Stops, State.Caret, State.Anchor))
				EditStyle.Selection.Paint(Out, {{Left + Span.Left, Start.y}, {Left + Span.Right, End}}, Clip);
		if (Draft->BeforeComposition)
			for (auto Span : Mona::SelectionSpans(Draft->Line.Stops, Draft->MarkBegin, Draft->MarkEnd))
				Out.push_back({.Bounds = {{Left + Span.Left, End - 1}, {Left + Span.Right, End}},
					.Clip = Clip, .Color = Style.Text.Foreground});
		if (const auto& Layout = Draft->Line.Run; Layout && Layout->Mask)
		{
			const FVector2f Origin{Left, Start.y};
			Out.push_back({.Bounds = {Origin, Origin + Layout->Size}, .Clip = Clip, .Color = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled, .Payload = Layout});
		}
		if (HasFocus())
		{
			if (Draft->bShowCaret) EditStyle.Caret.PaintLeft(Out, {{Left + X, Start.y}, {Bounds.Max.x, End}}, Clip);
			if (Draft->Invalid) EditStyle.Error.PaintBottom(Out, Bounds, Clip);
			else EditStyle.Frame.PaintFocus(Out, Bounds, Clip, true);
		}
	}

	MEditableText::MEditableText(TAttribute<std::string> Initial, FCommit OnCommit, std::optional<FMonaEditableStyle> Style)
		: MTextEntry(std::move(Initial).Transform(SingleLine), std::move(Style)), Commit(std::move(OnCommit)) {}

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

	auto MEditableText::OnInput(const FMonaInput& Event) -> FMonaReply
	{
		if (ReadOnly.Get()) return {};
		if (bBubbleUnchangedEscape && Event.IsCancel() && !GetMarkedRange() && !HasCapture() && GetCurrentText() == GetText()) return {};
		if (!IsEditingText() && (Event.Type == EMonaInput::Down || Event.Type == EMonaInput::FocusReceived
			|| Event.Type == EMonaInput::Character || (Event.Type == EMonaInput::KeyDown && !Event.IsCancel())
			|| (Event.Type == EMonaInput::Action && Event.IsSubmit())))
			BeginText(GetText(), false);
		auto Reply = MTextEntry::OnInput(Event);
		if (Reply.bHandled && (Event.IsSubmit() || Event.IsCancel()) && !IsEditingText() && OnEditFinished)
			OnEditFinished();
		return Reply;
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
}
