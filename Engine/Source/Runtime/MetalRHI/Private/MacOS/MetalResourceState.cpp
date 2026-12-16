#include "MetalResourceState.h"
#include "RHITransition.h"
#include "Backend/RHIValidation.h"
#include "MetalBuffer.h"
#include "MetalTexture.h"

namespace Durin
{
	auto ApplyMetalTransitions(std::span<const FRHITransitionInfo> Transitions) -> std::optional<std::string>
	{
		if (auto Valid = ValidateTransitions(Transitions); !Valid) return Valid.error();
		for (const auto& Transition : Transitions)
		{
			if (Transition.Buffer && !dynamic_cast<FMetalBuffer*>(Transition.Buffer))
				return "Metal buffer transition requires a native Metal buffer.";
			if (Transition.Texture && !dynamic_cast<FMetalTexture*>(Transition.Texture))
				return "Metal texture transition requires a native Metal texture.";
			if (auto Valid = RHIValidation::CheckTransition(Transition); !Valid) return Valid.error();
		}
		for (const auto& Transition : Transitions) RHIValidation::Commit(Transition);
		return {};
	}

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
