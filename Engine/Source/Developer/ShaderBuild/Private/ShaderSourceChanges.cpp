#include "ShaderSourceChanges.h"
#include "ShaderBuild/ShaderPaths.h"

#if defined(_WIN32)
#include <Windows.h>
#elif defined(__APPLE__)
#include "Misc/FileHelper.h"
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
		// FSEvents coalesces writes and renames, even across explicit reloads. Compare
		// mounted sources at the reload boundary, without polling on normal frames.
		using FSnapshot = std::map<std::filesystem::path, FXxHash128>;
		std::optional<FSnapshot> Previous;

		static auto Capture() -> std::optional<FSnapshot>
		{
			FSnapshot Files;
			for (const auto& Mount : FShaderPaths::GetRegisteredMountPoints())
			{
				std::error_code Error;
				std::filesystem::recursive_directory_iterator It(Mount.SourceDir, Error);
				for (; !Error && It != std::filesystem::recursive_directory_iterator{}; It.increment(Error))
				{
					const auto Status = It->symlink_status(Error);
					if (Error) return {};
					if (std::filesystem::is_directory(Status)) continue;
					if (!std::filesystem::is_regular_file(Status)) return {};
					auto Hash = FFileHelper::HashFileXx128(It->path());
					if (!Hash) return {};
					Files.emplace(It->path(), *Hash);
				}
				if (Error) return {};
			}
			return Files;
		}

		auto Drain(std::set<std::string>& Paths, bool& ContentOnly) -> bool
		{
			auto Before = std::exchange(Previous, Capture());
			if (!Previous || !Before) return false;
			// A new or removed file can change import resolution outside the old dependency set.
			ContentOnly = Before->size() == Previous->size();
			for (const auto& [File, Hash] : *Previous)
			{
				const auto Old = Before->find(File);
				if (Old == Before->end()) ContentOnly = false;
				else if (Old->second != Hash && !Record(Paths, File)) return false;
			}
			return true;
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
