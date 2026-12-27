#include "Backend/RHITransitionResolution.h"
#include "RHIResources.h"
#include "RHITransition.h"
#include "Backend/RHIValidation.h"

#include <gtest/gtest.h>

namespace Durin
{
	static_assert(!std::is_constructible_v<FRHITransitionInfo, FRHIBuffer*, ERHIAccess, ERHIAccess, bool>);

	TEST(FRHIResourceTransitionValidationTests, ContentDiscardDoesNotCommitAStaleBatchPrefix)
	{
#if ENABLE_RHI_VALIDATION
		using namespace RHIValidation;
		if (!IsEnabled()) return;
		auto Image = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2DArray("Layers")
			.SetFormat(EPixelFormat::RGBA8_UNORM).SetExtent(4, 4).SetArraySize(2).SetNumMips(2)
			.SetFlags(ETextureCreateFlags::SourceCopy | ETextureCreateFlags::DestinationCopy));
		constexpr auto Graphics = ERHIPipeline::Graphics;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		const FRHITextureSubresourceRange Untouched{ERHITextureAspect::Color, 1, 1, 0, 1};
		const FRHITextureSubresourceRange Last{ERHITextureAspect::Color, 1, 1, 1, 1};
		Image->GetValidationState().Apply(Last, Read, Graphics);
		const std::array Batch{
			FRHITransitionInfo{Image, Untouched, ERHIAccess::None, Write},
			FRHITransitionInfo{Image, Last, ERHIAccess::None, Write, true}};
		// Nonfatal replay lets the test inspect both entries after rejection.
		EXPECT_FALSE(FTransition::Capture(Batch, Graphics).TryReplay());
		EXPECT_EQ(Image->GetValidationState().Get(ERHITextureAspect::Color, 1, 0), ERHIAccess::None);
		EXPECT_TRUE(FResourceIdentity(Batch[1]).Validate(Read, Graphics));
#endif
	}

	TEST(FRHIResourceTransitionValidationTests, DisjointViewsShareBufferState)
	{
#if ENABLE_RHI_VALIDATION
		auto Buffer = MakeRefCount<FRHIBuffer>(FRHIBufferCreateDesc::Create("Views", 64, 4, EBufferUsageFlags::DestinationCopy));
		const RHIValidation::FResourceIdentity Last(Buffer, 48, 16);
		RHIValidation::FTracker Tracker;
		Tracker.Transition(std::array{FRHITransitionInfo{Buffer, ERHIAccess::None, ERHIAccess::TransferWrite}},
			ERHIPipeline::Graphics);
		RHIValidation::FQueueReplay Replay;
		Replay.Submit(Tracker.Finalize());
		Replay.Drain();
		EXPECT_TRUE(Last.Validate(ERHIAccess::TransferWrite, ERHIPipeline::Graphics));
		EXPECT_FALSE(Last.Validate(ERHIAccess::None, ERHIPipeline::Graphics));
		EXPECT_FALSE(Last.Validate(ERHIAccess::TransferWrite, ERHIPipeline::AsyncCompute));
		EXPECT_FALSE(RHIValidation::FResourceIdentity(Buffer, 48, 17).Validate(ERHIAccess::Discard, ERHIPipeline::Graphics));
#endif
	}

	TEST(FRHIResourceTransitionValidationTests, RejectsDuplicateBufferWithDifferentAccess)
	{
		FRHIBuffer Buffer(FRHIBufferCreateDesc::Create("Ranges", 64, 4,
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy));
		const std::array Batch{
			FRHITransitionInfo{&Buffer, ERHIAccess::Discard, ERHIAccess::VertexBufferRead},
			FRHITransitionInfo{&Buffer, ERHIAccess::Discard, ERHIAccess::TransferWrite}};
		EXPECT_FALSE(ValidateTransitions(Batch));
		const auto Result = ValidateBufferTransitions(Batch);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().Code, ERHIBufferTransitionError::DuplicateBuffer);
	}

	TEST(FRHIResourceTransitionValidationTests, WholeTextureExpandsOnlyForPartialChangesAndRejoins)
	{
		constexpr auto Color = ERHITextureAspect::Color;
		constexpr auto Read = ERHIAccess::TransferRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		const FRHITextureSubresourceRange Whole{Color, 0, 6, 0, 4};
		const FRHITextureSubresourceRange Part{Color, 3, 1, 2, 1};
		RHIValidation::FTextureState State(6, 4, Color);
		ERHIAccess Tracked{};
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);
		State.Apply(Whole, Read);
		EXPECT_TRUE(State.Validate(Part, Read, Tracked));
		State.Apply(Part, Read);
		EXPECT_FALSE(State.Validate({ERHITextureAspect::Depth, 0, 1, 0, 1}, Read, Tracked));
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);
		State.Apply(Part, Write);
		EXPECT_EQ(State.GetExpandedStateCount(), 24u);
		EXPECT_TRUE(State.Validate(Part, Write, Tracked));
		EXPECT_FALSE(State.Validate(Whole, Read, Tracked));
		EXPECT_EQ(State.Get(Color, 3, 1), Read);
		EXPECT_EQ(State.Get(Color, 4, 2), Read);
		State.Apply(Whole, Write);
		EXPECT_TRUE(State.Validate(Whole, Write, Tracked));
		EXPECT_EQ(State.GetExpandedStateCount(), 0u);
	}

	TEST(FRHIResourceTransitionValidationTests, TextureStateDoesNotBleedAcrossPlanesMipsOrLayers)
	{
		RHIValidation::FTextureState Tracker(3, 2, ERHITextureAspect::Depth | ERHITextureAspect::Stencil);
		const FRHITextureSubresourceRange Range{ERHITextureAspect::Depth, 1, 1, 1, 1};
		Tracker.Apply(Range, ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Tracker.GetExpandedStateCount(), 12u);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Depth, 1, 1), ERHIAccess::DepthStencilReadWrite);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Stencil, 1, 1), ERHIAccess::None);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Depth, 0, 1), ERHIAccess::None);
		EXPECT_EQ(Tracker.Get(ERHITextureAspect::Depth, 1, 0), ERHIAccess::None);
		ERHIAccess Tracked = ERHIAccess::Discard;
		EXPECT_TRUE(Tracker.Validate(Range, ERHIAccess::DepthStencilReadWrite, Tracked));
		EXPECT_FALSE(Tracker.Validate({ERHITextureAspect::Depth, 0, 2, 1, 1},
			ERHIAccess::None, Tracked));
	}

	TEST(FRHIResourceTransitionValidationTests,
		DualUseTextureBindingRequiresExactTrackedRange)
	{
		RHIValidation::FTextureState Tracker(2, 2, ERHITextureAspect::Color);
		const FRHITextureSubresourceRange Range{
			ERHITextureAspect::Color, 1, 1, 1, 1};
		ERHIAccess Tracked = ERHIAccess::None;

		Tracker.Apply(Range, ERHIAccess::GraphicsShaderReadWrite);
		EXPECT_TRUE(Tracker.Validate(Range, ERHIAccess::GraphicsShaderReadWrite, Tracked));
		EXPECT_FALSE(Tracker.Validate(Range, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));

		Tracker.Apply(Range, ERHIAccess::GraphicsShaderRead);
		EXPECT_TRUE(Tracker.Validate(Range, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Tracker.Validate({ERHITextureAspect::Color, 0, 2, 1, 1}, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
	}

	TEST(FRHIResourceTransitionValidationTests, MergedReadsSatisfyBindingsButTransitionsRequireExactSource)
	{
		const auto Graphics = ERHIAccess::GraphicsShaderRead;
		const auto Compute = ERHIAccess::ComputeShaderRead;
		const auto Vertex = ERHIAccess::VertexBufferRead;
		ERHIAccess Tracked = ERHIAccess::None;
		RHIValidation::FTextureState Texture(2, 1, ERHITextureAspect::Color);
		const FRHITextureSubresourceRange Both{ERHITextureAspect::Color, 0, 2, 0, 1};
		const FRHITextureSubresourceRange First{ERHITextureAspect::Color, 0, 1, 0, 1};
		Texture.Apply(Both, Graphics);
		Texture.Apply(First, Graphics | Compute);
		EXPECT_TRUE(Texture.Validate(Both, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(First, ERHIAccess::GraphicsShaderReadWrite, Tracked));
		EXPECT_TRUE(Texture.Validate(First, Compute, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(Both, Compute, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Texture.Validate(First, Graphics, Tracked));
		EXPECT_TRUE(Texture.Validate(First, Graphics | Compute, Tracked));

		const FRHITextureSubresourceRange Depth{ERHITextureAspect::Depth, 0, 1, 0, 1};
		RHIValidation::FTextureState DepthTexture(1, 1, ERHITextureAspect::Depth);
		DepthTexture.Apply(Depth, SampledDepthRead);
		EXPECT_TRUE(DepthTexture.Validate(Depth, ERHIAccess::GraphicsShaderRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_TRUE(DepthTexture.Validate(Depth, ERHIAccess::DepthStencilRead, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(DepthTexture.Validate(Depth, Graphics, Tracked));

		RHIValidation::FBufferState Buffer;
		Buffer.Apply(Vertex | Graphics);
		EXPECT_TRUE(Buffer.Validate(Vertex, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_TRUE(Buffer.Validate(Graphics, Tracked, RHIValidation::EAccessCheck::Binding));
		EXPECT_FALSE(Buffer.Validate(Vertex, Tracked));
		EXPECT_TRUE(Buffer.Validate(Vertex | Graphics, Tracked));
	}

	TEST(FRHIResourceTransitionValidationTests, AccessFailuresStayInTransitionDomainAndRetainBatchLocation)
	{
		FRHIBuffer Buffer(FRHIBufferCreateDesc::Create(
			"Access", 64, 4, EBufferUsageFlags::DestinationCopy));
		FRHITexture Texture(FRHITextureCreateDesc::Create2D(
			"Access", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::DestinationCopy));
		for (const auto Access : {ERHIAccess::None, ERHIAccess::Discard,
			ERHIAccess::Discard | ERHIAccess::TransferWrite,
			ERHIAccess::TransferRead | ERHIAccess::TransferWrite,
			static_cast<ERHIAccess>(1u << 29)})
		{
			const auto BufferResult = ValidateBufferTransition(
				FRHITransitionInfo::Whole(&Buffer, ERHIAccess::Discard, Access));
			ASSERT_FALSE(BufferResult);
			EXPECT_EQ(BufferResult.error(), ERHIBufferTransitionError::InvalidAccess);
			const auto TextureResult = ValidateTextureTransition(
				FRHITransitionInfo::Whole(&Texture, ERHIAccess::Discard, Access));
			ASSERT_FALSE(TextureResult);
			EXPECT_EQ(TextureResult.error(), ERHITextureTransitionError::InvalidAccess);
		}

		EXPECT_TRUE(ValidateTextureTransition(FRHITransitionInfo::Whole(&Texture, ERHIAccess::Tracked, ERHIAccess::TransferWrite)));
		EXPECT_TRUE(ValidateBufferTransition(FRHITransitionInfo::Whole(&Buffer, ERHIAccess::Tracked, ERHIAccess::TransferWrite)));

		const std::array Transitions{
			FRHITransitionInfo{&Buffer, ERHIAccess::None, ERHIAccess::TransferWrite},
			FRHITransitionInfo{&Buffer, ERHIAccess::TransferWrite,
				ERHIAccess::TransferRead | ERHIAccess::TransferWrite}};
		const auto Batch = ValidateBufferTransitions(Transitions);
		ASSERT_FALSE(Batch);
		EXPECT_EQ(Batch.error().Code, ERHIBufferTransitionError::InvalidAccess);
		EXPECT_EQ(Batch.error().Index, 1u);
		EXPECT_FALSE(Batch.error().OtherIndex);
	}

	TEST(FRHIResourceTransitionValidationTests, MapsEveryTextureAccessToOnePortableLayout)
	{
		ERHITextureLayout Layout = ERHITextureLayout::Undefined;
		EXPECT_TRUE(GetTextureLayoutForAccess(ERHIAccess::GraphicsShaderRead, Layout));
		EXPECT_EQ(Layout, ERHITextureLayout::ShaderReadOnly);
		EXPECT_TRUE(GetTextureLayoutForAccess(
			ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead, Layout));
		EXPECT_EQ(Layout, ERHITextureLayout::ShaderReadOnly);
		EXPECT_TRUE(GetTextureLayoutForAccess(ERHIAccess::TransferRead, Layout));
		EXPECT_EQ(Layout, ERHITextureLayout::TransferSource);
		EXPECT_TRUE(GetTextureLayoutForAccess(ERHIAccess::TransferWrite, Layout));
		EXPECT_EQ(Layout, ERHITextureLayout::TransferDestination);
		EXPECT_TRUE(GetTextureLayoutForAccess(ERHIAccess::ComputeShaderReadWrite, Layout));
		EXPECT_EQ(Layout, ERHITextureLayout::General);
		EXPECT_FALSE(GetTextureLayoutForAccess(ERHIAccess::VertexBufferRead, Layout));
		EXPECT_FALSE(GetTextureLayoutForAccess(
			ERHIAccess::GraphicsShaderRead | ERHIAccess::TransferRead, Layout));
	}

	TEST(FRHIResourceTransitionValidationTests, ValidatesBufferStatesAndWholeHelper)
	{
		FRHIBuffer Buffer(FRHIBufferCreateDesc::Create(
			"CombinedReadBuffer", 256, 16,
			EBufferUsageFlags::Static | EBufferUsageFlags::VertexBuffer
				| EBufferUsageFlags::UniformBuffer | EBufferUsageFlags::SourceCopy));
		const ERHIAccess CombinedRead = ERHIAccess::VertexBufferRead
			| ERHIAccess::GraphicsUniformRead | ERHIAccess::TransferRead;
		const FRHITransitionInfo Whole = FRHITransitionInfo::Whole(
			&Buffer, ERHIAccess::Discard, CombinedRead);
		EXPECT_TRUE(Whole.IsWholeResource());
		static_assert(!std::is_constructible_v<FRHITransitionInfo, FRHIBuffer*, uint64, uint64, ERHIAccess, ERHIAccess>);
		const auto BufferTransitionResult = ValidateBufferTransition(Whole);
		EXPECT_TRUE(BufferTransitionResult) << ToString(BufferTransitionResult.error());

		FRHITransitionInfo Invalid = Whole;
		Invalid.RequiredAfter = ERHIAccess::Discard;
		const auto BufferTransitionResult4 = ValidateBufferTransition(Invalid);
		ASSERT_FALSE(BufferTransitionResult4);
		Invalid = Whole;
		Invalid.RequiredAfter = ERHIAccess::VertexBufferRead | ERHIAccess::TransferWrite;
		const auto BufferTransitionResult5 = ValidateBufferTransition(Invalid);
		ASSERT_FALSE(BufferTransitionResult5);
		Invalid = Whole;
		Invalid.RequiredAfter = ERHIAccess::ComputeShaderRead;
		const auto BufferTransitionResult6 = ValidateBufferTransition(Invalid);
		ASSERT_FALSE(BufferTransitionResult6);
	}

	TEST(FRHIResourceTransitionValidationTests, ResolvesPublishedStateWithoutChangingExplicitPairs)
	{
		constexpr auto Read = ERHIAccess::ComputeShaderRead;
		constexpr auto Write = ERHIAccess::TransferWrite;
		struct FPublishedTexture : FRHITexture
		{
			using FRHITexture::FRHITexture;
			using FRHITexture::SetTrackedAccess;
		};
		FPublishedTexture Published(FRHITextureCreateDesc::Create2D("Published", 8, 8, EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::DestinationCopy));
		Published.SetTrackedAccess({Read, ERHIPipeline::AsyncCompute});
		auto Info = FRHITransitionInfo::Whole(&Published, ERHIAccess::Tracked, Write);
		ASSERT_TRUE(ValidateTextureTransition(Info));
		const auto Import = RHIPrivate::ResolveTransition(Info);
		EXPECT_EQ(Import.ExpectedBefore, Read);
		EXPECT_EQ(Info.ExpectedBefore, ERHIAccess::Tracked);
		EXPECT_EQ(Import.RequiredAfter, Write);
		Info.ExpectedBefore = Write;
		Info.RequiredAfter = ERHIAccess::Tracked;
		const auto Restore = RHIPrivate::ResolveTransition(Info);
		EXPECT_EQ(Restore.ExpectedBefore, Write);
		EXPECT_EQ(Restore.RequiredAfter, Read);
		EXPECT_EQ(Info.RequiredAfter, ERHIAccess::Tracked);
		Info.RequiredAfter = ERHIAccess::GraphicsShaderRead;
		EXPECT_EQ(RHIPrivate::ResolveTransition(Info), Info);
		const FRHITrackedAccessInfo Final{&Published, Read, ERHIPipeline::All};
		EXPECT_TRUE(ValidateTrackedAccess(std::array{Final}));
		EXPECT_FALSE(ValidateTrackedAccess(std::array{Final, Final}));
		EXPECT_FALSE(ValidateTrackedAccess(std::array{FRHITrackedAccessInfo{&Published, Read, ERHIPipeline::None}}));
	}

	TEST(FRHIResourceTransitionValidationTests, PreservesExactSourcesAndBoundsUnresolvedTextureInputs)
	{
		FRHITexture Texture(FRHITextureCreateDesc::Create2DArray("Sources")
			.SetFormat(EPixelFormat::RGBA8_UNORM).SetExtent(16, 16).SetArraySize(2).SetNumMips(2)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::RenderTargetable));
		constexpr auto Read = ERHIAccess::GraphicsShaderRead | ERHIAccess::ComputeShaderRead;
		FRHITransitionInfo Entry{&Texture, {ERHITextureAspect::Color, 1, 1, 0, 1},
			Read, ERHIAccess::ColorAttachmentReadWrite, true};
		EXPECT_TRUE(ValidateTextureTransition(Entry));
		EXPECT_EQ(Entry.ExpectedBefore, Read);
		Entry.ExpectedBefore = ERHIAccess::Tracked;
		EXPECT_FALSE(ValidateTextureTransition(Entry));
		Entry.bDiscardTextureContents = false;
		for (auto Source : {ERHIAccess::None, ERHIAccess::Discard, ERHIAccess::Tracked})
		{
			Entry.ExpectedBefore = Source;
			EXPECT_TRUE(ValidateTextureTransition(Entry));
		}
		Entry.Range.NumArrayLayers = 2;
		EXPECT_TRUE(ValidateTextureTransition(Entry));
		Entry.Range.NumArrayLayers = 1;
		Entry.Range.FirstArrayLayer = UINT32_MAX;
		EXPECT_FALSE(ValidateTextureTransition(Entry));
		Entry.Range.FirstArrayLayer = 0;
		Entry.Range.NumMips = UINT32_MAX;
		EXPECT_FALSE(ValidateTextureTransition(Entry));
	}

	TEST(FRHIResourceTransitionValidationTests, RejectsDuplicateBufferEvenWithIdenticalAccess)
	{
		FRHIBuffer A(FRHIBufferCreateDesc::CreateVertex("A", 64));
		FRHIBuffer B(FRHIBufferCreateDesc::CreateVertex("B", 64));
		std::array Transitions{
			FRHITransitionInfo{&A, ERHIAccess::Discard, ERHIAccess::VertexBufferRead},
			FRHITransitionInfo{&B, ERHIAccess::Discard, ERHIAccess::VertexBufferRead}};
		EXPECT_TRUE(ValidateBufferTransitions(Transitions));
		Transitions[1] = Transitions[0];
		const auto Result = ValidateBufferTransitions(Transitions);
		ASSERT_FALSE(Result);
		EXPECT_EQ(Result.error().Code, ERHIBufferTransitionError::DuplicateBuffer);
		EXPECT_EQ(Result.error().Index, 1u);
		EXPECT_EQ(Result.error().OtherIndex, 0u);
	}

	TEST(FRHIResourceTransitionValidationTests, ValidatesTextureAspectsEdgesAndWholeHelper)
	{
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2DArray("ColorArray")
			.SetExtent(64, 64)
			.SetArraySize(4)
			.SetNumMips(4)
			.SetFormat(EPixelFormat::RGBA8_UNORM)
			.SetFlags(ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback);
		FRHITexture Texture(Desc);
		const FRHITransitionInfo Whole = FRHITransitionInfo::Whole(
			&Texture, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead);
		EXPECT_EQ(Whole.Range, (FRHITextureSubresourceRange{
			ERHITextureAspect::Color, 0, 4, 0, 4}));
		const auto TextureTransitionResult = ValidateTextureTransition(Whole);
		EXPECT_TRUE(TextureTransitionResult) << ToString(TextureTransitionResult.error());

		FRHITransitionInfo Edge = Whole;
		Edge.Range = {ERHITextureAspect::Color, 3, 1, 3, 1};
		const auto TextureTransitionResult2 = ValidateTextureTransition(Edge);
		EXPECT_TRUE(TextureTransitionResult2) << ToString(TextureTransitionResult2.error());
		Edge.Range.NumMips = 2;
		const auto TextureTransitionResult3 = ValidateTextureTransition(Edge);
		ASSERT_FALSE(TextureTransitionResult3);
		Edge = Whole;
		Edge.Range.Aspects = ERHITextureAspect::Depth;
		const auto TextureTransitionResult4 = ValidateTextureTransition(Edge);
		ASSERT_FALSE(TextureTransitionResult4);
		Edge = Whole;
		Edge.RequiredAfter = ERHIAccess::GraphicsUniformRead;
		const auto TextureTransitionResult5 = ValidateTextureTransition(Edge);
		ASSERT_FALSE(TextureTransitionResult5);
	}

	TEST(FRHIResourceTransitionValidationTests, SeparatesDepthAndStencilSubresources)
	{
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
			"DepthStencil", 32, 32, EPixelFormat::D24S8)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable);
		FRHITexture Texture(Desc);
		EXPECT_EQ(GetTextureAspects(Texture.GetFormat()),
			ERHITextureAspect::Depth | ERHITextureAspect::Stencil);
		std::array Transitions{
			FRHITransitionInfo{&Texture, {ERHITextureAspect::Depth, 0, 1, 0, 1},
				ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite},
			FRHITransitionInfo{&Texture, {ERHITextureAspect::Stencil, 0, 1, 0, 1},
				ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite}};
		const auto TextureTransitionsResult = ValidateTextureTransitions(Transitions);
		EXPECT_TRUE(TextureTransitionsResult) << ToString(TextureTransitionsResult.error());
		Transitions[1].Range.Aspects = ERHITextureAspect::Depth | ERHITextureAspect::Stencil;
		const auto TextureTransitionsResult2 = ValidateTextureTransitions(Transitions);
		ASSERT_FALSE(TextureTransitionsResult2);
	}

	TEST(FRHIResourceTransitionValidationTests, RejectsNullResourcesAndEmptyRanges)
	{
		const auto BufferTransitionResult = ValidateBufferTransition(
			FRHITransitionInfo::Whole(static_cast<FRHIBuffer*>(nullptr), ERHIAccess::Discard, ERHIAccess::TransferWrite));
		ASSERT_FALSE(BufferTransitionResult);
		const auto TextureTransitionResult = ValidateTextureTransition(
			FRHITransitionInfo::Whole(static_cast<FRHITexture*>(nullptr), ERHIAccess::Discard, ERHIAccess::TransferWrite));
		ASSERT_FALSE(TextureTransitionResult);
	}

	TEST(FRHIResourceTransitionValidationTests,
		DirectionalShadowDepthSupportsRepeatedAttachmentAndComparisonReadCycles)
	{
		FRHITexture Shadow(FRHITextureCreateDesc::Create2DArray(
			"DirectionalShadowArray")
			.SetExtent(2048, 2048)
			.SetArraySize(3)
			.SetFormat(EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable
				| ETextureCreateFlags::ShaderResource));
		const FRHITransitionInfo FirstWrite{
			&Shadow, {ERHITextureAspect::Depth, 0, 1, 0, 1},
			ERHIAccess::Discard, ERHIAccess::DepthStencilReadWrite};
		const FRHITransitionInfo FirstRead = FRHITransitionInfo::Whole(
			&Shadow, ERHIAccess::DepthStencilReadWrite,
			ERHIAccess::GraphicsShaderRead);
		const FRHITransitionInfo Rewrite{
			&Shadow, {ERHITextureAspect::Depth, 0, 1, 2, 1},
			ERHIAccess::GraphicsShaderRead,
			ERHIAccess::DepthStencilReadWrite};
		const auto TextureTransitionResult = ValidateTextureTransition(FirstWrite);
		EXPECT_TRUE(TextureTransitionResult) << ToString(TextureTransitionResult.error());
		const auto TextureTransitionResult2 = ValidateTextureTransition(FirstRead);
		EXPECT_TRUE(TextureTransitionResult2) << ToString(TextureTransitionResult2.error());
		const auto TextureTransitionResult3 = ValidateTextureTransition(Rewrite);
		EXPECT_TRUE(TextureTransitionResult3) << ToString(TextureTransitionResult3.error());

		FRHITexture Invalid(FRHITextureCreateDesc::Create2D(
			"InvalidShadow", 16, 16, EPixelFormat::D32)
			.SetFlags(ETextureCreateFlags::DepthStencilTargetable));
		const auto TextureTransitionResult4 = ValidateTextureTransition(
			FRHITransitionInfo::Whole(
				&Invalid, ERHIAccess::DepthStencilReadWrite,
				ERHIAccess::GraphicsShaderRead));
		ASSERT_FALSE(TextureTransitionResult4);
	}
} // namespace Durin
