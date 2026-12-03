#include "ShaderSourceChanges.h"
#include "ShaderBuild/ShaderPaths.h"

#if defined(_WIN32)
#include <Windows.h>
#elif defined(__APPLE__)
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#endif

namespace Durin
{
	namespace
	{
		auto Record(std::set<std::string>& Paths, const std::filesystem::path& File) -> bool
		{
			std::string Path;
			if (!FShaderPaths::TryMakeVirtualSourcePath(File.generic_string(), Path)) return false;
			Paths.insert(std::move(Path));
			return true;
		}
	}

	struct FShaderSourceChanges::FImpl
	{
#if defined(_WIN32)
		struct FDirectory
		{
			std::filesystem::path Path;
			HANDLE Directory = INVALID_HANDLE_VALUE;
			OVERLAPPED Read{};
			alignas(DWORD) std::array<std::byte, 32768> Buffer{};

			explicit FDirectory(const std::string& Source) : Path(Source)
			{
				if (!Path.has_filename()) Path = Path.parent_path();
				Read.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
			}
			bool Pending = false;
			auto Arm() -> bool
			{
				if (Directory == INVALID_HANDLE_VALUE)
				{
					Directory = CreateFileW(Path.c_str(), FILE_LIST_DIRECTORY,
						FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
						FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
				}
				if (Directory == INVALID_HANDLE_VALUE || !Read.hEvent) return false;
				const auto Event = Read.hEvent;
				Read = {};
				Read.hEvent = Event;
				ResetEvent(Event);
				Pending = ReadDirectoryChangesW(Directory, Buffer.data(), static_cast<DWORD>(Buffer.size()), TRUE,
					FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE
					| FILE_NOTIFY_CHANGE_SIZE, nullptr, &Read, nullptr) != FALSE;
				return Pending;
			}
			~FDirectory()
			{
				if (Pending)
				{
					CancelIoEx(Directory, &Read);
					DWORD Bytes = 0;
					GetOverlappedResult(Directory, &Read, &Bytes, TRUE);
				}
				if (Directory != INVALID_HANDLE_VALUE) CloseHandle(Directory);
				if (Read.hEvent) CloseHandle(Read.hEvent);
			}
			auto Drain(std::set<std::string>& Paths, bool& ContentOnly) -> bool
			{
				if (!Pending) { Arm(); return false; }
				// Rearming can immediately deliver events queued behind the completed read.
				for (unsigned Batch = 0; Batch < 64; ++Batch)
				{
					DWORD Bytes = 0;
					if (!GetOverlappedResult(Directory, &Read, &Bytes, FALSE))
					{
						if (GetLastError() == ERROR_IO_INCOMPLETE) return true;
						Pending = false;
						CloseHandle(Directory);
						Directory = INVALID_HANDLE_VALUE;
						Arm();
						return false;
					}
					Pending = false;
					for (DWORD Offset = 0; Offset < Bytes;)
					{
						const auto* Item = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(Buffer.data() + Offset);
						const auto File = Path / std::wstring_view(Item->FileName, Item->FileNameLength / sizeof(wchar_t));
						std::error_code Error;
						if (Item->Action != FILE_ACTION_MODIFIED || !std::filesystem::is_directory(File, Error))
						{
							ContentOnly &= Record(Paths, File) && Item->Action == FILE_ACTION_MODIFIED && !Error
								&& std::filesystem::is_regular_file(std::filesystem::symlink_status(File, Error)) && !Error;
						}
						if (!Item->NextEntryOffset) break;
						Offset += Item->NextEntryOffset;
					}
					if (!Arm() || Bytes == 0) return false;
				}
				return false;
			}
		};
		std::vector<std::unique_ptr<FDirectory>> Directories;
		FImpl()
		{
			for (const auto& Mount : FShaderPaths::GetRegisteredMountPoints())
			{
				auto Directory = std::make_unique<FDirectory>(Mount.SourceDir);
				if (!Directory->Arm()) DURIN_WARN("Cannot watch shader directory {} (Windows error {}).", Mount.SourceDir, GetLastError());
				Directories.push_back(std::move(Directory));
			}
		}
		auto Drain(std::set<std::string>& Paths, bool& ContentOnly) -> bool
		{
			bool Complete = true;
			for (auto& Directory : Directories) Complete &= Directory->Drain(Paths, ContentOnly);
			return Complete;
		}
#elif defined(__APPLE__)
		FSEventStreamRef Stream = nullptr;
		dispatch_queue_t Queue = dispatch_queue_create("Durin.ShaderSourceChanges", DISPATCH_QUEUE_SERIAL);
		std::mutex Mutex;
		std::set<std::string> Changed;
		bool Complete = true;
		bool ContentOnly = true;
		static void Receive(ConstFSEventStreamRef, void* Context, size_t Count, void* Paths,
			const FSEventStreamEventFlags Flags[], const FSEventStreamEventId[])
		{
			auto& Self = *static_cast<FImpl*>(Context);
			std::lock_guard Lock(Self.Mutex);
			for (size_t I = 0; I < Count; ++I)
			{
				if (Flags[I] & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagRootChanged))
					Self.Complete = false;
				if ((Flags[I] & kFSEventStreamEventFlagItemIsDir)
					&& !(Flags[I] & (kFSEventStreamEventFlagItemRenamed | kFSEventStreamEventFlagItemRemoved
						| kFSEventStreamEventFlagItemCreated))) continue;
				if (Self.Changed.size() >= 8192) Self.Complete = false;
				if (Self.Complete)
				{
					constexpr auto Required = kFSEventStreamEventFlagItemIsFile | kFSEventStreamEventFlagItemModified;
					constexpr auto Structural = kFSEventStreamEventFlagItemRenamed | kFSEventStreamEventFlagItemRemoved
						| kFSEventStreamEventFlagItemCreated | kFSEventStreamEventFlagItemIsSymlink;
					Self.ContentOnly &= Record(Self.Changed, static_cast<char**>(Paths)[I])
						&& (Flags[I] & Required) == Required && !(Flags[I] & Structural);
				}
			}
		}
		FImpl()
		{
			auto Roots = CFArrayCreateMutable(nullptr, 0, &kCFTypeArrayCallBacks);
			for (const auto& Mount : FShaderPaths::GetRegisteredMountPoints())
			{
				auto Path = CFStringCreateWithCString(nullptr, Mount.SourceDir.c_str(), kCFStringEncodingUTF8);
				if (Path) { CFArrayAppendValue(Roots, Path); CFRelease(Path); }
			}
			FSEventStreamContext Context{0, this, nullptr, nullptr, nullptr};
			Stream = FSEventStreamCreate(nullptr, Receive, &Context, Roots, kFSEventStreamEventIdSinceNow,
				0, kFSEventStreamCreateFlagFileEvents | kFSEventStreamCreateFlagWatchRoot | kFSEventStreamCreateFlagNoDefer);
			CFRelease(Roots);
			if (Stream)
			{
				FSEventStreamSetDispatchQueue(Stream, Queue);
				if (!FSEventStreamStart(Stream)) { FSEventStreamInvalidate(Stream); FSEventStreamRelease(Stream); Stream = nullptr; }
			}
		}
		~FImpl()
		{
			if (Stream) { FSEventStreamStop(Stream); FSEventStreamInvalidate(Stream); FSEventStreamRelease(Stream); }
			dispatch_sync_f(Queue, nullptr, [](void*) {});
			dispatch_release(Queue);
		}
		auto Drain(std::set<std::string>& Paths, bool& InContentOnly) -> bool
		{
			if (!Stream) return false;
			FSEventStreamFlushSync(Stream);
			std::lock_guard Lock(Mutex);
			Paths.swap(Changed);
			InContentOnly = std::exchange(ContentOnly, true);
			return std::exchange(Complete, true);
		}
#else
		auto Drain(std::set<std::string>&, bool&) -> bool { return false; }
#endif
	};

	FShaderSourceChanges::FShaderSourceChanges() : Impl(std::make_unique<FImpl>()) {}
	FShaderSourceChanges::~FShaderSourceChanges() = default;
	auto FShaderSourceChanges::Take() -> FShaderSourceChangeBatch
	{
		std::set<std::string> Paths;
		bool ContentOnly = true;
		if (!Impl->Drain(Paths, ContentOnly)) return {};
		return {.Paths = {Paths.begin(), Paths.end()}, .bComplete = true, .bContentOnly = ContentOnly};
	}
}
