#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"
#include "../RHITransition.h"

namespace Durin
{
	struct FRHITransitionDesc final
	{
		std::vector<FRHITransitionInfo> Infos;
	};

	// Execution-local, single-use begin/end transition metadata. The object owns
	// every referenced resource until both recorded commands and backend use end.
	class FRHITransition
	{
	public:
		RHI_API virtual ~FRHITransition();
		auto GetInfos() const -> std::span<const FRHITransitionInfo> { return Infos; }

		auto GetResolvedInfos() const -> std::span<const FRHITransitionInfo> { return Resolved.empty() ? Infos : Resolved; }

	protected:
		RHI_API explicit FRHITransition(FRHITransitionDesc Desc);

	private:
		friend class FDynamicRHI;
		friend class FRHICommandListBase;
		RHI_API void Resolve();
		std::vector<FRHITransitionInfo> Resolved;
		std::vector<FRHITransitionInfo> Infos;
		std::vector<TRefCountPtr<FRHIResource>> Owners;
	};
}
