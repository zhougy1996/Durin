#pragma once

#include "CoreMinimal.h"
#include "Application/TextInputMethod.h"
#include "MonaAPI.h"
#include "Framework/Commands/UICommandList.h"
#include "Fonts/MonaTextMetrics.h"
#include "Math/NumericValue.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MListView.h"
#include "Widgets/MonaDeclarativeSyntax.h"

namespace Durin
{
	class MTextBlock : public MLeafWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		// Custom painters use the same font cache and scale as labels.
		MONA_API static auto ShapeText(const std::string& Text, const FMonaTextStyle& Style, float Scale)
			-> std::shared_ptr<const FMonaTextLayout>;
		explicit MTextBlock(TAttribute<std::string> Value) { MTextBlock::SetText(std::move(Value)); }
		MONA_API virtual auto SetText(TAttribute<std::string> Value) -> void;
		auto GetText() const -> const std::string& { return Text.Get(); }

	protected:
		MONA_API auto GetAttributeDescriptor() const -> const FMonaAttributeDescriptor& override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto ApplyLabel(const FMonaLabelStyle& Value) -> void;
		auto GetStyle() const -> const FMonaLabelStyle& { return Style; }
		MONA_API auto PaintText(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			const std::shared_ptr<const FMonaTextLayout>& Run) const -> void;
		MONA_API auto ApplyText(std::string Value) -> void;
		virtual auto OnTextUpdated() -> void {}
		auto GetTextLayout() const -> const std::shared_ptr<const FMonaTextLayout>& { return Layout; }

	private:
		// Only labels that shorten text need cluster boundaries alongside the layout.
		virtual auto ClusterStops() const -> std::vector<Mona::FCaretStop>* { return nullptr; }
		TMonaAttribute<std::string> Text;
		FMonaLabelStyle Style;
		mutable std::shared_ptr<const FMonaTextLayout> Layout;
	};

	class MLabel : public TMonaStyled<MTextBlock, &FMonaStyles::Label>
	{
	public:
		MLabel(TAttribute<std::string> Text, FMonaLabelStyle FMonaStyles::* Role)
			: TMonaStyled(std::move(Text)) { SetStyleRole(Role); }
		explicit MLabel(TAttribute<std::string> Text, std::optional<FMonaLabelStyle> Style = {})
			: TMonaStyled(std::move(Text)) { InitializeStyle(std::move(Style)); }

	private:
		auto ApplyStyle(const FMonaLabelStyle& Value) -> void override { ApplyLabel(Value); }
	};

	// Wrap long unbroken diagnostics at shaped cluster boundaries, retaining the original text for copy.
	class MWrappedLabel final : public MLabel
	{
	public:
		using MLabel::MLabel;

	private:
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		mutable Mona::FTextLayout Wrapped;
		float Width = 0;
	};

	// Single-line labels keep the full desired size and source text for search and rename.
	class MEllipsisLabel : public MLabel
	{
	public:
		using MLabel::MLabel;
		MEllipsisLabel(std::string Text, FMonaLabelStyle FMonaStyles::* Role, EMonaAlign Align, float Padding)
			: MLabel(std::move(Text), Role), Alignment(Align), PaddingOverride(Padding)
		{
			ApplyStyle(GetStyle());
		}
		// An optional ASCII separator gives the final segment priority over the prefix.
		MONA_API auto SetMiddleEllipsis(bool Enabled, char Separator = 0) -> void;
		MONA_API auto GetToolTip() const -> std::shared_ptr<const FMonaToolTip> override;

	protected:
		// Optional search paint uses the same shaped clusters as trailing ellipsis.
		MONA_API auto PaintEllipsized(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip,
			std::string_view Highlight) const -> void;

	private:
		auto ApplyStyle(const FMonaLabelStyle& Value) -> void override
		{
			if (!PaddingOverride) return ApplyLabel(Value);
			auto Style = Value;
			Style.Padding = *PaddingOverride;
			Style.HorizontalPadding.reset();
			ApplyLabel(Style);
		}
		EMonaAlign Alignment = EMonaAlign::Start;
		std::optional<float> PaddingOverride;
		bool bMiddleEllipsis = false;
		char TailSeparator = 0;
		mutable std::shared_ptr<const FMonaToolTip> OverflowTip;
		auto ClusterStops() const -> std::vector<Mona::FCaretStop>* override { return &Stops; }
		auto FitText(float Available) const -> void;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		mutable std::vector<Mona::FCaretStop> Stops;
		mutable std::weak_ptr<const FMonaTextLayout> Source;
		mutable std::shared_ptr<const FMonaTextLayout> Display;
		mutable float Width = -1;
	};

	class MSeparator final : public TMonaStyled<MLeafWidget, &FMonaStyles::Separator>
	{
		FMonaBrush Brush;
		auto ApplyStyle(const FMonaBrush& Next) -> void override
		{
			if (Brush == Next) return;
			const bool Resize = Brush.Size != Next.Size;
			Brush = Next;
			Invalidate(Resize ? EMonaInvalidateWidgetReason::MeasureLeaf : EMonaInvalidateWidgetReason::Paint);
		}
		auto ComputeDesiredSize() const -> FVector2f override { return Brush.Size; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Brush.Paint(Out, Bounds, Clip, GetSurfaceScale());
		}
	};

	class MTableRow : public TMonaStyled<MTableRowBase, &FMonaStyles::TableRow>
	{
	public:
		explicit MTableRow(std::optional<FMonaTableRowStyle> Style = {}) { InitializeStyle(std::move(Style)); }

	protected:
		MONA_API auto ApplyStyle(const FMonaTableRowStyle& Value) -> void override;
		MONA_API auto OnPaintDragOver(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		FMonaTableRowStyle Style;
	};

	class MBorder : public MCompoundWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		MBorder() = default;
		explicit MBorder(FMonaFrameStyle Style) { SetFrameStyle(std::move(Style)); }
		auto SetContent(const std::shared_ptr<MWidget>& Content, FMonaSlot Slot = {}) -> bool
		{
			return ReplaceContent(Content, Slot);
		}
		MONA_API auto SetFrameStyle(FMonaFrameStyle Style) -> void;
		auto ClearFrameStyle() -> void
		{
			if (!CanChange()) return;
			LocalFrame.reset();
			OnStyleChanged();
		}

	protected:
		auto OnStyleChanged() -> void override { ApplyFrame(FMonaStyleSet::Resolve(GetStyleSet()).Border); }
		MONA_API auto ApplyFrame(const FMonaFrameStyle& Style) -> void;
		virtual auto IsPressed() const -> bool { return false; }
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		std::unique_ptr<FMonaFrameStyle> LocalFrame;
		FMonaFrameStyle Frame;
	};

	// Mount above the panel in an MOverlay. The anchor is in logical surface units.
	class MModalLayer final : public MCompoundWidget
	{
	public:
		MModalLayer() { SetCollapsed(true); }
		MONA_API auto Open(const std::shared_ptr<MWidget>& Content, const std::shared_ptr<MWidget>& InitialFocus,
			const std::shared_ptr<MWidget>& Background, const std::shared_ptr<MWidget>& ReturnFocus,
			std::optional<FVector2f> Anchor = {}) -> void;
		MONA_API auto Close() -> void;
		std::function<void()> OnClosed;

	private:
		auto ComputeDesiredSize() const -> FVector2f override { return {}; }
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto HasDynamicChildren() const -> bool override { return true; }
		MONA_API auto UpdateChildrenAfterLayout() -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto OnNavigation(EMonaNavigation, EMonaInputSource) const -> FMonaNavigationReply override
		{
			return {EMonaNavigationRule::WrapSequential};
		}

		std::optional<FVector2f> Position;
		std::weak_ptr<MWidget> Panel, PendingFocus;
		FMonaFocusReturn ReturnTarget;
	};

	class MPressable : public MBorder
	{
	protected:
		using MBorder::MBorder;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto IsPressed() const -> bool override { return bPressed; }
		virtual auto Activate(EMonaInputSource Source) -> void = 0;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		bool bPressed = false;
	};

	class MButton final : public TMonaStyled<MPressable, &FMonaStyles::Button>
	{
	public:
		struct FArguments
		{
			std::optional<TAttribute<std::string>> Caption;
			std::function<void()> OnClick;
			std::optional<FMonaButtonStyle> Style;
			std::shared_ptr<MWidget> Content;
			FMonaSlot Layout;
			std::function<void(bool)> OnHoverChanged;
		};
		MONA_API auto SetText(TAttribute<std::string> Caption) -> void;
		auto SetOnHoverChanged(std::function<void(bool)> Handler) -> void { HoverChanged = std::move(Handler); }
		auto GetCaption() const -> std::string
		{
			if (auto Label = CaptionLabel.lock()) return Label->GetText();
			return {};
		}

	private:
		friend struct FMonaBuilder;
		MButton() = default;
		MONA_API auto Construct(FArguments Args) -> bool;
		auto Activate(EMonaInputSource) -> void override { if (Click) Click(); }
		MONA_API auto ApplyStyle(const FMonaButtonStyle& Style) -> void override;
		auto OnHoverChanged(bool Inside) -> void override { if (HoverChanged) HoverChanged(Inside); }
		std::function<void(bool)> HoverChanged;
		std::weak_ptr<MLabel> CaptionLabel;
		std::function<void()> Click;
	};

	// Setters synchronize the display silently. User input requests a change from the owner.
	class MCheckBox final : public TMonaStyled<MPressable, &FMonaStyles::CheckBox>
	{
	public:
		using FChange = std::function<void(bool)>;
		MONA_API static auto Create(TAttribute<std::string> Caption, TAttribute<std::optional<bool>> Initial, FChange Change, std::optional<FMonaCheckBoxStyle> Style = {})
			-> std::shared_ptr<MCheckBox>;
		MONA_API static auto Create(std::shared_ptr<MWidget> Content, TAttribute<std::optional<bool>> Initial, FChange Change, std::optional<FMonaCheckBoxStyle> Style = {})
			-> std::shared_ptr<MCheckBox>;
		MONA_API auto SetChecked(TAttribute<std::optional<bool>> Value) -> void;
		auto IsChecked() const -> bool { return Checked.Get() == true; }
		auto IsUndetermined() const -> bool { return !Checked.Get().has_value(); }

	private:
		using MBorder::SetContent;
		explicit MCheckBox(FChange Handler) : Change(std::move(Handler)) {}
		auto Activate(EMonaInputSource) -> void override { if (Change) Change(Checked.Get() == false); }
		MONA_API auto ApplyStyle(const FMonaCheckBoxStyle& Style) -> void override;
		std::shared_ptr<MHorizontalBox> Row;
		std::shared_ptr<class MStateImage> Indicator;
		std::shared_ptr<MLabel> CaptionLabel;
		FChange Change;
		TMonaAttribute<std::optional<bool>, EMonaInvalidateWidgetReason::None> Checked{false};
	};

	class FMenuBuilder;
	class SMenuPanel;
	class SMenuEntryBlock;
	using FNewMenuDelegate = std::function<void(FMenuBuilder&)>;
	enum class EUserInterfaceActionType : uint8 { Button, ToggleButton, RadioButton, Check };
	enum class EMultiBlockType : uint8 { MenuEntry, Heading, Separator };
	struct FMenuEntryBlock;
	using FMenuEntries = std::vector<FMenuEntryBlock>;

	// Structure is captured on open. An entry uses either a mapped command or a direct action.
	struct FMenuEntryBlock
	{
		TAttribute<std::string> Label;
		FUIAction Action;
		TAttribute<std::shared_ptr<const FMenuEntries>> SubMenu;
		TAttribute<std::string> Shortcut;
		std::shared_ptr<const FUICommandInfo> Command;
		std::weak_ptr<const FUICommandList> CommandList;
		std::function<bool()> Prepare;
		std::function<bool()> IsRegistered;
		TAttribute<std::string> ToolTip;
		FMonaBrush Icon;
		EMultiBlockType Type = EMultiBlockType::MenuEntry;
		bool bCloseAfterSelection = true;
		bool bCloseSelfOnly = false;
		bool bOpenOnClick = false;
		std::function<FMenuEntries()> BuildSubMenu;

		MONA_API static auto FromCommand(std::weak_ptr<const FUICommandList> List, std::shared_ptr<const FUICommandInfo> Command,
			std::function<bool()> Prepare = {}) -> FMenuEntryBlock;
		MONA_API auto GetState() const -> FUIActionState;
		MONA_API auto Execute(const FUICommandList::FGuard& Current = {}) const -> void;
		MONA_API auto GetLabel(bool Checked) const -> std::string;
		auto UsesCommandLabel() const -> bool { return Command && !Label.IsBound() && Label.Get().empty(); }
		auto HasDynamicState() const -> bool
		{
			return IsRegistered || Command || Action.CanExecute || Action.IsChecked || Action.IsVisible;
		}
	};

	// Popup content belongs to the surface. The anchor retains keyboard focus.
	class SMenuAnchor : public TMonaStyled<MPressable, &FMonaStyles::Combo>
	{
	public:
		using FSelect = std::function<void(size_t)>;
		using FCapture = FUICommandList::FCapture;
		using FOnGetEntries = std::function<FMenuEntries()>;
		MONA_API static auto CreateMenu(std::string Caption, FOnGetEntries OnGetEntries, FCapture Capture = {})
			-> std::shared_ptr<SMenuAnchor>;
		MONA_API static auto CreateMenu(std::string Caption, FMenuEntries Entries, FCapture Capture = {})
			-> std::shared_ptr<SMenuAnchor>;
		using FOnGetContent = std::function<std::shared_ptr<MWidget>()>;
		using FOnIsOpenChanged = std::function<void(bool)>;
		auto SetOnGetMenuContent(FOnGetContent Get) -> void { OnGetMenuContent = std::move(Get); }
		auto SetOnMenuOpenChanged(FOnIsOpenChanged Changed) -> void { OnMenuOpenChanged = std::move(Changed); }
		MONA_API virtual auto SetIsOpen(bool Open, bool FocusMenu = true, int32 FocusUserIndex = 0) -> void;
		auto IsOpen() const -> bool { return bool(GetOpenPopup()); }

	protected:
		SMenuAnchor() = default;
		MONA_API auto ApplyStyle(const FMonaComboStyle& Value) -> void override;
		auto GetComboStyle() const -> const FMonaComboStyle& { return Style; }
		using MBorder::SetContent;
		using MWidget::DismissPopup;
		FMenuEntries Options;
		FSelect Select;
		TMonaAttribute<std::optional<size_t>, EMonaInvalidateWidgetReason::None> Selected;
		std::shared_ptr<MLabel> Caption, ValueLabel;
		std::shared_ptr<MHorizontalBox> Row;
		std::shared_ptr<MStateImage> Arrow;

	private:
		friend class SMenuPanel;
		friend class SMenuEntryBlock;
		friend class MClippingHorizontalBox;
		friend class MMultiBoxWidget;
		std::weak_ptr<class MMultiBoxWidget> MenuOwner;
		bool bOpenedByHover = false;
		MONA_API auto GetMenuOwner() const -> std::shared_ptr<MWidget> override;
		auto GetOpenPopupEffect() const -> FPopupTransitionEffect override
		{
			return bCommandMenu ? FPopupTransitionEffect::TopMenu : FPopupTransitionEffect::ComboButton;
		}
		auto HasMenuContent() const -> bool { return OnGetMenuContent || OnGetEntries || !Options.empty(); }
		auto SupportsKeyboardFocus() const -> bool override { return HasMenuContent(); }
		MONA_API auto Activate(EMonaInputSource Source) -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		auto OpenMenu(bool FocusMenu = true, int32 User = -1) -> void;
		MONA_API auto OnPopupOpened() -> void override;
		auto GetMenu() const -> std::shared_ptr<SMenuPanel>;
		MONA_API auto OnPopupDismissed() -> void override;
		FMonaComboStyle Style;
		bool bCommandMenu = false;
		FOnGetEntries OnGetEntries;
		FOnGetContent OnGetMenuContent;
		FOnIsOpenChanged OnMenuOpenChanged;
		FCapture Capture;
		FUICommandList::FGuard Current;
	};

	class SComboButton : public SMenuAnchor
	{
	public:
		MONA_API static auto Create(const std::shared_ptr<MWidget>& ButtonContent, FOnGetContent Content, FOnIsOpenChanged Changed = {})
			-> std::shared_ptr<SComboButton>;
		MONA_API static auto Create(std::string Caption, FOnGetContent Content, FOnIsOpenChanged Changed = {})
			-> std::shared_ptr<SComboButton>;
	};

	// The first option represents an unfiltered view. An optional final command
	// can reset additional filters owned by the host.
	class MFilterButton final : public SComboButton
	{
	public:
		// A missing index requests a reset. Index zero only clears the type.
		using FFilter = std::function<void(std::optional<size_t>)>;
		struct FArguments
		{
			MONA_ARGUMENT(FMonaBrush, Icon)
			MONA_ARGUMENT(std::vector<std::string>, Labels)
			MONA_ARGUMENT(std::string, ResetLabel)
			MONA_ATTRIBUTE(size_t, Selection)
			MONA_ATTRIBUTE(bool, CanReset)
			MONA_ATTRIBUTE(bool, Compact)
			MONA_EVENT(FFilter, OnSelect)
		};
	private:
		friend struct FMonaBuilder;
		MFilterButton() = default;
		MONA_API auto Construct(const FArguments& Args) -> bool;
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::None> Compact;
		FMonaBrush Artwork;
		std::shared_ptr<MImage> Image;
		size_t FilterCount = 0;
		MONA_API auto ApplyStyle(const FMonaComboStyle& Value) -> void override;
	};

	class MComboBox final : public SComboButton
	{
	public:
		struct FArguments
		{
			MONA_ARGUMENT(std::string, Caption)
			MONA_ARGUMENT(std::vector<std::string>, Options)
			MONA_ATTRIBUTE(std::optional<size_t>, Selection)
			MONA_ATTRIBUTE(std::string, FallbackText)
			MONA_EVENT(FSelect, OnSelect)
			MONA_ARGUMENT(std::optional<FMonaComboStyle>, Style)
		};
		MONA_API auto SetSelection(TAttribute<std::optional<size_t>> Index, TAttribute<std::string> FallbackText = {}) -> void;
		// Opt in for short, fixed option sets in auto-sized toolbars.
		MONA_API auto SetFitOptions(bool Enabled) -> void;
		auto GetSelection() const -> std::optional<size_t> { return Selected.Get(); }

	private:
		friend struct FMonaBuilder;
		MComboBox() = default;
		MONA_API auto Construct(FArguments Args) -> bool;
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		struct FOptionMeasure
		{
			FMonaTextStyle Text;
			float Scale = 0, Width = 0;
		};
		std::unique_ptr<FOptionMeasure> OptionMeasure;
		TMonaAttribute<std::string, EMonaInvalidateWidgetReason::None> Fallback;
	};

	enum class EMonaTextCommit { Enter, FocusTransfer, Accept };

	// Shared draft, selection and text gestures. The owner accepts or rejects a complete draft.
	class MTextEntry : public TMonaStyled<MTextBlock, &FMonaStyles::Editable>, public ITextInputMethodContext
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

	protected:
		MTextEntry(TAttribute<std::string> Text, std::optional<FMonaEditableStyle> Style)
			: TMonaStyled(std::move(Text)) { InitializeStyle(std::move(Style)); }
		MONA_API auto ApplyStyle(const FMonaEditableStyle& Style) -> void override;
		FMonaEditableStyle EditStyle;
		FTextChanged OnTextChanged;
		MONA_API auto BeginText(std::string Initial, bool SelectAll) -> void;
		// Replace uncommitted input, leaving the caret at the end and the committed value intact.
		MONA_API auto ReplaceDraft(std::string Text) -> void;
		MONA_API auto CancelText() -> void;
		virtual auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		auto RestartBlink() -> void;
		auto FinishEdit(bool Changed) -> void;
		auto ReplaceInput(std::string_view Text, std::optional<FTextInputRange> Range) -> bool;
		FMonaActiveTimerHandle Blink;
		struct FDraft;
		std::shared_ptr<FDraft> Draft;
		bool bKeepDraftOnFocusLoss = false;
	};

	class MEditableText : public MTextEntry
	{
	public:
		auto IsTextInputActive() const -> bool override { return !ReadOnly.Get(); }
		using FCommit = std::function<bool(const std::string&, EMonaTextCommit)>;
		MONA_API MEditableText(TAttribute<std::string> Initial, FCommit OnCommit, std::optional<FMonaEditableStyle> Style = {});
		MONA_API auto SetText(TAttribute<std::string> Value) -> void override;
		MONA_API auto SetReadOnly(TAttribute<bool> ReadOnly) -> void;
		// External resets must discard a draft even when the committed text is unchanged.
		MONA_API auto ResetText(std::string Value) -> void;
		// Explicit submit or cancel only. Focus transfers already have a destination.
		auto SetOnEditFinished(std::function<void()> Finished) -> void { OnEditFinished = std::move(Finished); }
		auto SetBubbleUnchangedEscape(bool Value) -> void { bBubbleUnchangedEscape = Value; }

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !ReadOnly.Get(); }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool override;

	private:
		MONA_API auto OnTextUpdated() -> void override;
		FCommit Commit;
		std::function<void()> OnEditFinished;
		bool bBubbleUnchangedEscape = false;
		TMonaAttribute<bool, EMonaInvalidateWidgetReason::Paint> ReadOnly;
	};

	enum class EMonaEdit { Begin, Preview, PreviewText, Commit, Cancel };

	struct FMonaNumber
	{
		std::optional<FNumericValue> Minimum;
		std::optional<FNumericValue> Maximum;
		FNumericValue Step = 1;
		int Precision = 0;
		std::string Caption;
		std::string Units;
		bool bInteger = false;
		bool AllowSpin = true;
		std::optional<FNumericValue> SliderMinimum, SliderMaximum;
	};

	class MNumericDrag final : public TMonaStyled<MCompoundWidget, &FMonaStyles::Numeric>
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::OnDemand; }

	public:
		using FEdit = std::function<void(EMonaEdit, int32)>;
		MONA_API static auto Create(TAttribute<int32> Initial, int32 Min, int32 Max, FEdit OnEdit, std::optional<FMonaNumericStyle> Style = {})
			-> std::shared_ptr<MNumericDrag>;
		using FNumericEdit = std::function<std::optional<FNumericValue>(EMonaEdit, FNumericValue)>;
		MONA_API static auto Create(TAttribute<FNumericValue> Initial, FMonaNumber Format, FNumericEdit OnEdit, std::optional<FMonaNumericStyle> Style = {})
			-> std::shared_ptr<MNumericDrag>;
		// Only detached, idle controls may switch editing targets.
		MONA_API auto RebindNumber(TAttribute<FNumericValue> Initial, FMonaNumber Format, FNumericEdit OnEdit) -> bool;
		auto GetNumber() const -> double { return Value.AsDouble(); }
		auto GetNumericValue() const -> FNumericValue { return Value; }
		MONA_API auto SetNumber(TAttribute<FNumericValue> NewValue) -> void;
		// An empty value keeps the input type but requires an explicit text proposal.
		MONA_API auto SetOptionalNumber(TAttribute<std::optional<FNumericValue>> Source, std::string MixedLabel) -> void;
		auto IsUndetermined() const -> bool { return !Undetermined.empty(); }
		MONA_API auto GetValue() const -> int32;
		MONA_API auto SetValue(int32 NewValue) -> void;
		MONA_API auto IsEditingText() const -> bool;
		MONA_API auto HasValidationError() const -> bool;

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !IsEditingText(); }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		class MNumberEditor;
		MNumericDrag() = default;
		auto AcceptText(const std::string& Text) -> bool;
		auto ShowEditor() -> void;
		auto ShowDisplay(bool RestoreFocus) -> void;
		std::shared_ptr<MLabel> Caption, DisplayValue, Units;
		std::shared_ptr<MNumberEditor> Editor;
		MONA_API auto ApplyStyle(const FMonaNumericStyle& Value) -> void override;
		std::shared_ptr<MHorizontalBox> Row;
		FMonaBrush Range;
		FMonaFrameStyle Frame;
		auto Stepped(double Steps) const -> FNumericValue;
		auto ApplyNumber(FNumericValue Next) -> void;
		auto Display(FNumericValue Next) -> void;
		auto Preview(FNumericValue Next, EMonaEdit Phase = EMonaEdit::Preview) -> bool;
		auto Finish(bool bAccept) -> void;
		FMonaNumber Format;
		std::string Undetermined;
		FNumericValue Value = 0;
		FNumericValue Original = 0;
		FNumericValue Proposed = 0;
		float Origin = 0;
		bool bEditing = false;
		bool bChanged = false;
		FNumericEdit Edit;
	};

	class MScrollBox : public MPanel
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		explicit MScrollBox(float Padding = 0) : RevealPadding(std::isfinite(Padding) ? std::max(0.f, Padding) : 0.f) {}
		MONA_API auto RevealRow(size_t Index) -> void;
		MONA_API auto ScrollBy(float Delta) -> void;
		auto GetOffset() const -> float { return Offset; }

	protected:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto IsVerticalScrollOwner() const -> bool override { return true; }
		MONA_API auto RevealRect(FMonaRect Target) -> float override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		mutable float Offset = 0;
		float RevealPadding;
		mutable std::vector<float> RowEnds;
		mutable std::optional<size_t> RequestedRow;
	};
}
