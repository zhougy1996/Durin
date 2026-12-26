#pragma once

#include "CoreMinimal.h"
#include "DynamicRHI.h"
#include "Backend/RHIValidation.h"
#include "RHICommandList.h"
#include "RHIResources.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	// Account native lifetime separately from pool lifetime without consuming VRAM.
	template<typename Resource>
	class TAccountedRDGResource final : public Resource
	{
	public:
		template<typename Desc>
		TAccountedRDGResource(const Desc& InDesc, uint64 InBytes, uint64& InLiveBytes)
			: Resource(InDesc), Bytes(InBytes), LiveBytes(InLiveBytes)
		{
			LiveBytes += Bytes;
		}
		~TAccountedRDGResource() override { LiveBytes -= Bytes; }
	private:
		uint64 Bytes;
		uint64& LiveBytes;
	};

	// A scoped CPU backend exercises the production allocator and graph transaction.
	class FRDGAllocationTestRHI final : public FDynamicRHI
	{
	public:
		FRDGAllocationTestRHI() : Previous(GDynamicRHI) { GDynamicRHI = this; }
		~FRDGAllocationTestRHI() override
		{
			RHIFlushDeferredResources();
			EXPECT_EQ(LiveBytes, 0u);
			GDynamicRHI = Previous;
		}
		uint64 LiveBytes = 0, PeakBytes = 0;
		uint32 Creates = 0, Collections = 0;
		bool bSupportAliasing = false;
		bool bRejectRoot = false;
		uint32 RootAttempts = 0;
		auto RHITryCreateTransientTextureRoot(FRHICommandListBase& Commands,
			const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
		{
			++RootAttempts;
			if (bRejectRoot) return {};
			auto Root = FDynamicRHI::RHITryCreateTransientTextureRoot(Commands, Desc);
#if ENABLE_RHI_VALIDATION
			if (Root) Root->GetValidationState().InitTransient();
#endif
			return Root;
		}
		auto RHITryCreateTransientBufferRoot(FRHICommandListImmediate& Commands,
			const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
		{
			++RootAttempts;
			if (bRejectRoot) return {};
			auto Root = FDynamicRHI::RHITryCreateTransientBufferRoot(Commands, Desc);
#if ENABLE_RHI_VALIDATION
			if (Root) Root->GetValidationState().InitTransient();
#endif
			return Root;
		}
		FRHIQueueCapabilities Queues;
		auto RHIGetQueueCapabilities() const -> const FRHIQueueCapabilities& override { return Queues; }
		uint32 AliasCreates = 0;
		auto RHISupportsTransientAliasing() const -> bool override { return bSupportAliasing; }
		template<typename Resource> class TAlias final : public Resource
		{
		public:
			template<typename Desc> TAlias(const Desc& Description, Resource* InSource)
				: Resource(Description), Source(InSource) {}
			TRefCountPtr<Resource> Source;
		};
		auto RHICreateAliasedTexture(const FRHITextureCreateDesc& Desc, FRHITexture* Source) noexcept -> FTextureRHIRef override
		{
			++AliasCreates;
			auto Alias = MakeRefCount<TAlias<FRHITexture>>(Desc, Source);
#if ENABLE_RHI_VALIDATION
			Alias->GetValidationState().InitTransient(&Source->GetValidationState());
#endif
			return Alias;
		}
		auto RHICreateAliasedBuffer(const FRHIBufferCreateDesc& Desc, FRHIBuffer* Source) noexcept -> FBufferRHIRef override
		{
			++AliasCreates;
			auto Alias = MakeRefCount<TAlias<FRHIBuffer>>(Desc, Source);
#if ENABLE_RHI_VALIDATION
			Alias->GetValidationState().InitTransient(&Source->GetValidationState());
#endif
			return Alias;
		}
		auto Init(ERHIInitializationMode) -> void override {}
		auto Shutdown() -> void override {}
		auto RHIBeginFrame(const FRHIBeginFrameArgs&) -> void override {}
		auto RHIEndFrame() -> void override {}
		auto RHICreateViewport(const FRHIViewportCreateInfo&) -> FViewportRHIRef override { return {}; }
		auto RHIResizeViewport(FRHIViewport*, uint32, uint32, bool) -> void override {}
		auto RHICreateGraphicsPipelineState(FName, const FGraphicsPipelineStateInitializer&) noexcept -> TRefCountPtr<FRHIGraphicsPipelineState> override { return {}; }
		auto RHIGetDefaultContext() -> IRHICommandContext* override { return nullptr; }
		auto RHIGetViewportBackBuffer(FRHIViewport*) -> FTextureRHIRef override { return {}; }
		auto RHICreateVertexDeclaration(const FVertexDeclarationElementList&) noexcept -> TRefCountPtr<FRHIVertexDeclaration> override { return {}; }
		auto RHIIsTextureSupported(const FRHITextureCreateDesc&) const -> bool override { return true; }
		auto RHICreateSampler(const FRHISamplerDesc&) noexcept -> TRefCountPtr<FRHISampler> override { return {}; }
		auto RHICreateShader(const FRHIShaderCreateDesc&) noexcept -> FShaderRHIRef override { return {}; }
		auto RHICreateTexture(FRHICommandListBase&, const FRHITextureCreateDesc& Desc) noexcept -> FTextureRHIRef override
		{
			++Creates;
			auto Resource = MakeRefCount<TAccountedRDGResource<FRHITexture>>(
				Desc, uint64(Desc.Extent.x) * Desc.Extent.y * 4, LiveBytes);
			PeakBytes = std::max(PeakBytes, LiveBytes);
			return Resource;
		}
		auto RHICreateBuffer(FRHICommandListImmediate&, const FRHIBufferCreateDesc& Desc) noexcept -> FBufferRHIRef override
		{
			++Creates;
			auto Resource = MakeRefCount<TAccountedRDGResource<FRHIBuffer>>(
				Desc, Desc.Size, LiveBytes);
			PeakBytes = std::max(PeakBytes, LiveBytes);
			return Resource;
		}
		auto RHICollectCompletedResources() -> void override
		{
			++Collections;
			RHIFlushDeferredResources();
		}
	private:
		FDynamicRHI* Previous;
	};
}
