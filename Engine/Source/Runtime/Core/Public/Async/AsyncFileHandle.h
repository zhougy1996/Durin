#pragma once

#include "GenericPlatform/GenericPlatformFile.h"
#include "Serialization/SharedByteBuffer.h"
#include "Threading/QueuedWorkPriority.h"

namespace Durin
{
	class IAsyncReadRequest;
	class FQueuedThreadPool;
	using FAsyncFileCallBack = std::function<void(bool bWasCancelled, IAsyncReadRequest*)>;
	using FAsyncFileReadResult = std::expected<FSharedByteBuffer, FFileSystemError>;

	class IAsyncReadRequest
	{
	public:
		virtual ~IAsyncReadRequest() = default;
		virtual auto PollCompletion() const -> bool = 0;
		// As in UE, zero waits indefinitely. Completion includes callback return.
		virtual auto WaitCompletion(double TimeLimitSeconds = 0) const -> bool = 0;
		virtual auto Cancel() -> void = 0;
		// Results are available in the callback and after completion.
		virtual auto GetReadResults() const -> FAsyncFileReadResult = 0;
		virtual auto GetSizeResults() const -> std::expected<int64, FFileSystemError> = 0;
	};

	class IAsyncReadFileHandle
	{
	public:
		virtual ~IAsyncReadFileHandle() = default;
		virtual auto SizeRequest(FAsyncFileCallBack Callback = {}) -> std::shared_ptr<IAsyncReadRequest> = 0;
		virtual auto ReadRequest(int64 Offset, int64 BytesToRead,
			EQueuedWorkPriority Priority = EQueuedWorkPriority::Normal, FAsyncFileCallBack Callback = {},
			std::shared_ptr<FByteBuffer> UserSuppliedMemory = {})
			-> std::shared_ptr<IAsyncReadRequest> = 0;
	};

	// Shared by the generic file backend and synchronous file-provider adapters.
	CORE_API auto GetAsyncFileIOThreadPool() -> FQueuedThreadPool&;
	// Process shutdown, after file I/O producers have retired.
	CORE_API auto ShutdownAsyncFileIOThreadPool() -> void;
}
