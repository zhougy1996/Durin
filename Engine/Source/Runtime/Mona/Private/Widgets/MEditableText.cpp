#include "Widgets/MControls.h"

#include "Fonts/MonaFontServices.h"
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
		std::shared_ptr<const FMonaTextLayout> Layout;
		std::vector<Mona::FCaretStop> Stops;
		float Scroll = 0;
		FMonaTextStyle Metrics;
		float MeasuredScale = 0;

		auto Measure(const FMonaEditableStyle& Edit, float Scale) -> FVector2f
		{
			const auto& Style = Edit.Label;
			if (!Stops.empty() && Metrics.SameMetrics(Style.Text) && MeasuredScale == Scale)
				return DesiredSize(Edit);
			Metrics = Style.Text;
			MeasuredScale = Scale;
			Layout = Mona::FMonaFontServices::Shape(Current.Text, Style.Text, Scale, &Stops);
			if (Stops.empty())
			{
				// Standalone backends without shaping still navigate entire UTF-8 scalars.
				Stops.push_back({0, 0});
				for (size_t I = 0; I < Current.Text.size();)
				{
					do { ++I; } while (I < Current.Text.size() && (Current.Text[I] & 0xc0) == 0x80);
					Stops.push_back({I, float(Stops.size()) * Style.Text.FontSize * 0.6f});
				}
			}
			Current.Caret = Stop(Current.Caret)->Byte;
			Current.Anchor = Stop(Current.Anchor)->Byte;
			return DesiredSize(Edit);
		}

		auto DesiredSize(const FMonaEditableStyle& Edit) const -> FVector2f
		{
			const auto& Style = Edit.Label;
			const auto Size = Layout ? Layout->Size : FVector2f{Stops.back().X, Style.Text.FontSize};
			return Size + Style.Insets() * 2.f + FVector2f{Edit.Caret.Size.x * 2, 0};
		}

		auto Stop(size_t Byte) const -> std::vector<Mona::FCaretStop>::const_iterator
		{
			auto It = std::ranges::lower_bound(Stops, Byte, {}, &Mona::FCaretStop::Byte);
			return It == Stops.end() ? std::prev(It) : It;
		}

		auto Replace(std::string_view Insert, std::optional<size_t> Other = {}) -> void
		{
			const size_t Anchor = Other.value_or(Current.Anchor);
			const size_t From = std::min(Anchor, Current.Caret);
			const size_t To = std::max(Anchor, Current.Caret);
			if (From == To && Insert.empty()) return;
			if (Undo.size() == 64) Undo.erase(Undo.begin());
			Undo.push_back(Current);
			Redo.clear();
			Current.Text.replace(From, To - From, Insert);
			Current.Anchor = Current.Caret = From + Insert.size();
		}

		auto Command(const FMonaInput& Event) -> bool
		{
			auto& [Text, Anchor, Caret] = Current;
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
			const auto It = Stop(Caret);
			const size_t Left = It == Stops.begin() ? 0 : std::prev(It)->Byte;
			const size_t Right = std::next(It) == Stops.end() ? Text.size() : std::next(It)->Byte;
			switch (Key)
			{
			case EKey::Home: Caret = 0; break;
			case EKey::End: Caret = Text.size(); break;
			case EKey::Left: Caret = !Shift && Caret != Anchor ? std::min(Caret, Anchor) : Left; break;
			case EKey::Right: Caret = !Shift && Caret != Anchor ? std::max(Caret, Anchor) : Right; break;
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
		return Draft ? std::string_view(Draft->Current.Text) : std::string_view{};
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
		if (Draft->Stops.empty()) Draft->Measure(EditStyle, GetSurfaceScale());
		if (Event.Type == EMonaInput::Down || (Draft->Selecting && (Event.Type == EMonaInput::Move || Event.Type == EMonaInput::Up)))
		{
			const auto Local = Event.GetLocalPosition();
			if (!Local)
			{
				Draft->Selecting = false;
				return {.bHandled = true, .bRelease = true};
			}
			const auto X = Local->x - GetStyle().Insets().x + Draft->Scroll;
			State.Caret = std::ranges::min_element(Draft->Stops, {}, [X](auto Stop) { return std::abs(Stop.X - X); })->Byte;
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
		RestartBlink();
		if (Before != State.Text)
		{
			Draft->Invalid = false;
			Draft->MeasuredScale = 0;
			Invalidate(EMonaInvalidateWidgetReason::MeasureLeaf);
			if (OnTextChanged) OnTextChanged(GetCurrentText());
		}
		else Invalidate(EMonaInvalidateWidgetReason::Paint);
		return {.bHandled = true};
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
		const auto X = Draft->Stop(State.Caret)->X;
		const auto Anchor = Draft->Stop(State.Anchor)->X;
		const auto Start = Bounds.Min + Style.Insets();
		const float Width = std::max(0.f, Bounds.Max.x - Style.Insets().x - Start.x - EditStyle.Caret.Size.x * 2);
		Draft->Scroll = std::clamp(Draft->Scroll, std::max(0.f, X - Width), std::max(0.f, X));
		const float Left = Start.x - Draft->Scroll;
		const float End = Bounds.Max.y - Style.Padding;
		if (State.Caret != State.Anchor)
			EditStyle.Selection.Paint(Out, {{Left + std::min(X, Anchor), Start.y}, {Left + std::max(X, Anchor), End}}, Clip);
		if (const auto& Layout = Draft->Layout; Layout && Layout->Mask)
		{
			const FVector2f Origin{Left, Start.y};
			Out.push_back({.Bounds = {Origin, Origin + Layout->Size}, .Clip = Clip, .Color = IsEffectivelyEnabled() ? Style.Text.Foreground : Style.Disabled, .Text = Layout});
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
		if (bBubbleUnchangedEscape && Event.IsCancel() && !HasCapture() && GetCurrentText() == GetText()) return {};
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
