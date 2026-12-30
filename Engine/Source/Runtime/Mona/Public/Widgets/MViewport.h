#pragma once

#include "CoreMinimal.h"

#include "MonaAPI.h"
#include "Rendering/ViewportDisplaySource.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	// Presents a neutral display source inside the Mona widget tree without owning its lifetime.
	class MViewport : public MLeafWidget
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		struct FArguments
		{
			FVector2f DesiredSize = {640, 360};
			std::shared_ptr<IViewportDisplaySource> DisplaySource;
		};
		explicit MViewport(FArguments Args) : DesiredSize(Args.DesiredSize), DisplaySource(Args.DisplaySource) {}
		MONA_API auto SetDesiredSize(const FVector2f& InDesiredSize) -> void;

		MONA_API auto SetDisplaySource(const std::shared_ptr<IViewportDisplaySource>& InDisplaySource) -> void;

		MONA_API auto GetDisplaySource() const -> std::shared_ptr<IViewportDisplaySource>;

	protected:
		MViewport() : MViewport(FArguments{}) {}
		auto ComputeDesiredSize() const -> FVector2f override { return DesiredSize; }
		auto OnPaint(FMonaWindowElementList& Out, FMonaRect Bounds, FMonaRect Clip) const -> void override
		{
			Out.push_back({Bounds, Clip, 0xffffffffu, DisplaySource});
		}

	private:
		// Logical widget size requested from the layout system.
		FVector2f DesiredSize;

		// The widget observes the source without extending its producer lifetime.
		std::weak_ptr<IViewportDisplaySource> DisplaySource;
	};
}
