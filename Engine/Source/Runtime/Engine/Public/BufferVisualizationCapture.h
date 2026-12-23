#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "Misc/Name.h"
#include "Math/DurinMath.h"

namespace Durin
{
	enum class EBufferCaptureOutput : uint8 { Pipe, PNG, LinearPFM };
	enum class EBufferCaptureState : uint8 { Requested, Processing, Complete, Failed, Canceled };

	// One request belongs to one view. Pixels are relative to the fitted scene rectangle.
	struct FBufferCaptureRequest
	{
		std::vector<FName> Targets;
		EBufferCaptureOutput Output = EBufferCaptureOutput::Pipe;
		std::filesystem::path Directory;
		std::optional<FIntPoint> Pixel;
	};

	struct FBufferCaptureImage
	{
		FName Name;
		std::filesystem::path File;
		FByteBuffer Pixels; // Pipe only. Top-down, tightly packed RGBA32F before display mapping.
	};

	struct FBufferCaptureResult
	{
		uint64 Frame = 0;
		uint32 ViewIndex = 0;
		uint32 Width = 0, Height = 0;
		std::vector<FBufferCaptureImage> Images;
		std::string Error;
	};

	class FBufferVisualizationCapture final : public std::enable_shared_from_this<FBufferVisualizationCapture>
	{
	public:
		ENGINE_API explicit FBufferVisualizationCapture(FBufferCaptureRequest InRequest);
		const FBufferCaptureRequest Request;
		auto GetState() const { return State.load(); }
		// Access results only after Complete or Failed. GetState never drives transfers.
		auto GetResult() const -> const FBufferCaptureResult& { return Result; }
		ENGINE_API void Cancel();
		ENGINE_API void Fail(std::string Error);
		ENGINE_API void Begin(FBufferCaptureResult Metadata);
		ENGINE_API void Receive(std::vector<size_t> Slots, FByteBuffer Pixels);

	private:
		void Deliver(std::vector<size_t> Slots, FByteBuffer Pixels);
		std::mutex Mutex;
		std::atomic<EBufferCaptureState> State{EBufferCaptureState::Requested};
		size_t Remaining = 0;
		FBufferCaptureResult Result;
	};
}
