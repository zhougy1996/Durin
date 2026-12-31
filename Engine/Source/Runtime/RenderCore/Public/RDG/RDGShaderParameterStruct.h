#pragma once

#include "CoreMinimal.h"
#include "RDG/RDGParameterStruct.h"
#include "Shader/Shader.h"

#define PRIVATE_RDG_FIELD() \
	static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata

#define RDG_SHADER_UNIFORM_BUFFER_REF(UniformType, MemberName) \
	TRDGUniformBufferRef<UniformType> MemberName; \
	PRIVATE_RDG_FIELD() \
	{ \
		return RDG_MEMBER(FParameters, MemberName); \
	}

#define RDG_SHADER_TEXTURE_SRV(MemberName) \
	FRDGTextureSRVRef MemberName = nullptr; \
	PRIVATE_RDG_SHADER_TEXTURE(MemberName, false)

#define RDG_SHADER_TEXTURE_SRV_ARRAY(MemberName, Count) \
	std::array<FRDGTextureSRVRef, Count> MemberName{}; \
	PRIVATE_RDG_SHADER_TEXTURE(MemberName, false)

#define RDG_SHADER_TEXTURE_UAV(MemberName, Discard) \
	FRDGTextureUAVRef MemberName = nullptr; \
	PRIVATE_RDG_SHADER_TEXTURE(MemberName, Discard)

#define PRIVATE_RDG_SHADER_TEXTURE(MemberName, Discard) \
	PRIVATE_RDG_FIELD() \
	{ \
		return RDG_MEMBER(FParameters, MemberName, ERHIAccess::None, Discard); \
	}

#define RDG_SHADER_STORAGE_BUFFER_SRV(MemberName) \
	PRIVATE_RDG_SHADER_BUFFER(MemberName, FRDGBufferSRVRef, false, false)

#define RDG_SHADER_STORAGE_BUFFER_UAV(MemberName, Discard) \
	PRIVATE_RDG_SHADER_BUFFER(MemberName, FRDGBufferUAVRef, false, Discard)

#define RDG_SHADER_TEXEL_BUFFER_SRV(MemberName) \
	PRIVATE_RDG_SHADER_BUFFER(MemberName, FRDGBufferSRVRef, true, false)

#define RDG_SHADER_TEXEL_BUFFER_UAV(MemberName, Discard) \
	PRIVATE_RDG_SHADER_BUFFER(MemberName, FRDGBufferUAVRef, true, Discard)

#define PRIVATE_RDG_SHADER_BUFFER(MemberName, ViewType, Texel, Discard) \
	ViewType MemberName = nullptr; \
	PRIVATE_RDG_FIELD() \
	{ \
		return RDG_MEMBER(FParameters, MemberName, ERHIAccess::None, Discard, Texel); \
	}

#define RDG_DISPATCH_INDIRECT_ARGS() \
	FRDGBufferRef IndirectArgs = nullptr; \
	PRIVATE_RDG_FIELD() \
	{ \
		return RDG_MEMBER(FParameters, IndirectArgs, ERHIAccess::IndirectArgumentRead); \
	}

#define RENDER_TARGET_BINDING_SLOTS() \
	FRenderTargetBindingSlots RenderTargets; \
	PRIVATE_RDG_FIELD() \
	{ \
		return RDG_MEMBER(FParameters, RenderTargets); \
	}
