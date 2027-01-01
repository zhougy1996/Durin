#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaEditableStyle.h"
#include "Application/TextInputMethod.h"
#include "MonaAPI.h"
#include "Widgets/MTextBlock.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	enum class EMonaTextCommit { Enter, FocusTransfer, Accept };

	// Shared draft, selection and text gestures. The owner accepts or rejects a complete draft.
	class MTextEntry : public MTextBlock, public ITextInputMethodContext
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		auto IsTextInputActive() const -> bool override { return IsEditingText(); }
		MONA_API auto GetInputText() const -> std::string_view override;
		MONA_API auto GetSelectionRange() const -> FTextInputRange override;
		MONA_API auto GetMarkedRange() const -> std::optional<FTextInputRange> override;
		MONA_API auto GetTextBounds(FTextInputRange Range) const -> FTextInputBounds override;
		MONA_API auto GetCharacterIndex(float X, float Y) const -> size_t override;
		MONA_API auto SetMarkedText(std::string Text, FTextInputRange Selection, std::optional<FTextInputRange> Replacement = {}) -> void override;
		MONA_API auto CommitText(std::string Text, std::optional<FTextInputRange> Replacement = {}) -> void override;
		MONA_API auto CancelComposition() -> void override;
		auto IsEditingText() const -> bool { return Draft != nullptr; }
		auto GetCurrentText() const -> std::string_view { return Draft ? GetDraft() : std::string_view(GetText()); }
		using FTextChanged = std::function<void(std::string_view)>;
		auto SetOnTextChanged(FTextChanged Changed) -> void { OnTextChanged = std::move(Changed); }
		// Reusable panels can keep unsubmitted text when their host releases focus.
		auto SetKeepDraftOnFocusLoss(bool Keep) -> void { bKeepDraftOnFocusLoss = Keep; }
		MONA_API auto GetDraft() const -> std::string_view;
		MONA_API auto HasValidationError() const -> bool;
		MONA_API auto SetStyle(FMonaEditableStyle Value) -> void;
		MONA_API auto ClearStyle() -> void;

	protected:
		auto Construct(TAttribute<std::string> Text, std::optional<FMonaEditableStyle> Style) -> void
		{
			MTextBlock::Construct({std::move(Text)});
			InitializeStyle(std::move(Style));
		}
		MONA_API auto ApplyStyle(const FMonaEditableStyle& Style) -> void;
		FMonaEditableStyle EditStyle;
		FTextChanged OnTextChanged;
		MONA_API auto BeginText(std::string Initial, bool SelectAll) -> void;
		// Replace uncommitted input, leaving the caret at the end and the committed value intact.
		MONA_API auto ReplaceDraft(std::string Text) -> void;
		MONA_API auto CancelText() -> void;
		virtual auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnFocusReceived(const FMonaGeometry& Geometry, const FMonaFocusEvent& Event) -> FMonaReply override;
		MONA_API auto OnFocusLost(const FMonaFocusEvent& Event) -> void override;
		MONA_API auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		MONA_API auto OnKeyChar(const FMonaGeometry& Geometry, const FMonaTextEvent& Event) -> FMonaReply override;
		auto OnMouseButtonDoubleClick(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override
		{
			return OnMouseButtonDown(Geometry, Event);
		}

		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonUp(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		auto PlaceCaret(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> void;
		auto CommitDraft(EMonaTextCommit Reason) -> void;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto InitializeStyle(std::optional<FMonaEditableStyle> Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;

	private:
		auto RestartBlink() -> void;
		auto FinishEdit(bool Changed) -> void;
		auto ReplaceInput(std::string_view Text, std::optional<FTextInputRange> Range) -> bool;
		FMonaActiveTimerHandle Blink;
		struct FDraft;
		std::shared_ptr<FDraft> Draft;
		bool bKeepDraftOnFocusLoss = false;
		std::unique_ptr<FMonaEditableStyle> LocalStyle;
	};

	class MEditableText : public MTextEntry
	{
	public:
		auto IsTextInputActive() const -> bool override { return !ReadOnly.Get(); }
		using FCommit = std::function<bool(const std::string&, EMonaTextCommit)>;
		struct FArguments
		{
			TAttribute<std::string> Text;
			FCommit OnCommit;
			std::optional<FMonaEditableStyle> Style;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		MONA_API auto SetText(TAttribute<std::string> Value) -> void override;
		MONA_API auto SetReadOnly(TAttribute<bool> ReadOnly) -> void;
		// External resets must discard a draft even when the committed text is unchanged.
		MONA_API auto ResetText(std::string Value) -> void;
		// Explicit submit or cancel only. Focus transfers already have a destination.
		auto SetOnEditFinished(std::function<void()> Finished) -> void { OnEditFinished = std::move(Finished); }
		auto SetBubbleUnchangedEscape(bool Value) -> void { bBubbleUnchangedEscape = Value; }

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !ReadOnly.Get(); }
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnFocusReceived(const FMonaGeometry& Geometry, const FMonaFocusEvent& Event) -> FMonaReply override;
		MONA_API auto OnKeyChar(const FMonaGeometry& Geometry, const FMonaTextEvent& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool override;

	private:
		MONA_API auto OnTextUpdated() -> void override;
		FCommit Commit;
		std::function<void()> OnEditFinished;
		bool bBubbleUnchangedEscape = false;
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::Paint> ReadOnly;
	};
}
