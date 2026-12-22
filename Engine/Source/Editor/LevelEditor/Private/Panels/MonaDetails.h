#pragma once

#include "CoreMinimal.h"
#include "DObject/WeakObjectPtr.h"
#include "Delegates/Delegate.h"
#include "Widgets/MControls.h"

namespace Durin
{
	class DSceneComponent;
	class DTransactor;
	class MWindow;
	namespace PropertyEditor { class FComponentNumberEdit; }
}

namespace Durin::LevelEditor
{
	class ILevelEditor;

	// Lives with the level toolkit. Widget callbacks only borrow the current binding.
	class FMonaDetails : public std::enable_shared_from_this<FMonaDetails>
	{
	public:
		FMonaDetails(ILevelEditor& InEditor, std::function<bool()> InPrepare, std::function<void(bool)> InReplay)
			: Editor(InEditor), Prepare(std::move(InPrepare)), Replay(std::move(InReplay)) {}
		~FMonaDetails();
		auto Open(DTransactor& History) -> void;
		auto Attach(const std::shared_ptr<MWindow>& Panel, DTransactor& History) -> void;
		auto Refresh() -> void;
		auto Settle(bool bCommit) -> bool;
		auto Close() -> void;

	private:
		using FBinding = PropertyEditor::FComponentNumberEdit;
		struct FRow
		{
			std::shared_ptr<FBinding> Binding;
			std::shared_ptr<MNumericDrag> Control;
		};
		auto Selected() const -> DSceneComponent*;
		auto CanEdit(DSceneComponent* Target) const -> bool;
		auto IsCurrent() const -> bool;
		auto Build(DSceneComponent* Target) -> std::shared_ptr<MScrollBox>;
		auto Edit(const std::shared_ptr<FBinding>& Binding, EMonaEdit Phase, double Value) -> std::optional<double>;

		ILevelEditor& Editor;
		std::function<bool()> Prepare;
		std::function<void(bool)> Replay;
		std::weak_ptr<MWindow> Window;
		TWeakObjectPtr<DSceneComponent> Selection;
		TWeakObjectPtr<DTransactor> Transactions;
		FDelegateHandle PropertyChanged, Undo, Redo;
		std::vector<FRow> Rows;
		std::shared_ptr<FBinding> Active;
		uint64 Generation = 0;
		bool bWritable = false;
		bool bRebuild = true;
		bool bRefresh = false;
	};
}
