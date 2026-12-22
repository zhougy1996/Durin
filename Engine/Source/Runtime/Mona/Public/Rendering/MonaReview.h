#pragma once

#include "CoreMinimal.h"
#include "MonaAPI.h"
#include "Misc/Time.h"

namespace Durin::Mona::Review
{
	// Frame and surface rows share the render frame number. Durations are milliseconds.
	struct FSample
	{
		uint64 Frame;
		const char* Kind;
		uint64 Surface = 0;
		uint64 Generation = 0;
		int Width = 0, Height = 0;
		double Interval = 0, Build = 0, Scene = 0, Submit = 0, Sync = 0;
		bool Focused = false;
		double Prepare = 0, Copy = 0, Record = 0;
		uint64 Uploaded = 0, Resident = 0, Draws = 0;
		bool Reused = false;
	};

	MONA_API extern const bool CaptureFrames;
	MONA_API extern const bool CaptureSurfaces;
	MONA_API auto Append(FSample Sample) -> void;
	MONA_API auto Save() -> void;

	inline auto Now() -> double { return CaptureSurfaces ? FTime::Seconds() * 1000.0 : 0; }
}
