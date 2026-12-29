#include "Logging/LogFile.h"

#include "Diagnostics/ProcessCrashContext.h"
#include "HAL/PlatformProcess.h"
#include "Misc/EmergencyOutput.h"
#include "Misc/FilePath.h"

#if defined(_WIN32)
#include <share.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace Durin::Private
{
	namespace
	{
		// A session may rotate away its first segment before the clock advances.
		auto NextSessionStamp() -> uint64
		{
			static std::mutex Mutex;
			static uint64 Last = 0;
			std::scoped_lock Lock(Mutex);
			const auto Now = std::chrono::system_clock::now().time_since_epoch();
			const auto Stamp = static_cast<uint64>(std::chrono::duration_cast<std::chrono::nanoseconds>(Now).count());
			Last = std::max(Stamp, Last + 1);
			return Last;
		}

		// Hold a separate lease across rotation. A crashed process releases its OS lock.
		auto AcquireLease(const std::filesystem::path& Path) -> std::FILE*
		{
#if defined(_WIN32)
			return _wfsopen(Path.c_str(), L"wbx", _SH_DENYRW);
#else
			auto* File = std::fopen(Path.c_str(), "wbx");
			if (File && flock(fileno(File), LOCK_EX | LOCK_NB) != 0)
			{
				std::fclose(File);
				return nullptr;
			}
			return File;
#endif
		}

		auto IsInactive(const std::filesystem::path& Path) -> bool
		{
			std::error_code Error;
			const auto Status = std::filesystem::symlink_status(Path, Error);
			if (Status.type() == std::filesystem::file_type::not_found) return true;
			if (Error || !std::filesystem::is_regular_file(Status) || std::filesystem::file_size(Path, Error) != 0) return false;
#if !defined(_WIN32)
			const int File = open(Path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
			if (File < 0) return false;
			const bool Unlocked = flock(File, LOCK_EX | LOCK_NB) == 0;
			close(File);
			if (!Unlocked) return false;
#endif
			// Windows denies deletion while the lease is open.
			return std::filesystem::remove(Path, Error);
		}

		auto SessionOf(std::string_view Name, std::string_view Prefix) -> std::string_view
		{
			// <prefix><20 decimal nanoseconds>-<10 decimal PID>.<20 decimal segment>.log
			if (!Name.starts_with(Prefix) || !Name.ends_with(".log")) return {};
			const auto Tail = Name.substr(Prefix.size());
			if (Tail.size() != 56 || Tail[20] != '-' || Tail[31] != '.') return {};
			const auto Digits = [](std::string_view Value) { return Value.find_first_not_of("0123456789") == Value.npos; };
			if (!Digits(Tail.substr(0, 20)) || !Digits(Tail.substr(21, 10)) || !Digits(Tail.substr(32, 20))) return {};
			return Name.substr(0, Prefix.size() + 31);
		}

		auto Cleanup(const std::filesystem::path& Directory, std::string_view Prefix,
			std::string_view Current, uint32 Keep) -> void
		{
			if (!std::filesystem::is_directory(std::filesystem::symlink_status(Directory))) return;
			std::map<std::string, std::vector<std::filesystem::path>, std::greater<>> Sessions;
			for (const auto& Entry : std::filesystem::directory_iterator(Directory))
			{
				std::error_code Error;
				if (!std::filesystem::is_regular_file(Entry.symlink_status(Error))) continue;
				const auto Name = FilePathToUtf8(Entry.path().filename());
				const auto Key = SessionOf(Name, Prefix);
				if (!Key.empty() && Key != Current) Sessions[std::string(Key)].push_back(Entry.path());
			}
			for (const auto& [Key, Files] : Sessions)
			{
				if (Keep > 0) { --Keep; continue; }
				if (!IsInactive(Directory / (Key + ".lock"))) continue;
				for (const auto& Path : Files)
				{
					std::error_code Error;
					if (std::filesystem::is_regular_file(std::filesystem::symlink_status(Path, Error)))
						std::filesystem::remove(Path, Error);
					if (Error) WriteEmergency("Could not remove an expired log segment.\n");
				}
			}
		}
	}

	FLogFile::~FLogFile() { Close(); }

	auto FLogFile::Open(const FLogSettings& Settings) -> bool
	{
		Directory = Settings.LogDirectory;
		MaxBytes = Settings.MaxFileSizeBytes;
		MaxSegments = Settings.MaxFilesPerSession;
		Segment = 0;
		std::filesystem::create_directories(Directory);
		auto Variant = Settings.RuntimeVariant;
		for (char& C : Variant)
			if (!std::isalnum(static_cast<unsigned char>(C)) && C != '-' && C != '_') C = '_';
		const auto Prefix = "Durin-" + Variant + "-";
		Session = std::format("{}{:020}-{:010}", Prefix, NextSessionStamp(), FPlatformProcess::CurrentProcessId());
		Lease = AcquireLease(Directory / (Session + ".lock"));
		if (!Lease || !OpenSegment()) return false;
		try { Cleanup(Directory, Prefix, Session, Settings.MaxSessions - 1); }
		catch (const std::filesystem::filesystem_error&) { WriteEmergency("Could not enumerate old log sessions.\n"); }
		return true;
	}

	auto FLogFile::SegmentPath(uint64 Index) const -> std::filesystem::path
	{
		return Directory / std::format("{}.{:020}.log", Session, Index);
	}

	auto FLogFile::OpenSegment() -> bool
	{
		const auto Path = SegmentPath(Segment);
		const auto Utf8 = FilePathToUtf8(Path);
		if (Utf8.size() >= ProcessCrashPathCapacity) return false;
		Stream.open(Path, std::ios::binary | std::ios::noreplace);
		if (!Stream) return false;
		PublishProcessCrashLogPath(Utf8);
		Bytes = 0;
		return true;
	}

	auto FLogFile::Write(std::string_view Line) -> bool
	{
		if (Bytes && Bytes + Line.size() > MaxBytes)
		{
			Stream.close();
			PublishProcessCrashLogPath("");
			if (!Stream) return false;
			++Segment;
			if (!OpenSegment()) return false;
			if (Segment >= MaxSegments)
			{
				const auto Old = SegmentPath(Segment - MaxSegments);
				std::error_code Error;
				if (!std::filesystem::is_regular_file(std::filesystem::symlink_status(Old, Error))
					|| !std::filesystem::remove(Old, Error)) return false;
			}
		}
		if (!Stream.write(Line.data(), static_cast<std::streamsize>(Line.size()))) return false;
		Bytes += Line.size();
		return true;
	}

	auto FLogFile::Flush() -> bool
	{
		return static_cast<bool>(Stream.flush());
	}

	auto FLogFile::Close() -> void
	{
		if (Stream.is_open())
		{
			const bool HadError = !Stream;
			Stream.close();
			PublishProcessCrashLogPath("");
			if (!HadError && !Stream) WriteEmergency("Log file close failed.\n");
		}
		if (Lease)
		{
			std::fclose(Lease);
			Lease = nullptr;
			std::error_code Error;
			std::filesystem::remove(Directory / (Session + ".lock"), Error);
		}
	}
}
