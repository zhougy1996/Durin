#pragma once

#include "CoreMinimal.h"
#include "RHIAPI.h"

namespace Durin
{
	// A threaded executor may continue replay after handing off native work.
	// Its CPU fence still covers driver acceptance, independently of GPU retirement.
	class IRHISubmissionDrain
	{
	public:
		virtual void DrainSubmissions() = 0;
	protected:
		~IRHISubmissionDrain() = default;
	};

	// The owner must outlive the current executor submission. A false return
	// requires the caller to join its native work before returning.
	RHI_API auto RHIRegisterSubmissionDrain(IRHISubmissionDrain& Owner) -> bool;
}
