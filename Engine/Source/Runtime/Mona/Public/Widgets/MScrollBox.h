#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Widgets/MWidget.h"

namespace Durin
{
	class MScrollBox : public MPanel
	{
		auto GetClipping() const -> EMonaClipping override { return EMonaClipping::ClipToBounds; }

	public:
		struct FArguments { float RevealPadding = 0; };
		auto Construct(FArguments Args) -> void
		{
			RevealPadding = std::isfinite(Args.RevealPadding) ? std::max(0.f, Args.RevealPadding) : 0.f;
		}
		MONA_API auto RevealRow(size_t Index) -> void;
		MONA_API auto ScrollBy(float Delta) -> void;
		auto GetOffset() const -> float { return Offset; }

	protected:
		MONA_API auto ComputeDesiredSize() const -> FVector2f override;
		MONA_API auto OnArrangeChildren(FMonaRect Bounds, const FArrangeChild& Arrange) const -> void override;
		auto IsVerticalScrollOwner() const -> bool override { return true; }
		MONA_API auto RevealRect(FMonaRect Target) -> float override;
		MONA_API auto OnMouseWheel(const FMonaGeometry& Geometry, const FMonaPointerEvent& Event) -> FMonaReply override;

	private:
		mutable float Offset = 0;
		float RevealPadding = 0;
		mutable std::vector<float> RowEnds;
		mutable std::optional<size_t> RequestedRow;
	};
}
