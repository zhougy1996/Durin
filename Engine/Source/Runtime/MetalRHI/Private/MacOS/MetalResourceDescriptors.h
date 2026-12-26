#pragma once

#include "CoreMinimal.h"
#include "MetalDeviceProfile.h"
#include "RHIResources.h"

#include <Metal/Metal.hpp>

namespace Durin
{
	auto MakeMetalTextureDescriptor(const FMetalTexturePlan& Plan)
		-> NS::SharedPtr<MTL::TextureDescriptor>;
	auto MakeMetalSamplerDescriptor(const FRHISamplerDesc& Desc)
		-> NS::SharedPtr<MTL::SamplerDescriptor>;
	auto MakeMetalTypedBufferView(MTL::Buffer& Buffer, const FMetalTypedBufferPlan& Plan)
		-> NS::SharedPtr<MTL::Texture>;
	// Source is borrowed for creation; the caller's RHI view retains its parent.
	auto MakeMetalTextureView(MTL::Texture* Source, const FRHITextureViewDesc& Desc)
		-> NS::SharedPtr<MTL::Texture>;
}
