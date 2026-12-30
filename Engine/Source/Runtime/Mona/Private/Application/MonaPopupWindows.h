#pragma once

#include "Rendering/MonaElementBatcher.h"
#include "Framework/Application/MenuStack.h"
#include "Widgets/MWindow.h"

namespace Durin::Mona
{
	// A popup borrows the owner's layout and input root, but never its GPU buffers.
	struct FPopupWindow
	{
		std::shared_ptr<MWindow> Window;
		uint64 MenuId = 0;
		FMonaElementBatcher Batcher;
		std::optional<FMonaSurfaceSubmission> Submission;

		auto Present(const FMonaPopupLayer& Layer, FVector2f Logical, FVector2f Position, FVector2f Pixels) -> void
		{
			if (Window->GetWindowSize() != Pixels) Window->ReshapeWindow(Position, Pixels);
			else if (Window->GetScreenPosition() != Position) Window->MoveWindowTo(Position);
			if (!Window->GetNativeWindow()->IsVisible()) Window->ShowWindow();
			Submission = Batcher.AddCachedElements(Layer.Elements, Logical, Window->GetViewportSize());
		}

		auto Hide() -> void
		{
			Submission.reset();
			if (Window->GetNativeWindow()->IsVisible()) Window->HideWindow();
		}
	};

	// The tooltip belongs to the host. Each menu window belongs to one push,
	// even if its replacement uses the same anchor, dimensions and depth.
	struct FPopupWindows
	{
		std::shared_ptr<FPopupWindow> ToolTip;
		std::vector<std::shared_ptr<FPopupWindow>> Menus;

		// Remove the branch before requesting destruction. Its native children
		// follow the first removed window through the normal hierarchy queue.
		auto DetachFrom(size_t Depth) -> std::shared_ptr<MWindow>
		{
			if (Depth >= Menus.size()) return {};
			auto First = Menus[Depth]->Window;
			while (Menus.size() > Depth)
			{
				auto Old = std::move(Menus.back());
				Menus.pop_back();
				Old->Hide();
			}
			return First;
		}

		auto DetachMenu(const std::shared_ptr<MWindow>& Window) -> uint64
		{
			auto Entry = std::ranges::find(Menus, Window, &FPopupWindow::Window);
			if (Entry == Menus.end()) return 0;
			const auto Id = (*Entry)->MenuId;
			DetachFrom(Entry - Menus.begin());
			return Id;
		}
	};
}
