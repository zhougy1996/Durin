#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	struct FMonaTextStyle
	{
		std::string Family = "Segoe UI";
		float FontSize = 16;
		uint32 Foreground = 0xfff6f3ed;
		bool bUseGlyphAtlas = true;
		auto operator==(const FMonaTextStyle&) const -> bool = default;
	};

	struct FMonaFrameStyle
	{
		uint32 Background = 0xff392d24;
		uint32 Focus = 0xffedc36a;
		uint32 Pressed = 0xff786138;
		auto operator==(const FMonaFrameStyle&) const -> bool = default;
	};

	struct FMonaStyle
	{
		FMonaTextStyle Text;
		float Padding = 8;
		FMonaFrameStyle Frame;
		uint32 Selection = 0xff744930;
		uint32 Error = 0xff7777ff;
		uint32 Disabled = 0xff999999;
		auto operator==(const FMonaStyle&) const -> bool = default;
	};

	class MLabel : public MLeafWidget
	{
	public:
		MONA_API explicit MLabel(std::string InText, FMonaStyle InStyle = {});
		MONA_API auto SetText(std::string Value) -> void;
		MONA_API virtual auto SetStyle(FMonaStyle Value) -> void;
		auto GetText() const -> const std::string& { return Text; }

	protected:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;
		auto GetStyle() const -> const FMonaStyle& { return Style; }

	private:
		std::string Text;
		FMonaStyle Style;
		mutable std::shared_ptr<const FMonaTextLayout> Layout;
	};

	class MBorder : public MCompoundWidget
	{
	public:
		explicit MBorder(FMonaFrameStyle Style = {}) : Frame(Style) {}
		auto SetContent(const std::shared_ptr<MWidget>& Content, FMonaSlot Slot = {}) -> bool
		{
			return ReplaceContent(Content, Slot);
		}
		MONA_API auto SetFrameStyle(FMonaFrameStyle Style) -> void;

	protected:
		virtual auto IsPressed() const -> bool { return false; }
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		FMonaFrameStyle Frame;
	};

	class MButton final : public MBorder
	{
	public:
		explicit MButton(std::function<void()> OnClick, FMonaFrameStyle Style = {})
			: MBorder(Style), Click(std::move(OnClick)) {}
		MONA_API static auto Create(std::string Caption, std::function<void()> OnClick, FMonaStyle Style = {})
			-> std::shared_ptr<MButton>;
		MONA_API auto SetText(std::string Caption) -> void;

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		auto IsPressed() const -> bool override { return bPressed; }
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		std::function<void()> Click;
		bool bPressed = false;
	};

	// Setters synchronize the display silently. User input requests a change from the owner.
	class MCheckBox final : public MLabel
	{
	public:
		MCheckBox(std::string Caption, bool Initial, std::function<void(bool)> OnChange, FMonaStyle Style = {})
			: MLabel(std::move(Caption), std::move(Style)), Change(std::move(OnChange)), bChecked(Initial) {}
		MONA_API auto SetChecked(bool Value) -> void;
		auto IsChecked() const -> bool { return bChecked; }

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return true; }
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		std::function<void(bool)> Change;
		bool bChecked;
		bool bPressed = false;
	};

	class MScrollBox;
	// The root hosts the options separately. Keyboard focus stays with the anchor.
	class MComboBox final : public MLabel
	{
	public:
		MONA_API MComboBox(std::string Caption, std::vector<std::string> Options,
			std::function<void(size_t)> OnSelect, FMonaStyle Style = {});
		MONA_API auto SetStyle(FMonaStyle Value) -> void override;
		MONA_API auto SetSelection(std::optional<size_t> Index, std::string_view Unknown = {}) -> void;
		auto GetSelection() const -> std::optional<size_t> { return Selected; }
		auto IsOpen() const -> bool { return !Menu.expired(); }

	protected:
		auto SupportsKeyboardFocus() const -> bool override { return !Options.empty(); }
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;
		MONA_API auto OnPaint(FMonaPaintList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override;

	private:
		class MOption;
		class MMenu;
		auto OpenMenu() -> void;
		auto Choose(size_t Index) -> void;
		MONA_API auto OnPopupDismissed() -> void override;
		auto UpdateCaption() -> void;
		std::string Caption, Unknown;
		std::vector<std::string> Options;
		std::function<void(size_t)> Select;
		std::optional<size_t> Selected;
		size_t Highlight = 0;
		bool bPressed = false;
		std::weak_ptr<MMenu> Menu;
	};

	enum class EMonaTextCommit { Enter, FocusTransfer };

	// Shared draft, selection and text gestures. The owner accepts or rejects a complete draft.
	class MTextEntry : public MLabel
	{
	public:
		auto IsEditingText() const -> bool { return Draft != nullptr; }
		MONA_API auto GetDraft() const -> std::string_view;
		MONA_API auto HasValidationError() const -> bool;

	protected:
		using MLabel::MLabel;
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
		MONA_API MEditableText(std::string Initial, FCommit OnCommit, FMonaStyle Style = {});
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
		std::optional<double> Minimum;
		std::optional<double> Maximum;
		double Step = 1;
		int Precision = 0;
		std::string Caption;
		std::string Units;
		bool bInteger = false;
	};

	class MNumericDrag final : public MCompoundWidget
	{
	public:
		using FEdit = std::function<void(EMonaEdit, int32)>;
		MONA_API static auto Create(int32 Initial, int32 Min, int32 Max, FEdit OnEdit, FMonaStyle Style = {})
			-> std::shared_ptr<MNumericDrag>;
		using FNumericEdit = std::function<std::optional<double>(EMonaEdit, double)>;
		MONA_API static auto Create(double Initial, FMonaNumber Format, FNumericEdit OnEdit, FMonaStyle Style = {})
			-> std::shared_ptr<MNumericDrag>;
		// Only detached, idle controls may switch editing targets.
		MONA_API auto RebindNumber(double Initial, FMonaNumber Format, FNumericEdit OnEdit) -> bool;
		auto GetNumber() const -> double { return Value; }
		MONA_API auto SetNumber(double NewValue) -> void;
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
		FMonaFrameStyle Frame;
		auto Display(double Next) -> void;
		auto Preview(double Next, EMonaEdit Phase = EMonaEdit::Preview) -> bool;
		auto Finish(bool bAccept) -> void;
		FMonaNumber Format;
		double Value = 0;
		double Original = 0;
		double Proposed = 0;
		float Origin = 0;
		bool bEditing = false;
		bool bChanged = false;
		FNumericEdit Edit;
	};

	class MScrollBox : public MPanel
	{
	public:
		MONA_API auto RevealRow(size_t Index) -> void;
		MONA_API auto ScrollBy(float Delta) -> void;
		auto GetOffset() const -> float { return Offset; }

	protected:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		MONA_API auto RevealChild(const MWidget& Child) -> void override;
		MONA_API auto OnInput(const FMonaInput& Event) -> FMonaReply override;

	private:
		mutable float Offset = 0;
		mutable std::vector<float> RowEnds;
		mutable std::optional<size_t> RequestedRow;
	};
}
