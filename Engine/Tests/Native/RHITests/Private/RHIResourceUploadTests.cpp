#include "RHICommandListTestSupport.h"

#include "Backend/RHIDynamicBufferPagePool.h"
#include "Backend/RHITextureUpload.h"
#include "Backend/RHIValidation.h"
#include "RHI.h"
#include "RHIBufferUploadData.h"
#include "Threading/ThreadEvent.h"

namespace Durin::RHICommandListTest
{
	namespace
	{
		class FTestMappedWrite final : public FRHIBufferMappedWrite
		{
		public:
			FTestMappedWrite(std::shared_ptr<FRHIDynamicBufferWriteRange> InRange, uint32 InOffset)
				: Range(std::move(InRange)), Offset(InOffset) {}
			auto GetData() const -> void* override
			{ return static_cast<std::byte*>(Range->GetData()) + Offset; }
			auto Commit(IRHICommandContext& Context, FRHIBuffer* Buffer, uint32 WriteOffset, uint32 Size) -> void override
			{
				// Like a native mapped commit, observe the existing range directly.
				auto& Recorder = dynamic_cast<FRecordingCommandContext&>(Context.GetLowestLevelContext());
				const auto* Source = static_cast<const std::byte*>(GetData());
				Recorder.ObservedBuffer = Buffer;
				Recorder.ObservedBufferOffset = WriteOffset;
				Recorder.ObservedBufferDataAddress = reinterpret_cast<uintptr_t>(Source);
				Recorder.ObservedBufferData.assign(Source, Source + Size);
			}
		private:
			std::shared_ptr<FRHIDynamicBufferWriteRange> Range;
			uint32 Offset;
		};

		class FTestMappedBuffer final : public FRHIBuffer
		{
		public:
			FTestMappedBuffer()
				: FRHIBuffer(FRHIBufferCreateDesc::Create("MappedTest", 8, 0,
					EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::Dynamic | EBufferUsageFlags::CPUWriteDiscard))
			{
				require(Pool.AddPage(Memory, Memory->data(), 8));
			}
			auto TryAcquireMappedWrite(uint32 Offset, uint32) -> std::shared_ptr<FRHIBufferMappedWrite> override
			{
				++AcquireCount;
				if (auto Range = Pool.TryAcquire(8, 1))
					return std::make_shared<FTestMappedWrite>(std::move(Range), Offset);
				return {};
			}
			auto PrepareDiscardWrite(IRHICommandContext&) -> void override { ++FallbackDiscardCount; }
			std::shared_ptr<std::array<std::byte, 8>> Memory = std::make_shared<std::array<std::byte, 8>>();
			FRHIDynamicBufferPagePool Pool{1, 8};
			uint32 AcquireCount = 0;
			uint32 FallbackDiscardCount = 0;
		};
	}

	class FUploadReplayTests : public ::testing::Test
	{
	protected:
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor{Context};
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
	};

	TEST_F(FScheduledCommandListTests,
		OwnedBufferAndTexturePayloadsContributeToQueuePeak)
	{
		FRecordingCommandContext Context;
		FRHIThread RHIThread;
		ASSERT_TRUE(RHIThread.Start());
		FRHICommandListExecutor Executor(Context, RHIThread);

		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(2048);
		Durin::FByteBuffer BufferSource(2048, std::byte{7});
		FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
			"PayloadAccountingTexture", 32, 32, EPixelFormat::RGBA8_UNORM).SetFlags(ETextureCreateFlags::DestinationCopy);
		TRefCountPtr<FRHITexture> Texture = MakeRefCount<FRHITexture>(Desc);
		Durin::FByteBuffer TextureSource(32 * 32 * 4, std::byte{9});
		FUpdateTextureRegion2D Region(0, 0, 0, 0, 32, 32);

		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.WriteBuffer(
			Buffer.GetReference(), BufferSource.data(),
			static_cast<uint32>(BufferSource.size()), 0);
		Immediate.UpdateTexture2D(
			Texture.GetReference(), 0, 0, Region, 32 * 4,
			TextureSource);

		const auto Accepted = Executor.Submit(ERHISubmitFlags::None);
		ASSERT_TRUE(Accepted.IsValid());
		Executor.CreateFence().Wait();
		EXPECT_TRUE(Accepted.IsCompleted());
		const auto Stats = Executor.GetStats();
		EXPECT_EQ(Stats.RecordedCommandCount, 2u);
		EXPECT_GE(Stats.PeakQueuePayloadBytes, BufferSource.size() + TextureSource.size());
		EXPECT_EQ(Stats.PendingBatchCount, 0u);
		EXPECT_EQ(Context.ObservedBufferData, BufferSource);
		EXPECT_EQ(Context.ObservedTextureData, TextureSource);
		RHIThread.Stop();
	}

	TEST_F(FUploadReplayTests, BufferUploadsOwnSourceBytesUntilReplay)
	{
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(16);
		std::array<std::byte, 4> Source{
			std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4}};

		FRHICommandList Commands;
		Commands.WriteBuffer(Buffer.GetReference(), Source.data(), Source.size(), 5);
		Commands.EnqueueLambda([&] {
			EXPECT_EQ(Context.ObservedBufferOffset, 5u);
			EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({1, 2, 3, 4}));
		});
		Source[0] = std::byte{8};
		Commands.WriteBuffer(Buffer.GetReference(), 0, Source);
		Commands.FinishRecording();
		std::fill(Source.begin(), Source.end(), std::byte{9});
		Immediate.QueueCommandList(std::move(Commands));
		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedBuffer, Buffer.GetReference());
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{"WriteBuffer", "WriteBuffer"}));
		EXPECT_EQ(Context.ObservedBufferOffset, 0u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({8, 2, 3, 4}));
	}

	TEST_F(FUploadReplayTests, BufferWritesLeaveConsumerTransitionsToCaller)
	{
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{16, 4,
			EBufferUsageFlags::VertexBuffer | EBufferUsageFlags::DestinationCopy});
		Immediate.WriteBuffer(Buffer, 4, MakeByteVector({1, 2, 3, 4}));
		EXPECT_EQ(Immediate.WaitAndGetNumRecordedCommands(), 1u);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_TRUE(Context.ObservedBufferTransitions.empty());

		Immediate.SwitchPipeline(ERHIPipeline::Graphics);
		Immediate.TransitionInternal({Buffer, ERHIAccess::TransferWrite, ERHIAccess::VertexBufferRead});
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Context.ObservedBufferTransitions.size(), 1u);
		EXPECT_EQ(Context.ObservedBufferTransitions[0].ExpectedBefore, ERHIAccess::TransferWrite);
		EXPECT_EQ(Context.ObservedBufferTransitions[0].RequiredAfter, ERHIAccess::VertexBufferRead);
	}

	TEST_F(FUploadReplayTests, StructuredBuffersUseNativeOperationsAndUniformSidecars)
	{
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{16, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::ShaderResource
			| EBufferUsageFlags::DestinationCopy | EBufferUsageFlags::SourceCopy});
		EXPECT_EQ(Buffer->GetResourceType(), ERHIResourceType::Buffer);
		EXPECT_FALSE(IsUniformBufferResource(Buffer));
		const FRHIBufferViewDesc Desc{0, 16, ERHIBufferViewType::StructuredStorage};
		ASSERT_TRUE(ValidateBufferViewDesc(Buffer, Desc));
		auto View = MakeRefCount<FRHIShaderResourceView>(Buffer, FRHIViewDesc::CreateBufferSRV());
		auto Uniform = Immediate.CreateUniformBuffer({16},
			ERHIBufferLifetimeUsage::SingleDraw, FByteBuffer(16));
		std::array<FRHIResource*, 1> Sidecars{View.GetReference()};
		Immediate.UpdateUniformBuffer(Uniform, FByteBuffer(16), Sidecars);
		Immediate.WriteBuffer(Buffer, 4, MakeByteVector({1, 2, 3, 4}));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBuffer, Buffer.GetReference());
		EXPECT_EQ(Context.ObservedBufferOffset, 4u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({1, 2, 3, 4}));
		ASSERT_EQ(Uniform->GetPendingReferences().size(), 1u);
		EXPECT_EQ(Uniform->GetPendingReferences()[0].GetReference(), View.GetReference());
		static_assert(!std::is_base_of_v<FRHIBuffer, FRHIUniformBuffer>);
	}

	TEST_F(FScheduledCommandListTests, BufferPatchesAndUniformUpdatesFollowQueueOrder)
	{
		ForEachReplayMode([](FRHICommandListExecutor& Executor, FRecordingCommandContext&, bool) {
			auto& Immediate = Executor.GetImmediateCommandList();
			auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{8, 4,
				EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy});
			TRefCountPtr<FRHIUniformBuffer> Uniform;
			{
				FRHICommandList Creator;
				Uniform = Creator.CreateUniformBuffer({16}, ERHIBufferLifetimeUsage::MultiFrame,
					FByteBuffer(16, std::byte{1}));
			}
			std::vector<FByteBuffer> Bytes;
			std::vector<std::byte> Values;
			auto Observe = [&] {
				Bytes.emplace_back(Buffer->Contents.begin(), Buffer->Contents.end());
				Values.push_back(Uniform->GetPendingData()->GetData()[0]);
			};
			auto Source = MakeByteVector({1, 2, 3, 4, 5, 6, 7, 8});
			Immediate.WriteBuffer(Buffer, 0, Source);
			std::fill(Source.begin(), Source.end(), std::byte{0});
			Immediate.EnqueueLambda(Observe, 0);

			FRHICommandList First, Second;
			auto Patch = MakeByteVector({9});
			FByteBuffer Data(16, std::byte{2});
			First.WriteBuffer(Buffer, 0, Patch);
			First.UpdateUniformBuffer(Uniform, Data);
			First.EnqueueLambda(Observe, 0);
			First.FinishRecording();
			Patch[0] = std::byte{8};
			Data[0] = std::byte{3};
			Second.WriteBuffer(Buffer, 1, Patch);
			Second.UpdateUniformBuffer(Uniform, Data);
			Second.EnqueueLambda(Observe, 0);
			Second.FinishRecording();
			Patch[0] = Data[0] = std::byte{0};

			Immediate.QueueCommandList(std::move(Second));
			Immediate.QueueCommandList(std::move(First));
			Executor.SubmitFence(ERHISubmitFlags::None).Wait();
			EXPECT_EQ(Bytes, (std::vector<FByteBuffer>{
				MakeByteVector({1, 2, 3, 4, 5, 6, 7, 8}),
				MakeByteVector({1, 8, 3, 4, 5, 6, 7, 8}),
				MakeByteVector({9, 8, 3, 4, 5, 6, 7, 8})}));
			EXPECT_EQ(Values, (std::vector<std::byte>{std::byte{1}, std::byte{3}, std::byte{2}}));
		});
	}

	TEST_F(FUploadReplayTests, UniformUpdatesCopyBytesAndRetainTheirOwnResourceReferences)
	{
		TRefCountPtr<FRHIBuffer> ReferenceA = new FTestBuffer(16);
		TRefCountPtr<FRHIBuffer> ReferenceB = new FTestBuffer(16);
		std::array<FRHIResource*, 1> References{ReferenceA.GetReference()};
		FByteBuffer Data(16, std::byte{1});
		auto Buffer = Immediate.CreateUniformBuffer({16},
			ERHIBufferLifetimeUsage::MultiFrame, Data, References);
		ASSERT_TRUE(Buffer);
		struct FObservedUniform
		{
			std::shared_ptr<const FRHIBufferUploadData> Data;
			std::vector<TRefCountPtr<FRHIResource>> References;
		};
		std::vector<FObservedUniform> Versions;
		auto Observe = [Buffer, &Versions]() {
			Versions.push_back({Buffer->GetPendingData(),
				{Buffer->GetPendingReferences().begin(), Buffer->GetPendingReferences().end()}});
		};
		Immediate.EnqueueLambda(Observe, 0);
		References[0] = ReferenceB;
		std::fill(Data.begin(), Data.end(), std::byte{2});
		Immediate.UpdateUniformBuffer(Buffer, Data, References);
		References[0] = nullptr;
		std::fill(Data.begin(), Data.end(), std::byte{0});
		Immediate.EnqueueLambda(Observe, 0);
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_EQ(Versions.size(), 2u);
		EXPECT_EQ(Versions[0].Data->GetData()[0], std::byte{1});
		EXPECT_EQ(Versions[1].Data->GetData()[0], std::byte{2});
		ASSERT_EQ(Versions[0].References.size(), 1u);
		ASSERT_EQ(Versions[1].References.size(), 1u);
		EXPECT_EQ(Versions[0].References[0].GetReference(), ReferenceA.GetReference());
		EXPECT_EQ(Versions[1].References[0].GetReference(), ReferenceB.GetReference());
		EXPECT_EQ(ReferenceA->GetRefCount(), 2u);
		Versions[0] = {};
		EXPECT_EQ(ReferenceA->GetRefCount(), 1u);
	}

	TEST_F(FUploadReplayTests, DeferredCanceledUpdatesReleaseBytesWithoutChangingContents)
	{
		const FByteBuffer Initial(16, std::byte{1});
		auto Buffer = Immediate.CreateUniformBuffer({16},
			ERHIBufferLifetimeUsage::MultiFrame, Initial);
		ASSERT_TRUE(Buffer);
		const uint64 Before = GetBufferUploadStats().LiveBytes;
		{
			FRHICommandList Canceled;
			Canceled.UpdateUniformBuffer(Buffer, FByteBuffer(16, std::byte{2}));
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 16);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
		Immediate.EnqueueLambda([Buffer]() {
			EXPECT_EQ(Buffer->GetPendingData()->GetData()[0], std::byte{1});
		}, 0);
		Executor.Submit(ERHISubmitFlags::None);
	}

	TEST_F(FUploadReplayTests, BufferUploadsOwnOnlyPatchBytesAndCancellationDoesNotWrite)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		constexpr uint32 Size = 64;
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{Size, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy});
		FRHICommandList Second;
		{
			FRHICommandList Canceled;
			Canceled.WriteBuffer(Buffer, 0, FByteBuffer(Size, std::byte{7}));
			Second.WriteBuffer(Buffer, 0, MakeByteVector({1}));
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Size + 1);
			EXPECT_EQ(Second.WaitAndGetNumRecordedCommands(), 1u);
			EXPECT_EQ(Buffer->Contents, FByteBuffer(Size));
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 1);
		Second.FinishRecording();
		Immediate.QueueCommandList(std::move(Second));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
		EXPECT_EQ(Buffer->Contents[0], std::byte{1});
		EXPECT_EQ(Buffer->Contents[1], std::byte{0});
	}

	TEST_F(FUploadReplayTests, SegmentedUploadRetainsTypedStorageAndReplaysOneOrderedWrite)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		auto Buffer = MakeRefCount<FTestBuffer>(FRHIBufferDesc{32, 4,
			EBufferUsageFlags::StructuredBuffer | EBufferUsageFlags::DestinationCopy});
		const std::array<uint32, 3> Expected{11, 22, 33};
		FRHICommandList List;
		{
			std::vector<std::vector<uint32>> Parts{{11, 22}, {}, {33}};
			Parts[0].reserve(128);
			const auto Capacity = (Parts[0].capacity() + Parts[2].capacity()) * sizeof(uint32);
			auto Upload = FRHIBufferUploadData::TakeSegments(std::move(Parts));
			EXPECT_EQ(Upload->GetSize(), sizeof(Expected));
			EXPECT_TRUE(Upload->GetContiguousData().empty());
			List.WriteBuffer(Buffer, 4, Upload);
			FRHICommandList Canceled;
			Canceled.WriteBuffer(Buffer, 16, Upload);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
		}
		EXPECT_EQ(List.WaitAndGetNumRecordedCommands(), 1u);
		List.FinishRecording();
		Immediate.QueueCommandList(std::move(List));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
		EXPECT_EQ(std::memcmp(Buffer->Contents.data() + 4, Expected.data(), sizeof(Expected)), 0);
		EXPECT_EQ(Buffer->Contents[16], std::byte{});
	}

	TEST(FRHICommandListTests, SharedUploadDataChargesCapacityUntilLastCommandIsCanceled)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		const auto Buffer = MakeRefCount<FTestBuffer>(16);
		{
			FByteBuffer Source;
			Source.reserve(4096);
			Source.resize(4, std::byte{7});
			const auto Capacity = Source.capacity();
			const auto* Address = Source.data();
			auto Owned = FRHIBufferUploadData::Take(std::move(Source));
			ASSERT_TRUE(Owned);
			EXPECT_EQ(Owned->GetData().data(), Address);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
			FRHICommandList First;
			First.WriteBuffer(Buffer, 0, Owned);
			{
				FRHICommandList Second;
				Second.WriteBuffer(Buffer, 4, Owned);
				Owned.reset();
				EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
			}
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Capacity);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST(FRHICommandListTests, IntermediateUploadRetainsDestinationButReleasesSource)
	{
		struct FContext final : FRecordingCommandContext
		{
			std::shared_ptr<void> Current, Submitted;
			void RHISetReplayStorageOwner(std::shared_ptr<void> Owner) override { Current = std::move(Owner); }
			void RHIWriteBuffer(FRHIBuffer*, uint32, const FRHIBufferUploadData&) override { Submitted = Current; }
		};
		FContext Context;
		FRHICommandListExecutor Executor(Context);
		auto Buffer = MakeRefCount<FTestBuffer>(16);
		auto Upload = FRHIBufferUploadData::Take(MakeByteVector({1, 2, 3, 4}));
		std::weak_ptr<const FRHIBufferUploadData> Source = Upload;
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.WriteBuffer(Buffer, 0, std::move(Upload));
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_FALSE(Context.Current);
		EXPECT_TRUE(Source.expired());
		EXPECT_EQ(Buffer->GetRefCount(), 2u);
		Context.Submitted.reset();
		EXPECT_EQ(Buffer->GetRefCount(), 1u);
	}

	TEST(FRHICommandListTests, NativeBuffersDoNotRetainCpuUploadContents)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		constexpr uint32 Size = 64;
		const FByteBuffer Bytes(Size);
		const auto Native = MakeRefCount<FTestBuffer>(Size);
		{
			FRHICommandList First, Second;
			First.WriteBuffer(Native, 0, Bytes);
			Second.WriteBuffer(Native, 0, Bytes);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 2ull * Size);
			EXPECT_EQ(First.WaitAndGetNumRecordedCommands(), 1u);
			EXPECT_EQ(Second.WaitAndGetNumRecordedCommands(), 1u);
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST(FRHICommandListTests, ConcurrentUploadSourcesAccountForAllOwners)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		const FByteBuffer Source(64, std::byte{3});
		std::vector<std::future<std::shared_ptr<const FRHIBufferUploadData>>> Futures;
		for (int Index = 0; Index < 16; ++Index)
			Futures.push_back(std::async(std::launch::async, [&] { return FRHIBufferUploadData::Copy(Source); }));
		std::vector<std::shared_ptr<const FRHIBufferUploadData>> Owners;
		for (auto& Future : Futures) Owners.push_back(Future.get());
		EXPECT_EQ(Owners.size(), 16u);
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + Source.size() * Owners.size());
		Owners.clear();
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	namespace
	{
		auto MakeUploadTexture2D(EPixelFormat Format = EPixelFormat::RGBA8_UNORM) -> FRHITextureCreateDesc
		{
			return FRHITextureCreateDesc::Create2D("UploadTexture", 2, 2, Format).SetFlags(ETextureCreateFlags::DestinationCopy);
		}

		auto MakeUploadVolume() -> FRHITextureCreateDesc
		{
			return FRHITextureCreateDesc::Create3D("VolumeUpload")
				.SetExtent(2, 2).SetDepth(2).SetFormat(EPixelFormat::R8_UNORM).SetFlags(ETextureCreateFlags::DestinationCopy);
		}
	}

	TEST(FRHICommandListTests, WritesAndTextureUpdatesAccountForRetainedBytes)
	{
		const auto Before = GetBufferUploadStats().LiveBytes;
		const FByteBuffer Bytes(16);
		const auto Buffer = MakeRefCount<FTestBuffer>(16);
		const auto Texture = MakeRefCount<FRHITexture>(MakeUploadTexture2D());
		{
			FRHICommandList Commands;
			Commands.WriteBuffer(Buffer, 0, Bytes);
			Commands.UpdateTexture2D(Texture, 0, 0, {0, 0, 0, 0, 2, 2}, 8, Bytes);
			EXPECT_EQ(Commands.WaitAndGetNumRecordedCommands(), 2u);
			EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before + 2 * Bytes.size());
		}
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before);
	}

	TEST_F(FUploadReplayTests, TextureUploadsOwnPackedSourceBytesUntilReplay)
	{
		auto Texture = MakeRefCount<FRHITexture>(MakeUploadTexture2D());
		const auto SourceInitial = MakeByteVector({
			1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});
		auto Source = SourceInitial;
		FUpdateTextureRegion2D Region(0, 0, 0, 0, 2, 2);

		Immediate.UpdateTexture2D(
			Texture.GetReference(), 0, 0, Region, 8, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedTextureData, SourceInitial);
	}

	TEST_F(FUploadReplayTests, VolumeUploadsOwnPackedSourceBytesUntilReplay)
	{
		auto Texture = MakeRefCount<FRHITexture>(MakeUploadVolume());
		auto Source = MakeByteVector({
			90, 91, 1, 2, 92, 93, 3, 4, 94, 95, 96, 97,
			80, 81, 5, 6, 82, 83, 7, 8, 84, 85, 86, 87});
		const FUpdateTextureRegion3D Region(0, 0, 0, 2, 0, 0, 2, 2, 2);
		Immediate.UpdateTexture3D(
			Texture, 0, Region, 4, 12, Source);
		std::fill(Source.begin(), Source.end(), std::byte{0});
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedTextureData, MakeByteVector({1, 2, 3, 4, 5, 6, 7, 8}));
	}

	TEST(FRHICommandListTests, PackedTexturePayloadRetainsItsAllocationUntilReplay)
	{
		for (const bool bVolume : {false, true})
		{
			SCOPED_TRACE(bVolume);
			FRecordingCommandContext Context;
			FRHICommandListExecutor Executor(Context);
			const auto Desc = bVolume ? MakeUploadVolume() : MakeUploadTexture2D(EPixelFormat::R8_UNORM);
			auto Texture = MakeRefCount<FRHITexture>(Desc);
			FByteBuffer Source(bVolume ? 8 : 4, std::byte{7});
			auto Packed = bVolume
				? FRHITextureUploadData::Pack3D(Desc, 0, {0, 0, 0, 0, 0, 0, 2, 2, 2}, 2, 4, Source)
				: FRHITextureUploadData::Pack2D(Desc, 0, 0, {0, 0, 0, 0, 2, 2}, 2, Source);
			ASSERT_TRUE(Packed.has_value());
			auto Data = std::move(*Packed);
			EXPECT_EQ(Data->GetLayout().SourceOffset, 0u);
			EXPECT_EQ(Data->GetLayout().RequiredSourceBytes, Data->GetData().size());
			const auto Address = reinterpret_cast<uintptr_t>(Data->GetData().data());
			Executor.GetImmediateCommandList().UpdateTexture(*Texture, std::move(Data));
			std::fill(Source.begin(), Source.end(), std::byte{0});
			Executor.Submit(ERHISubmitFlags::None);
			EXPECT_EQ(Context.ObservedTextureDataAddress, Address);
			EXPECT_EQ(Context.ObservedTextureData, FByteBuffer(Source.size(), std::byte{7}));
		}
	}

	TEST(FRHICommandListTests, PackingRejectsTruncatedRowsAndDepthSlicesBeforeRecording)
	{
		const auto Image = MakeUploadTexture2D();
		const auto Volume = MakeUploadVolume();
		const FUpdateTextureRegion2D Rect{0, 0, 0, 0, 2, 2};
		const FUpdateTextureRegion3D Box{0, 0, 0, 0, 0, 0, 2, 2, 2};
		const auto Short = FRHITextureUploadData::Pack2D(Image, 0, 0, Rect, 8, FByteBuffer(15));
		ASSERT_FALSE(Short);
		EXPECT_EQ(Short.error(), ERHITextureUploadDataError::SourceTooSmall);
		const auto Packed = FRHITextureUploadData::Pack2D(Image, 0, 0, Rect, 8, FByteBuffer(16));
		ASSERT_TRUE(Packed);
		// Last slice starts at 12, its last row at 16 and ends at 18.
		const auto ShortVolume = FRHITextureUploadData::Pack3D(Volume, 0, Box, 4, 12, FByteBuffer(17));
		ASSERT_FALSE(ShortVolume);
		EXPECT_EQ(ShortVolume.error(), ERHITextureUploadDataError::SourceTooSmall);
		const auto PackedVolume = FRHITextureUploadData::Pack3D(Volume, 0, Box, 4, 12, FByteBuffer(18));
		ASSERT_TRUE(PackedVolume);
		auto Multisampled = Image;
		Multisampled.NumSamples = 4;
		EXPECT_FALSE(FRHITextureUploadData::Pack2D(Multisampled, 0, 0, Rect, 8, FByteBuffer(16)));
	}

	TEST(FRHICommandListTests, PackedUploadsRejectIncompatibleGraphDestinations)
	{
		const auto Image = MakeUploadTexture2D();
		const auto Packed = FRHITextureUploadData::Pack2D(Image, 0, 0, {0, 0, 0, 0, 2, 2}, 8, FByteBuffer(16));
		ASSERT_TRUE(Packed);
		auto Volume = MakeRefCount<FRHITexture>(MakeUploadVolume().SetFormat(Image.Format));
		auto WrongFormat = MakeRefCount<FRHITexture>(MakeUploadTexture2D(EPixelFormat::R8_UNORM));
		auto Small = MakeRefCount<FRHITexture>(FRHITextureCreateDesc::Create2D("Small", 1, 1, Image.Format)
			.SetFlags(ETextureCreateFlags::DestinationCopy));
		FRHICommandList Commands;
		EXPECT_DEATH(Commands.UpdateTexture(*Volume, *Packed), "Packed upload");
		EXPECT_DEATH(Commands.UpdateTexture(*WrongFormat, *Packed), "Packed upload");
		EXPECT_DEATH(Commands.UpdateTexture(*Small, *Packed), "Packed upload");
	}

	TEST(FRHICommandListTests, TextureUploadLayoutsRejectIncompleteAndOverflowingSources)
	{
		const auto Incomplete = ComputeTextureUploadLayout(EPixelFormat::R8_UNORM,
			{0, 0, 0, 0, 0, 0, 2, 2, 1}, 2, 0, 3);
		ASSERT_FALSE(Incomplete.has_value());
		EXPECT_EQ(Incomplete.error(), ERHITextureUploadDataError::SourceTooSmall);
		const auto Offset = ComputeTextureUploadLayout(EPixelFormat::R8_UNORM,
			{0, 0, 0, 0, INT32_MAX, INT32_MAX, 1, 1, 1}, UINT32_MAX, UINT32_MAX, 16);
		EXPECT_FALSE(Offset.has_value());
		const auto Footprint = ComputeTextureUploadLayout(EPixelFormat::RGBA32_FLOAT,
			{0, 0, 0, 0, 0, 0, UINT32_MAX, UINT32_MAX, 1}, UINT32_MAX, 0, SIZE_MAX);
		ASSERT_FALSE(Footprint.has_value());
		EXPECT_EQ(Footprint.error(), ERHITextureUploadDataError::FootprintOverflow);
	}

	TEST_F(FUploadReplayTests, BufferLocksTransferOwnedBytesAtUnlock)
	{
		TRefCountPtr<FTestBuffer> Buffer = MakeRefCount<FTestBuffer>(8);
		auto* Locked = static_cast<std::byte*>(Immediate.LockBuffer(
			Buffer.GetReference(), 2, 3, EResourceLockMode::WriteOnly));
		Locked[0] = std::byte{4};
		Locked[1] = std::byte{5};
		Locked[2] = std::byte{6};
		const auto LockedAddress = reinterpret_cast<uintptr_t>(Locked);

		EXPECT_FALSE(Immediate.CanDispatchToRHIThread());
		Immediate.UnlockBuffer(Buffer.GetReference());
		EXPECT_TRUE(Immediate.CanDispatchToRHIThread());
		Executor.Submit(ERHISubmitFlags::None);

		EXPECT_EQ(Context.ObservedBufferOffset, 2u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({4, 5, 6}));
		EXPECT_EQ(Context.ObservedBufferDataAddress, LockedAddress);
		EXPECT_NE(std::find(Context.Operations.begin(), Context.Operations.end(), "WriteBuffer"),
			Context.Operations.end());
	}

	TEST_F(FUploadReplayTests, DiscardLocksUseExactMappedRangeAndHoldItThroughReplay)
	{
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		const auto Before = GetBufferUploadStats();
		auto* Data = static_cast<std::byte*>(Immediate.LockBuffer(Buffer, 2, 3, EResourceLockMode::WriteOnlyDiscard));
		EXPECT_EQ(Data, Buffer->Memory->data() + 2);
		Data[0] = std::byte{4}; Data[1] = std::byte{5}; Data[2] = std::byte{6};
		EXPECT_FALSE(Buffer->Pool.TryAcquire(8, 1));
		Immediate.UnlockBuffer(Buffer);
		EXPECT_FALSE(Buffer->Pool.TryAcquire(8, 1));
		EXPECT_TRUE(Context.ObservedBufferData.empty());
		EXPECT_EQ(GetBufferUploadStats().LiveBytes, Before.LiveBytes);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBufferDataAddress, reinterpret_cast<uintptr_t>(Data));
		EXPECT_EQ(Context.ObservedBufferOffset, 2u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({4, 5, 6}));
		EXPECT_EQ(Buffer->FallbackDiscardCount, 0u);
		EXPECT_TRUE(Buffer->Pool.TryAcquire(8, 1));
	}

	TEST_F(FUploadReplayTests, DiscardLockExhaustionFallsBackWithoutCopyingAtUnlock)
	{
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		auto Busy = Buffer->Pool.TryAcquire(8, 1);
		auto* Data = static_cast<std::byte*>(Immediate.LockBuffer(Buffer, 1, 2, EResourceLockMode::WriteOnlyDiscard));
		EXPECT_NE(Data, Buffer->Memory->data() + 1);
		Data[0] = std::byte{7}; Data[1] = std::byte{8};
		const auto Address = reinterpret_cast<uintptr_t>(Data);
		Immediate.UnlockBuffer(Buffer);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBufferDataAddress, Address);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({7, 8}));
		EXPECT_EQ(Buffer->FallbackDiscardCount, 1u);
	}

	TEST_F(FUploadReplayTests, UnsupportedMappedDiscardLocksUseOrdinaryUpload)
	{
		auto Buffer = MakeRefCount<FTestBuffer>(8);
		auto* Data = static_cast<std::byte*>(Immediate.LockBuffer(Buffer, 3, 1, EResourceLockMode::WriteOnlyDiscard));
		*Data = std::byte{10};
		const auto Address = reinterpret_cast<uintptr_t>(Data);
		Immediate.UnlockBuffer(Buffer);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.ObservedBufferDataAddress, Address);
		EXPECT_EQ(Context.ObservedBufferOffset, 3u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({10}));
	}

	TEST_F(FUploadReplayTests, WriteOnlyPatchesDoNotAcquireOrDiscardMappedVersions)
	{
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		*static_cast<std::byte*>(Immediate.LockBuffer(Buffer, 0, 1, EResourceLockMode::WriteOnly)) = std::byte{9};
		Immediate.UnlockBuffer(Buffer);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Buffer->AcquireCount, 0u);
		EXPECT_EQ(Buffer->FallbackDiscardCount, 0u);
		EXPECT_EQ(Context.ObservedBufferData, MakeByteVector({9}));
	}

	TEST(FRHICommandListTests, AbandonedMappedWriteReleasesItsRangeWithoutReplay)
	{
		FRecordingCommandContext Context;
		auto Buffer = MakeRefCount<FTestMappedBuffer>();
		{
			FRHICommandListExecutor Executor(Context);
			auto& Commands = Executor.GetImmediateCommandList();
			Commands.LockBuffer(Buffer, 0, 1, EResourceLockMode::WriteOnlyDiscard);
			Commands.UnlockBuffer(Buffer);
			EXPECT_FALSE(Buffer->Pool.TryAcquire(8, 1));
		}
		EXPECT_TRUE(Context.ObservedBufferData.empty());
		EXPECT_TRUE(Buffer->Pool.TryAcquire(8, 1));
	}

	TEST(FRHICommandListTests, OwningUniformRangeSurvivesItsCreatingList)
	{
		FRHIUniformBufferRange Range;
		{
			FRHICommandList Producer;
			std::array<std::byte, 16> Bytes{};
			Range = Producer.CreateUniformBufferRange(Bytes.data(), Bytes.size());
		}
		ASSERT_TRUE(Range.ResourceOwner);
		ASSERT_EQ(Range.Buffer->GetResourceType(), ERHIResourceType::UniformBuffer);
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		Executor.GetImmediateCommandList().EnqueueLambda([Buffer = Range.ResourceOwner] {
			EXPECT_EQ(static_cast<FRHIUniformBuffer*>(Buffer.GetReference())->GetPendingData()->GetData().size(), 16u);
		}, 0);
		Range = {};
		Executor.Submit(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources);
	}

	TEST_F(FScheduledCommandListTests, LaterFramesPrepareWhileRHIReplayIsDelayed)
	{
		FRecordingCommandContext Context;
		FRHIThread Thread;
		ASSERT_TRUE(Thread.Start());
		FThreadEvent Started, Release;
		FRHICommandListExecutor Executor(Context, Thread);
		struct FReleaseOnExit { FThreadEvent& Event; ~FReleaseOnExit() { Event.Trigger(); } } ReleaseGuard{Release};
		auto& Commands = Executor.GetImmediateCommandList();
		Commands.EnqueueLambda([&] { Started.Trigger(); EXPECT_TRUE(Release.WaitFor(5.0)); });
		Executor.Submit(ERHISubmitFlags::None);
		ASSERT_TRUE(Started.WaitFor(1.0));
		const auto Buffer = MakeRefCount<FTestBuffer>(16);
		std::vector<FRHIUniformBufferRange> Uniforms;
		for (int Frame = 0; Frame < 4; ++Frame)
		{
			Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::BeginFrame);
			std::array<std::byte, 16> Bytes;
			Bytes.fill(static_cast<std::byte>(Frame + 10));
			Uniforms.push_back(Commands.CreateUniformBufferRange(Bytes.data(), Bytes.size()));
			Commands.WriteBuffer(Buffer, 0, Bytes);
			Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::EndFrame);
		}
		EXPECT_EQ(Executor.GetFrameNumber(), 0u);
		EXPECT_EQ(Executor.GetStats().WaitCount, 0u);
		EXPECT_EQ(Executor.GetStats().SynchronousOperationCount, 0u);
		EXPECT_GE(GetBufferUploadStats().LiveBytes, 64u);
		Release.Trigger();
		Thread.Flush();
		EXPECT_EQ(Executor.GetFrameNumber(), 4u);
		EXPECT_EQ(Context.ObservedBufferData, FByteBuffer(16, std::byte{13}));
		Uniforms.clear();
		Executor.Submit(ERHISubmitFlags::SubmitToGPU | ERHISubmitFlags::DeleteResources | ERHISubmitFlags::FlushRHIThread);
	}

	TEST(FRHICommandListTests, LogicalUniformCreationDoesNotSplitRecordedWork)
	{
		FRecordingCommandContext Context;
		FRHICommandListExecutor Executor(Context);
		FRHICommandListImmediate& Immediate = Executor.GetImmediateCommandList();
		Immediate.EnqueueLambda([&Context]() {
			Context.Operations.emplace_back("RecordedBeforeSync");
		});
		std::array<uint8, 16> UniformData{};

		Immediate.CreateUniformBufferRange(
			UniformData.data(), static_cast<uint32>(UniformData.size()));

		EXPECT_TRUE(Context.Operations.empty());
		EXPECT_EQ(Executor.GetCompletedSerial(), 0u);
		Executor.Submit(ERHISubmitFlags::None);
		EXPECT_EQ(Context.Operations, (std::vector<std::string>{
			"RecordedBeforeSync"}));
	}
} // namespace Durin::RHICommandListTest
