#include "Async/AsyncFileHandle.h"
#include "Async/AsyncFileTestSupport.h"
#include "Logging/Logger.h"
#include "Threading/QueuedThreadPool.h"
#include "Misc/AssertionMacros.h"

namespace Durin
{
	namespace
	{
		struct FFilePool
		{
			std::mutex Mutex;
			FQueuedThreadPool Pool;
			bool bStarted = false;
			bool bStopped = false;

			FFilePool()
			{
				// Workers log on exit. Construct the logger before registering the pool for static destruction.
				FLogger::Get();
			}

			~FFilePool() { Pool.WaitForIdle(); Pool.Destroy(true); }
		};

		auto GetFilePool() -> FFilePool&
		{
			static FFilePool FileIO;
			return FileIO;
		}

		using FResult = std::variant<int64, FSharedByteBuffer, FFileSystemError>;

		class FReadRequest final : public IAsyncReadRequest
		{
		public:
			explicit FReadRequest(FAsyncFileCallBack InCallback) : Callback(std::move(InCallback)) {}

			auto PollCompletion() const -> bool override
			{
				std::lock_guard Lock(Mutex);
				return bComplete;
			}
			auto WaitCompletion(double Seconds) const -> bool override
			{
				require(Seconds >= 0 && std::isfinite(Seconds));
				std::unique_lock Lock(Mutex);
				if (Seconds > 0) return Done.wait_for(Lock, std::chrono::duration<double>(Seconds), [&] { return bComplete; });
				Done.wait(Lock, [&] { return bComplete; });
				return true;
			}
			auto Cancel() -> void override
			{
				std::lock_guard Lock(Mutex);
				if (!Result) bCancelled = true;
			}
			auto GetReadResults() const -> FAsyncFileReadResult override { return Get<FSharedByteBuffer>(); }
			auto GetSizeResults() const -> std::expected<int64, FFileSystemError> override { return Get<int64>(); }

			auto IsCancelled() const -> bool
			{
				std::lock_guard Lock(Mutex);
				return bCancelled;
			}
			auto Finish(FResult Value) -> void
			{
				bool Cancelled;
				{
					std::lock_guard Lock(Mutex);
					Cancelled = bCancelled;
					if (Cancelled) Value = FFileSystemError{"File request cancelled.", std::make_error_code(std::errc::operation_canceled)};
					Result.emplace(std::move(Value));
				}
				auto Completion = std::move(Callback);
				try { if (Completion) Completion(Cancelled, this); }
				catch (...) { MarkComplete(); throw; }
				MarkComplete();
			}

		private:
			auto MarkComplete() -> void
			{
				{
					std::lock_guard Lock(Mutex);
					bComplete = true;
				}
				Done.notify_all();
			}

			template<typename T>
			auto Get() const -> std::expected<T, FFileSystemError>
			{
				std::lock_guard Lock(Mutex);
				require(Result.has_value());
				if (auto* Error = std::get_if<FFileSystemError>(&*Result)) return std::unexpected(*Error);
				return std::get<T>(*Result);
			}
			mutable std::mutex Mutex;
			mutable std::condition_variable Done;
			std::optional<FResult> Result;
			FAsyncFileCallBack Callback;
			bool bCancelled = false;
			bool bComplete = false;
		};

		class FAsyncFile final : public IAsyncReadFileHandle, public std::enable_shared_from_this<FAsyncFile>
		{
		public:
			explicit FAsyncFile(std::unique_ptr<IFileHandle> InFile) : File(std::move(InFile)) {}

			auto LockForTests() -> std::unique_lock<std::mutex> { return std::unique_lock(FileMutex); }

			auto SizeRequest(FAsyncFileCallBack Callback) -> std::shared_ptr<IAsyncReadRequest> override
			{
				return Submit(EQueuedWorkPriority::Normal, std::move(Callback), [](IFileHandle& Handle) -> FResult {
					const int64 Size = Handle.Size();
					if (Size < 0) return FFileSystemError{"Cannot query file size.", std::make_error_code(std::errc::io_error)};
					return Size;
				});
			}
			auto ReadRequest(int64 Offset, int64 Size, EQueuedWorkPriority Priority, FAsyncFileCallBack Callback,
				std::shared_ptr<FByteBuffer> UserSuppliedMemory)
				-> std::shared_ptr<IAsyncReadRequest> override
			{
				return Submit(Priority, std::move(Callback), [Offset, Size, Memory = std::move(UserSuppliedMemory)](IFileHandle& Handle) -> FResult {
					const int64 Extent = Handle.Size();
					if (Extent < 0) return FFileSystemError{"Cannot query file size.", std::make_error_code(std::errc::io_error)};
					if (Offset < 0 || Size < 0 || Offset > Extent || Size > Extent - Offset ||
						static_cast<uint64>(Size) > FByteBuffer{}.max_size())
						return FFileSystemError{"Read range exceeds file extent.", std::make_error_code(std::errc::invalid_argument)};
					if (Memory && Memory->size() < static_cast<uint64>(Size))
						return FFileSystemError{"Destination is too small.", std::make_error_code(std::errc::invalid_argument)};
					auto Bytes = Memory ? Memory : std::make_shared<FByteBuffer>(static_cast<size_t>(Size));
					if (!Handle.ReadAt(reinterpret_cast<uint8*>(Bytes->data()), Size, Offset))
						return FFileSystemError{"File range read failed.", std::make_error_code(std::errc::io_error)};
					return FSharedByteBuffer::Share(std::move(Bytes)).MakeView(0, Size);
				});
			}

		private:
			template<typename F>
			auto Submit(EQueuedWorkPriority Priority, FAsyncFileCallBack Callback, F Read) -> std::shared_ptr<IAsyncReadRequest>
			{
				auto Request = std::make_shared<FReadRequest>(std::move(Callback));
				auto Work = [Self = shared_from_this(), Request, Read] {
					FResult Result;
					try
					{
						// Physical ReadAt may temporarily move the handle's shared file cursor.
						std::lock_guard Lock(Self->FileMutex);
						if (!Request->IsCancelled()) Result = Read(*Self->File);
					}
					catch (const std::exception& Error)
					{
						Result = FFileSystemError{Error.what(), std::make_error_code(std::errc::io_error)};
					}
					catch (...)
					{
						Result = FFileSystemError{"File backend failed.", std::make_error_code(std::errc::io_error)};
					}
					Request->Finish(std::move(Result));
				};
				if (!GetAsyncFileIOThreadPool().Enqueue("File.ReadRequest", std::move(Work), {}, Priority))
				{
					Request->Cancel();
					Request->Finish({});
				}
				return Request;
			}
			std::unique_ptr<IFileHandle> File;
			std::mutex FileMutex;
		};
	}

	auto Testing::WithLockedAsyncFile(std::unique_ptr<IFileHandle> File,
		const std::function<void(IAsyncReadFileHandle&)>& Submit) -> void
	{
		auto Handle = std::make_shared<FAsyncFile>(std::move(File));
		auto Lock = Handle->LockForTests();
		Submit(*Handle);
	}

	auto GetAsyncFileIOThreadPool() -> FQueuedThreadPool&
	{
		auto& FileIO = GetFilePool();
		std::lock_guard Lock(FileIO.Mutex);
		if (!FileIO.bStarted && !FileIO.bStopped)
		{
			requiref(FileIO.Pool.Create(2, "FileIO"), "Cannot create file I/O workers.");
			FileIO.bStarted = true;
		}
		return FileIO.Pool;
	}

	auto ShutdownAsyncFileIOThreadPool() -> void
	{
		auto& FileIO = GetFilePool();
		{
			std::lock_guard Lock(FileIO.Mutex);
			if (FileIO.bStopped) return;
			FileIO.bStopped = true;
		}
		FileIO.Pool.WaitForIdle();
		FileIO.Pool.Destroy(true);
	}

	auto IPlatformFile::OpenAsyncRead(const FFilePath& Filename, EOpenReadFlags Flags)
		-> std::expected<std::shared_ptr<IAsyncReadFileHandle>, FFileSystemError>
	{
		auto File = OpenRead(Filename, Flags);
		if (!File) return std::unexpected(std::move(File.error()));
		return std::make_shared<FAsyncFile>(std::move(*File));
	}
}
