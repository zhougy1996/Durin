#pragma once

#include "RenderResource.h"

namespace Durin
{
	// Water owns the layout and upload. The renderer only binds the current view of the buffer.
	class FWaterSceneData : public FRenderResource
	{
	public:
		auto GetBuffer() const -> const FBufferRHIRef& { return Buffer; }
	protected:
		FBufferRHIRef Buffer;
	};
}
