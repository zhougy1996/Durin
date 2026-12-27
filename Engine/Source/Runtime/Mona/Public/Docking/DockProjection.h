#pragma once

#include "CoreMinimal.h"
#include "Docking/DockLayout.h"
#include "MonaAPI.h"

namespace Durin
{
	class MWidget;
	class MSizeBox;

	// A projection is built off-tree. Only the selected tab in each stack owns a slot.
	class FDockProjection final : public std::enable_shared_from_this<FDockProjection>
	{
	public:
		using FResolve = std::function<std::shared_ptr<MWidget>(const Dock::FKey&)>;
		using FRequest = std::function<void(Dock::FEdit)>;
		using FDrop = std::function<void(Dock::FEdit, FVector2d)>;
		struct FTransfer
		{
			MSizeBox* Host;
			FDockProjection* Previous;
			FDockProjection* Next;
		};
		MONA_API static auto Transfer(std::span<const FTransfer> Areas, const std::function<bool()>& Publish) -> bool;

		MONA_API static auto Create(const Dock::FProfile& Profile, const Dock::FNode& Node,
			const FResolve& Resolve, FRequest Request, FDrop Drop = {}, const FResolve& MakeTabContent = {}) -> std::shared_ptr<FDockProjection>;
		// Called outside traversal. Roll back ownership if publishing the new tree fails.
		MONA_API auto Mount(MSizeBox& Host, FDockProjection* Previous = nullptr,
			const std::function<bool()>& Publish = {}) -> bool;
		MONA_API auto Focus(const Dock::FKey& Key) const -> bool;
		MONA_API auto IsVisible(const Dock::FKey& Key) const -> bool;

	private:
		struct FSlot
		{
			Dock::FKey Key;
			std::shared_ptr<MSizeBox> Box;
			std::shared_ptr<MWidget> Body;
			std::shared_ptr<MWidget> Tab;
		};
		auto Build(const Dock::FProfile& Profile, const Dock::FNode& Node, const FResolve& Resolve, const FResolve& MakeTabContent)
			-> std::shared_ptr<MWidget>;
		auto Attach() -> bool;
		auto Detach() -> void;

		FRequest RequestEdit;
		FDrop RequestDrop;
		std::shared_ptr<MWidget> Root;
		std::vector<FSlot> Slots;
		bool bLive = false;
	};
}
