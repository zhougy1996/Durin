#include "RenderingThread.h"
#include "Misc/StartupFailure.h"

#include "Threading/Runnable.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Tasks/Private/NamedTaskThread.h"

#include "RHI.h"
#include "RHITextureReference.h"
#include "TextureProxy.h"
#include "RHITransition.h"
#include "RHICommandList.h"
#include "RHIGlobals.h"
#include "RenderResource.h"
#include "Profiling/Profiling.h"

namespace Durin
{
	namespace
	{
		std::array<FTextureRHIRef, static_cast<size_t>(ETextureProxy::Count)> TextureProxies;

		auto CheckRenderingThreadShutdown() -> void
		{
			TextureProxies = {};
			FRHITextureReference::DefaultTexture = nullptr;
			const bool bResourcesReleased =
				ValidateRenderResourceShutdown_RenderThread();
			FRHICommandListImmediate::Get().ImmediateFlush(
				EImmediateFlushType::FlushRHIThreadFlushResources,
				ERHISubmitFlags::FlushRHIThread);
			const FRHICommandListExecutorStats ExecutorStats =
				GCommandListExecutor.GetStats();
			const char* ExecutorMode = ExecutorStats.Mode
				== ERHICommandListExecutorMode::Threaded ? "threaded" : "inline";
			DURIN_TRACE(
				"RHI executor drained (mode: {}): {} command(s), {} payload byte(s), "
				"{} batch(es), {} submission group(s), {} ns replay, {} wait(s), "
				"{} synchronous operation(s), "
				"{} ns wait duration, peak queue {} entry(s)/{} batch(es)/{} byte(s).",
				ExecutorMode,
				ExecutorStats.RecordedCommandCount,
				ExecutorStats.RecordedPayloadBytes,
				ExecutorStats.SubmittedBatchCount,
				ExecutorStats.SubmissionGroupCount,
				ExecutorStats.ReplayDurationNanoseconds,
				ExecutorStats.WaitCount,
				ExecutorStats.SynchronousOperationCount,
				ExecutorStats.WaitDurationNanoseconds,
				ExecutorStats.PeakQueueEntryCount,
				ExecutorStats.PeakQueueBatchCount,
				ExecutorStats.PeakQueuePayloadBytes);
			const auto UploadStats = GetBufferUploadStats();
			DURIN_TRACE("RHI upload bounds: "
				"CPU upload live/peak={}/{}, backing reserved live/peak/capacity={}/{}/{}.",
				UploadStats.LiveBytes, UploadStats.PeakBytes,
				UploadStats.BackingLiveBytes, UploadStats.BackingPeakBytes,
				UploadStats.BackingReservedCapacity);
			const size_t PendingRHIDeletes =
				FRHIResource::GetNumPendingDeletes();
			if (PendingRHIDeletes != 0)
			{
				DURIN_ERROR(
					"Rendering thread shutdown left {} RHI resource(s) "
					"pending deletion.",
					PendingRHIDeletes);
			}
			checkf(bResourcesReleased,
				"Rendering thread shutdown found live render resources.");
			checkf(PendingRHIDeletes == 0,
				"Rendering thread shutdown left pending RHI deletions.");
			checkf(ExecutorStats.PendingBatchCount == 0,
				"Rendering thread shutdown left unreplayed RHI command batches.");
			checkf(GCommandListExecutor.GetLastSubmittedSerial()
				== GCommandListExecutor.GetCompletedSerial(),
				"Rendering thread shutdown left incomplete RHI submissions.");
		}

		class FRenderingThread final : public FRunnable
		{
		public:
			auto Start() -> void
			{
				std::lock_guard Lock(Mutex);
				require(!GRenderingThread);
				Queue = Private::FNamedTaskThread::Open(Tasks::ETaskThread::RenderThread);
				GRenderingThread = FRunnableThread::Create(this, "RenderingThread", 0,
					EThreadPriority::Normal, EThreadRole::RenderingThread);
				if (!GRenderingThread) ExitOnStartupFailure("RenderCore", "Rendering thread creation failed.");
			}

			auto Stop() -> void override
			{
				std::lock_guard Lock(Mutex);
				require(Queue && Queue->IsAcceptingTasks());
				Queue->CloseAdmission();
			}

			auto IsRunning() -> bool
			{
				std::lock_guard Lock(Mutex);
				return Queue != nullptr;
			}

			auto Enqueue(const char* Name,
				TMoveOnlyFunction<void(FRHICommandListImmediate&)>&& Function) -> void
			{
				std::lock_guard Lock(Mutex);
				// Accepted commands can enqueue ordered cleanup until the consumer runs out of work.
				requiref(Queue && (Queue->IsAcceptingTasks() || GetCurrentThread() == GRenderingThread),
					"Render command '{}' was submitted outside the rendering thread lifetime.", Name);
				Queue->EnqueueCommand([Name, Command = std::move(Function)]() mutable {
					DURIN_PROFILE_CPU_ZONE_NAMED("RenderCommand.Execute");
					DURIN_PROFILE_CPU_ZONE_TEXT(std::string_view(Name ? Name : "").substr(0, 128));
					Command(FRHICommandListImmediate::Get());
				});
			}

			auto Run() -> uint32 override
			{
				std::unique_lock Lock(Mutex);
				check(IsInRenderingThread());
				Queue->AttachToCurrentThread();
				for (;;)
				{
					const uint64 Observed = Queue->PrepareWait();
					const size_t MainCount = Queue->MainWorkCount();
					if (MainCount == 0 && !Queue->IsAcceptingTasks())
					{
						Lock.unlock();
						Queue->ProcessThreadUntilIdle(Tasks::ETaskThread::RenderThread_Local);
						Lock.lock();
						if (Queue->MainWorkCount()) continue;
						Queue->DetachFromCurrentThread();
						Queue->Unpublish();
						Queue.reset();
						break;
					}
					Lock.unlock();
					for (size_t Index = 0; Index < MainCount; ++Index)
					{
						if (!Queue->ProcessMainLoopEntry()) break;
					}
					if (!Queue->ProcessOne(Tasks::ETaskThread::RenderThread_Local) && MainCount == 0)
						Queue->Wait(Observed);
					Lock.lock();
				}
				Lock.unlock();
				CheckRenderingThreadShutdown();
				return 0;
			}

		private:
			std::mutex Mutex;
			std::shared_ptr<Private::FNamedTaskThread> Queue;
		};

		FRenderingThread RenderingThread;
		std::deque<FRenderCommandFence> RenderFrameFences;
		std::deque<FRenderCommandFence> RHIFrameFences;

		auto WaitForOldFrames(std::deque<FRenderCommandFence>& Fences, size_t AllowedLag) -> void
		{
			while (Fences.size() > AllowedLag)
			{
				Fences.front().Wait();
				Fences.pop_front();
			}
		}
	}

	FRenderCommandFence::FRenderCommandFence() = default;
	FRenderCommandFence::~FRenderCommandFence() = default;

	auto FRenderCommandFence::BeginFence(ERenderCommandFenceMode Mode) -> void
	{
		check(IsInGameThread());
		// The render queue owns this scheduler-independent signal through execution.
		// Signaling never needs GameThread work.
		Tasks::FTaskEvent Event("RenderCommandFence");
		auto Fence = Mode == ERenderCommandFenceMode::RHIThread
			? std::make_shared<FRHICommandListFence>() : nullptr;
		CompletionTask = Event;
		RHIFence = Fence;
		EnqueueRenderCommand("FenceCommand",
			[Event = std::move(Event), Fence = std::move(Fence)](FRHICommandListImmediate& Commands) mutable {
				if (Fence)
				{
					// The CPU fence covers native submission when a backend is active.
					const auto Flags = IsRHIInitialized() ? ERHISubmitFlags::SubmitToGPU : ERHISubmitFlags::None;
					*Fence = Commands.GetExecutor().SubmitFence(Flags);
				}
				Event.Trigger();
			});
	}

	auto FRenderCommandFence::Wait(std::source_location Caller) -> void
	{
		check(IsInGameThread());
		if (!CompletionTask.IsValid()) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("RenderCommandFence.Wait");
		const auto Started = std::chrono::steady_clock::now();
		// A render barrier waits for its ordered signal without dispatching unrelated Game tasks.
		CompletionTask.Wait(std::numeric_limits<double>::infinity());
		const auto RenderCompleted = std::chrono::steady_clock::now();

		if (RHIFence) RHIFence->Wait();
		const double RenderMS = std::chrono::duration<double, std::milli>(RenderCompleted - Started).count();
		const double RHIMS = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - RenderCompleted).count();
		if (Profiling::AreStartupDiagnosticsEnabled() && RenderMS + RHIMS >= 20.0)
			DURIN_DEBUG("Render fence wait: task={} | caller={}:{} ({}) | render={:.3f} ms | rhi={:.3f} ms",
				CompletionTask.GetTaskId(), Caller.file_name(), Caller.line(), Caller.function_name(), RenderMS, RHIMS);
		CompletionTask = {};
		RHIFence.reset();
	}

	auto FRenderCommandFence::IsFenceComplete() const -> bool
	{
		check(IsInGameThread());
		if (!CompletionTask.IsValid()) return true;
		if (!CompletionTask.IsCompleted()) return false;
		return !RHIFence || RHIFence->IsComplete();
	}

	namespace FFrameSync
	{
		auto Sync(EFlushMode FlushMode) -> void
		{
			check(IsInGameThread());
			const auto SyncStarted = std::chrono::steady_clock::now();
			const bool bFullSync = FlushMode == EFlushMode::Threads;
			RenderFrameFences.emplace_back().BeginFence(ERenderCommandFenceMode::RenderThread);
			WaitForOldFrames(RenderFrameFences, bFullSync ? 0 : 1);
			RHIFrameFences.emplace_back().BeginFence(ERenderCommandFenceMode::RHIThread);
			WaitForOldFrames(RHIFrameFences, bFullSync ? 0 : 2);
			const double SyncMS = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - SyncStarted).count();
			if (Profiling::AreStartupDiagnosticsEnabled() && SyncMS >= 20.0)
				DURIN_DEBUG("Render frame sync: mode={} | {:.3f} ms", bFullSync ? "Threads" : "EndFrame", SyncMS);
		}
	} // namespace FFrameSync

	auto GetTextureProxy_RenderThread(FRHICommandListImmediate& Commands,
		ETextureProxy Kind) -> const FTextureRHIRef&
	{
		check(IsInRenderingThread() && Kind < ETextureProxy::Count);
		auto& Texture = TextureProxies[static_cast<size_t>(Kind)];
		if (Texture) return Texture;

		using FPixel = std::array<uint8, 4>;
		constexpr FPixel Light{200, 200, 200, 128}, Dark{128, 128, 128, 128};
		std::array<FPixel, 4> Pixels{Light, Dark, Dark, Light};
		if (Kind == ETextureProxy::Normal) Pixels.fill({128, 128, 255, 255});
		if (Kind == ETextureProxy::DataMask) Pixels.fill({0, 0, 0, 0});

		const bool Cube = Kind == ETextureProxy::Cube;
		auto Desc = Cube ? FRHITextureCreateDesc::CreateCube("AsyncCubeProxy").SetExtent(2).SetFormat(EPixelFormat::RGBA8_UNORM)
			: FRHITextureCreateDesc::Create2D("AsyncTextureProxy", 2, 2, EPixelFormat::RGBA8_UNORM);
		Texture = GDynamicRHI->RHICreateTexture(Commands, Desc.SetFlags(ETextureCreateFlags::ShaderResource));
		require(Texture);
		const uint32 Slices = Cube ? TextureCubeFaceCount : 1;
		for (uint32 Slice = 0; Slice < Slices; ++Slice)
			Commands.UpdateTexture2D(Texture, 0, Slice, {0, 0, 0, 0, 2, 2}, 2 * sizeof(FPixel), std::as_bytes(std::span(Pixels)));
		Commands.Transition(std::array{FRHITransitionInfo::Whole(
			Texture, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead)});
		return Texture;
	}

	auto InitRenderingThread() -> void
	{
		RenderingThread.Start();
		if (!GDynamicRHI) return;
		EnqueueRenderCommand("InitTextureReferenceDefault", [](FRHICommandListImmediate& Commands) {
			auto& Black = FRHITextureReference::DefaultTexture;
			Black = GDynamicRHI->RHICreateTexture(Commands, FRHITextureCreateDesc::Create2D("DefaultBlack", 1, 1, EPixelFormat::RGBA8_UNORM)
				.SetFlags(ETextureCreateFlags::ShaderResource));
			require(Black);
			constexpr std::array<uint8, 4> Pixel{0, 0, 0, 255};
			Commands.UpdateTexture2D(Black, 0, 0, {0, 0, 0, 0, 1, 1}, 4, std::as_bytes(std::span(Pixel)));
			Commands.Transition(std::array{FRHITransitionInfo::Whole(
				Black, ERHIAccess::TransferWrite, ERHIAccess::GraphicsShaderRead)});
		});
	}

	auto ShutdownRenderingThread() -> void
	{
		check(IsInGameThread());
		require(GRenderingThread);
		FlushRenderingCommands();
		GRenderingThread->Kill(true);
		delete GRenderingThread;
		GRenderingThread = nullptr;
	}

	auto IsRenderingThreadRunning() -> bool
	{
		return RenderingThread.IsRunning();
	}

	auto FlushRenderingCommands() -> void
	{
		check(IsInGameThread());
		// Stopped admission owns no accepted work, including before RHI startup.
		if (!IsRenderingThreadRunning()) return;
		ENQUEUE_RENDER_COMMAND(FlushPendingDeleteRHIResourcesCmd)([](FRHICommandListImmediate& RHICmdList) {
			RHICmdList.ImmediateFlush(
				EImmediateFlushType::DispatchToRHIThread,
				ERHISubmitFlags::DeleteResources);
		});
		FFrameSync::Sync(FFrameSync::EFlushMode::Threads);
	}

	auto EnqueueRenderCommand(const char* Name,
		TMoveOnlyFunction<void(FRHICommandListImmediate&)> Function) -> void
	{
		if (IsInRenderingThread())
		{
			Function(FRHICommandListImmediate::Get());
			return;
		}
		EnqueueRenderCommandDeferred(Name, std::move(Function));
	}

	auto EnqueueRenderCommandDeferred(const char* Name,
		TMoveOnlyFunction<void(FRHICommandListImmediate&)> Function) -> void
	{
		RenderingThread.Enqueue(Name, std::move(Function));
	}

} // namespace Durin
