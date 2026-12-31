#pragma once

#include "CoreMinimal.h"

#if DO_CHECK
#include "RDGPass.h"

namespace Durin
{
	class FRDGRecordingScope final
	{
	public:
		explicit FRDGRecordingScope(const FRDGPass& Pass) : Previous(Current) { Current = &Pass; }
		~FRDGRecordingScope() { Current = Previous; }
		FRDGRecordingScope(const FRDGRecordingScope&) = delete;
		auto operator=(const FRDGRecordingScope&) -> FRDGRecordingScope& = delete;

		static auto GetPass() -> const FRDGPass&
		{
			checkf(Current, "RDG resource access outside pass recording.");
			return *Current;
		}

		static void ValidateShaderFrequency(EShaderFrequency Frequency)
		{
			if (!Current) return;
			const bool bGraphics = Frequency == EShaderFrequency::Vertex || Frequency == EShaderFrequency::Fragment;
			checkf((Current->Type == ERDGAccessDomain::Graphics && bGraphics)
				|| (Current->Type == ERDGAccessDomain::Compute && Frequency == EShaderFrequency::Compute),
				"Render graph pass '{}' domain is incompatible with shader frequency", Current->Event.GetName());
		}

	private:
		inline static thread_local const FRDGPass* Current = nullptr;
		const FRDGPass* Previous;
	};
}
#endif
