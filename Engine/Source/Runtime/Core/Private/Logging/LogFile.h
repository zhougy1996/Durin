#pragma once

#include "Logging/Logger.h"

namespace Durin::Private
{
	// A session owns its segments until the dispatcher has drained and closed them.
	class FLogFile
	{
	public:
		~FLogFile();
		auto Open(const FLogSettings& Settings) -> bool;
		auto Write(std::string_view Line) -> bool;
		auto Flush() -> bool;
		auto Close() -> void;
		auto IsOpen() const -> bool { return Stream.is_open(); }

	private:
		auto OpenSegment() -> bool;
		auto SegmentPath(uint64 Index) const -> std::filesystem::path;

		std::filesystem::path Directory;
		std::string Session;
		std::FILE* Lease = nullptr;
		std::ofstream Stream;
		uint64 Segment = 0;
		uint64 Bytes = 0;
		uint64 MaxBytes = 0;
		uint32 MaxSegments = 0;
	};
}
