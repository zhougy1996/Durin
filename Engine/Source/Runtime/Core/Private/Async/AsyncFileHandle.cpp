#include "Async/AsyncFileHandle.h"
#include "Threading/QueuedThreadPool.h"
#include "Misc/AssertionMacros.h"

namespace Durin
{
	auto GetAsyncFileIOThreadPool() -> FQueuedThreadPool&
	{
		struct FFilePool
		{
			FQueuedThreadPool Pool;
			FFilePool() { requiref(Pool.Create(2, "FileIO"), "Cannot create file I/O workers."); }
			~FFilePool() { Pool.WaitForIdle(); Pool.Destroy(true); }
		};
		static FFilePool FileIO;
		return FileIO.Pool;
	}

	namespace
	{
		using FResult = std::variant<int64, FSharedByteBuffer, FFileSystemError>;

		class FReadRequest final : public IAsyncReadRequest
		{
		public:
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
			auto Finish(FResult Value, FAsyncFileCallBack& Callback) -> void
			{
				bool Cancelled;
				{
					std::lock_guard Lock(Mutex);
					Cancelled = bCancelled;
					if (Cancelled) Value = FFileSystemError{"File request cancelled.", std::make_error_code(std::errc::operation_canceled)};
					Result.emplace(std::move(Value));
				}
				try { if (Callback) Callback(Cancelled, this); }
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
			bool bCancelled = false;
			bool bComplete = false;
		};

		class FAsyncFile final : public IAsyncReadFileHandle, public std::enable_shared_from_this<FAsyncFile>
		{
		public:
			explicit FAsyncFile(std::unique_ptr<IFileHandle> InFile) : File(std::move(InFile)) {}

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
				auto Request = std::make_shared<FReadRequest>();
				auto Work = [Self = shared_from_this(), Request, Read, Callback = std::move(Callback)]() mutable {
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
					Request->Finish(std::move(Result), Callback);
				};
				require(GetAsyncFileIOThreadPool().Enqueue("File.ReadRequest", std::move(Work), {}, Priority));
				return Request;
			}
			std::unique_ptr<IFileHandle> File;
			std::mutex FileMutex;
		};
	}

	auto IPlatformFile::OpenAsyncRead(const FFilePath& Filename, EOpenReadFlags Flags)
		-> std::expected<std::shared_ptr<IAsyncReadFileHandle>, FFileSystemError>
	{
		auto File = OpenRead(Filename, Flags);
		if (!File) return std::unexpected(std::move(File.error()));
		return std::make_shared<FAsyncFile>(std::move(*File));
	}
}
