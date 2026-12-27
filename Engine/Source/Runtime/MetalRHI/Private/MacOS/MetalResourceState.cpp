#include "MetalResourceState.h"

namespace Durin
{
	auto GetMetalCanonicalBufferAccess(EBufferUsageFlags Usage) -> ERHIAccess
	{
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::UnorderedAccess)) return ERHIAccess::GraphicsShaderReadWrite;
		ERHIAccess Access = ERHIAccess::None;
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::VertexBuffer)) Access |= ERHIAccess::VertexBufferRead;
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::IndexBuffer)) Access |= ERHIAccess::IndexBufferRead;
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::UniformBuffer)) Access |= ERHIAccess::GraphicsUniformRead;
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::ShaderResource | EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ByteAddressBuffer)) Access |= ERHIAccess::GraphicsShaderRead;
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::SourceCopy)) Access |= ERHIAccess::TransferRead;
		if (EnumHasAnyFlags(Usage, EBufferUsageFlags::DrawIndirect)) Access |= ERHIAccess::IndirectArgumentRead;
		return Access;
	}
}
