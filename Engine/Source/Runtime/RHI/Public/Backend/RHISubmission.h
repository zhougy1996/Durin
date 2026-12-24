#pragma once

#include "CoreMinimal.h"
#include "RHIAPI.h"
#include "Tasks/Task.h"
#include <exception>

namespace Durin
{
	// The backend resolves this once, after accepting a sealed prefix or
	// rejecting it. Only the RHI owner consumes the result, after Ready.
	struct FRHISubmissionAcceptance
	{
		Tasks::FTaskEvent Ready{"RHI.DriverAcceptance"};
		std::exception_ptr Failure;

		void Resolve(std::exception_ptr Error = {})
		{
			Failure = std::move(Error);
			Ready.Trigger();
		}
	};

	// A threaded executor may continue replay after handing off native work.
	// Its CPU fence still covers driver acceptance, independently of GPU retirement.
	class IRHISubmissionDrain
	{
	public:
		virtual void DrainSubmissions() = 0;
		// Returning a ticket allows later replay before ordered retirement.
		// A synchronous backend preserves the original close dependency.
		virtual auto SealSubmissions() -> std::shared_ptr<FRHISubmissionAcceptance>
		{
			DrainSubmissions();
			return {};
		}
	protected:
		~IRHISubmissionDrain() = default;
	};

	// The owner must outlive the current executor submission. A false return
	// requires the caller to join its native work before returning.
	RHI_API auto RHIRegisterSubmissionDrain(IRHISubmissionDrain& Owner) -> bool;
}
