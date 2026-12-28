#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	// Each area owns its live splitter tree. Only foreground bodies are mounted.
	class MDockingArea final : public MSizeBox
	{
		using MSizeBox::SetContent;

	public:
		using FResolve = std::function<std::shared_ptr<MWidget>(const Dock::FKey&)>;
		using FRequest = std::function<void(Dock::FEdit)>;
		using FDrop = std::function<void(Dock::FEdit, FVector2d)>;
		MONA_API MDockingArea(const Dock::FProfile& Profile, FResolve Resolve, FRequest Request,
			FDrop Drop = {}, FResolve MakeTabContent = {});
		DURIN_NONCOPYABLE(MDockingArea)

		// Outside traversal, transfer changed slots together before publishing.
		// A null node retires the area.
		struct FTransfer
		{
			MDockingArea* Area;
			const Dock::FNode* Node;
		};
		MONA_API static auto Transfer(std::span<const FTransfer> Areas, const std::function<bool()>& Publish,
			const std::function<bool()>& BeforeDetach = {}) -> bool;
		MONA_API auto SetLayout(const Dock::FNode& Node, const std::function<bool()>& Publish = {}) -> bool;
		MONA_API auto Focus(const Dock::FKey& Key) const -> bool;
		MONA_API auto ContainsTab(const Dock::FKey& Key) const -> bool;
		MONA_API auto GetFirstForegroundTab() const -> const Dock::FKey*;
		MONA_API auto GetStackCount() const -> size_t;
		MONA_API auto IsVisible(const Dock::FKey& Key) const -> bool;

	private:
		struct FState;
		std::shared_ptr<FState> State;
	};
}
