#pragma once

#include "RHIResources.h"
#include "Rendering/ViewportDisplaySource.h"

namespace Durin
{
	template<class T>
	class TMonaRHIResource final : public IMonaRenderResource
	{
	public:
		explicit TMonaRHIResource(T* InResource) : Resource(InResource) {}

		auto Matches(const IMonaRenderResource& Other) const -> bool override
		{
			const auto* Bound = dynamic_cast<const TMonaRHIResource*>(&Other);
			return Bound && Bound->Resource == Resource;
		}

		const TRefCountPtr<T> Resource;
	};

	template<class T>
	auto MakeMonaResource(T* Resource) -> FMonaResourceHandle
	{
		return Resource ? std::make_shared<TMonaRHIResource<T>>(Resource) : nullptr;
	}

	template<class T>
	auto ResolveMonaResource(const FMonaResourceHandle& Handle) -> TRefCountPtr<T>
	{
		const auto* Bound = dynamic_cast<const TMonaRHIResource<T>*>(Handle.get());
		return Bound ? Bound->Resource : TRefCountPtr<T>{};
	}
}
