#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Math/NumericValue.h"
#include "Styling/MonaStyle.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MTextBlock : public MLeafWidget
	{
	public:
		explicit MTextBlock(std::string Value) : Text(std::move(Value)) {}
		MONA_API auto SetText(std::string Value) -> void;
		auto GetText() const -> const std::string& { return Text; }

	protected:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto ApplyLabel(const FMonaLabelStyle& Value) -> void;
		auto GetStyle() const -> const FMonaLabelStyle& { return Style; }

	private:
		std::string Text;
		FMonaLabelStyle Style;
		mutable std::shared_ptr<const FMonaTextLayout> Layout;
	};

	class MLabel : public TMonaStyled<MTextBlock, &FMonaStyles::Label>
	{
	public:
		MLabel(std::string Text, FMonaLabelStyle FMonaStyles::* Role)
			: TMonaStyled(std::move(Text)) { SetStyleRole(Role); }
		explicit MLabel(std::string Text, std::optional<FMonaLabelStyle> Style = {})
			: TMonaStyled(std::move(Text)) { InitializeStyle(std::move(Style)); }

	private:
		auto ApplyStyle(const FMonaLabelStyle& Value) -> void override { ApplyLabel(Value); }
	};

	class MTableRow : public TMonaStyled<MTableRowBase, &FMonaStyles::TableRow>
	{
	public:
		explicit MTableRow(std::optional<FMonaTableRowStyle> Style = {}) { InitializeStyle(std::move(Style)); }

	protected:
		MONA_API auto ApplyStyle(const FMonaTableRowStyle& Value) -> void override;
		MONA_API auto OnPaintDragOver(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		FMonaTableRowStyle Style;
	};

	class MBorder : public MCompoundWidget
	{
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
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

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
		std::weak_ptr<MWidget> Panel, Restore, PendingFocus;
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
		explicit MButton(std::function<void()> OnClick)
			: Click(std::move(OnClick)) {}
		MONA_API static auto Create(std::string Caption, std::function<void()> OnClick, std::optional<FMonaButtonStyle> Style = {})
			-> std::shared_ptr<MButton>;
		MONA_API auto SetText(std::string Caption) -> void;

	private:
		auto Activate(EMonaInputSource) -> void override { if (Click) Click(); }
		MONA_API auto ApplyStyle(const FMonaButtonStyle& Style) -> void override;
		std::weak_ptr<MLabel> CaptionLabel;
		std::function<void()> Click;
	};

	// Setters synchronize the display silently. User input requests a change from the owner.
	class MCheckBox final : public TMonaStyled<MPressable, &FMonaStyles::CheckBox>
	{
	public:
		using FChange = std::function<void(bool)>;
		MONA_API static auto Create(std::string Caption, bool Initial, FChange Change, std::optional<FMonaCheckBoxStyle> Style = {})
			-> std::shared_ptr<MCheckBox>;
		MONA_API static auto Create(std::shared_ptr<MWidget> Content, bool Initial, FChange Change, std::optional<FMonaCheckBoxStyle> Style = {})
			-> std::shared_ptr<MCheckBox>;
		MONA_API auto SetChecked(bool Value) -> void;
		auto IsChecked() const -> bool { return bChecked; }

	private:
		using MBorder::SetContent;
		MCheckBox(bool Initial, FChange Handler)
			: Change(std::move(Handler)), bChecked(Initial) {}
		auto Activate(EMonaInputSource) -> void override { if (Change) Change(!bChecked); }
		MONA_API auto ApplyStyle(const FMonaCheckBoxStyle& Style) -> void override;
		std::shared_ptr<MHorizontalBox> Row;
		std::shared_ptr<class MStateImage> Indicator;
		std::shared_ptr<MLabel> CaptionLabel;
		FChange Change;
		bool bChecked;
	};

	// The root hosts the options separately. Keyboard focus stays with the anchor.
	class MComboBox final : public TMonaStyled<MPressable, &FMonaStyles::Combo>
	{
	public:
		using FSelect = std::function<void(size_t)>;
		MONA_API static auto Create(std::string Caption, std::vector<std::string> Options,
			FSelect Select, std::optional<FMonaComboStyle> Style = {}) -> std::shared_ptr<MComboBox>;
		MONA_API auto SetSelection(std::optional<size_t> Index, std::string_view Unknown = {}) -> void;
		auto GetSelection() const -> std::optional<size_t> { return Selected; }
		auto IsOpen() const -> bool { return !Menu.expired(); }

	private:
		using MBorder::SetContent;
		using MWidget::DismissPopup;
		MComboBox() = default;
		auto SupportsKeyboardFocus() const -> bool override { return !Options.empty(); }
		MONA_API auto Activate(EMonaInputSource Source) -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		class MOption;
		class MMenu;
		auto OpenMenu() -> void;
		auto Choose(size_t Index) -> void;
		MONA_API auto OnPopupDismissed() -> void override;
		MONA_API auto ApplyStyle(const FMonaComboStyle& Value) -> void override;
		FMonaComboStyle Style;
		std::shared_ptr<MHorizontalBox> Row;
		std::shared_ptr<MLabel> Caption, ValueLabel;
		std::shared_ptr<MStateImage> Arrow;
		std::string Unknown;
		std::vector<std::string> Options;
		FSelect Select;
		std::optional<size_t> Selected;
		size_t Highlight = 0;
		std::weak_ptr<MMenu> Menu;
	};

	enum class EMonaTextCommit { Enter, FocusTransfer, Accept };

	// Shared draft, selection and text gestures. The owner accepts or rejects a complete draft.
	class MTextEntry : public TMonaStyled<MTextBlock, &FMonaStyles::Editable>
	{
	public:
		auto IsEditingText() const -> bool { return Draft != nullptr; }
		MONA_API auto GetDraft() const -> std::string_view;
		MONA_API auto HasValidationError() const -> bool;

	protected:
		MTextEntry(std::string Text, std::optional<FMonaEditableStyle> Style)
			: TMonaStyled(std::move(Text)) { InitializeStyle(std::move(Style)); }
		MONA_API auto ApplyStyle(const FMonaEditableStyle& Style) -> void override;
		FMonaEditableStyle EditStyle;
		MONA_API auto BeginText(std::string Initial, bool SelectAll) -> void;
		MONA_API auto CancelText() -> void;
		virtual auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool = 0;
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		struct FDraft;
		std::shared_ptr<FDraft> Draft;
	};

	class MEditableText final : public MTextEntry
	{
	public:
		using FCommit = std::function<bool(const std::string&, EMonaTextCommit)>;
		MONA_API MEditableText(std::string Initial, FCommit OnCommit, std::optional<FMonaEditableStyle> Style = {});
		MONA_API auto SetText(std::string Value) -> void;
		MONA_API auto SetReadOnly(bool ReadOnly) -> void;

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !bReadOnly; }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		MONA_API auto AcceptText(const std::string& Text, EMonaTextCommit Reason) -> bool override;

	private:
		FCommit Commit;
		bool bReadOnly = false;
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
	public:
		using FEdit = std::function<void(EMonaEdit, int32)>;
		MONA_API static auto Create(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, std::optional<FMonaNumericStyle> Style = {})
			-> std::shared_ptr<MNumericDrag>;
		using FNumericEdit = std::function<std::optional<FNumericValue>(EMonaEdit, FNumericValue)>;
		MONA_API static auto Create(FNumericValue Initial, FMonaNumber Format, FNumericEdit OnEdit, std::optional<FMonaNumericStyle> Style = {})
			-> std::shared_ptr<MNumericDrag>;
		// Only detached, idle controls may switch editing targets.
		MONA_API auto RebindNumber(FNumericValue Initial, FMonaNumber Format, FNumericEdit OnEdit) -> bool;
		auto GetNumber() const -> double { return Value.AsDouble(); }
		auto GetNumericValue() const -> FNumericValue { return Value; }
		MONA_API auto SetNumber(FNumericValue NewValue) -> void;
		// Keep the input type but require an explicit text proposal for mixed values.
		MONA_API auto SetUndetermined(std::string Label) -> void;
		MONA_API auto GetValue() const -> int32;
		MONA_API auto SetValue(int32 NewValue) -> void;
		MONA_API auto IsEditingText() const -> bool;
		MONA_API auto HasValidationError() const -> bool;

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !IsEditingText(); }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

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
