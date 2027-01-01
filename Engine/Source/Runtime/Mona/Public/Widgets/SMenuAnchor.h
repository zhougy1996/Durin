#pragma once

#include "CoreMinimal.h"
#include "Styling/MonaBrush.h"
#include "Styling/MonaComboStyle.h"
#include "Framework/Commands/UICommandList.h"
#include "MonaAPI.h"
#include "Widgets/MPressable.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MLabel;
	class MStateImage;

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
	class SMenuAnchor : public MPressable
	{
	public:
		using FSelect = std::function<void(size_t)>;
		using FCapture = FUICommandList::FCapture;
		using FOnGetEntries = std::function<FMenuEntries()>;
		struct FArguments
		{
			TAttribute<std::string> Caption;
			FMenuEntries Entries;
			FOnGetEntries OnGetEntries;
			FCapture Capture;
		};
		MONA_API auto Construct(FArguments Args) -> void;
		using FOnGetContent = std::function<std::shared_ptr<MWidget>()>;
		using FOnIsOpenChanged = std::function<void(bool)>;
		auto SetOnGetMenuContent(FOnGetContent Get) -> void { OnGetMenuContent = std::move(Get); }
		auto SetOnMenuOpenChanged(FOnIsOpenChanged Changed) -> void { OnMenuOpenChanged = std::move(Changed); }
		MONA_API virtual auto SetIsOpen(bool Open, bool FocusMenu = true, int32 FocusUserIndex = 0) -> void;
		auto IsOpen() const -> bool { return bool(GetOpenPopup()); }
		MONA_API auto SetStyleName(FName Value) -> void;
		MONA_API auto SetStyle(FMonaComboStyle Value) -> void;
		MONA_API auto ClearStyle() -> void;

	protected:
		MONA_API virtual auto ApplyStyle(const FMonaComboStyle& Value) -> void;
		auto GetComboStyle() const -> const FMonaComboStyle& { return Style; }
		using MBorder::SetContent;
		using MWidget::DismissPopup;
		FMenuEntries Options;
		FSelect Select;
		TMonaAttribute<std::optional<size_t>, EMonaInvalidateWidgetReason::None> Selected;
		std::shared_ptr<MLabel> Caption, ValueLabel;
		std::shared_ptr<MHorizontalBox> Row;
		std::shared_ptr<MStateImage> Arrow;
		MONA_API auto InitializeStyle(std::optional<FMonaComboStyle> Value) -> void;
		MONA_API auto OnStyleChanged() -> void override;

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
		MONA_API auto OnMouseButtonDown(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseMove(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;
		MONA_API auto OnMouseCaptureLost(const FMonaCaptureLostEvent& Event) -> void override;
		MONA_API auto OnKeyDown(const FMonaGeometry& Geometry, const FMonaKeyEvent& Event) -> FMonaReply override;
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
		FName StyleName = "Combo";
		std::unique_ptr<FMonaComboStyle> LocalStyle;
	};
}
