#include "BufferVisualizationCapture.h"

#include "Image/ImageEncoder.h"
#include "Misc/FileHelper.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"

namespace Durin
{
	using EState = EBufferCaptureState;

	FBufferVisualizationCapture::FBufferVisualizationCapture(FBufferCaptureRequest InRequest)
		: Request(std::move(InRequest))
	{
		if (Request.Targets.empty() || Request.Targets.size() > 64)
			Fail("Select between 1 and 64 buffers.");
		else if (Request.Output != EBufferCaptureOutput::Pipe && Request.Directory.empty())
			Fail("Missing output directory.");
	}

	void FBufferVisualizationCapture::Cancel()
	{
		std::lock_guard Lock(Mutex);
		if (State == EState::Complete || State == EState::Failed) return;
		State = EState::Canceled;
	}

	void FBufferVisualizationCapture::Fail(std::string Error)
	{
		std::lock_guard Lock(Mutex);
		if (State != EState::Requested && State != EState::Processing) return;
		Result.Error = std::move(Error);
		State = EState::Failed;
	}

	void FBufferVisualizationCapture::Begin(FBufferCaptureResult Metadata)
	{
		std::lock_guard Lock(Mutex);
		if (State != EState::Requested) return;
		Result = std::move(Metadata);
		Remaining = Result.Images.size();
		State = EState::Processing;
	}

	void FBufferVisualizationCapture::Receive(std::vector<size_t> Slots, FByteBuffer Pixels)
	{
		if (State != EState::Processing) return;
		if (Slots.empty() || std::ranges::any_of(Slots, [&](size_t I) { return I >= Result.Images.size(); }))
			return Fail("Invalid capture output slot.");
		const auto Expected = size_t(Result.Width) * Result.Height * (Request.Output == EBufferCaptureOutput::PNG ? 4 : 16);
		if (!Expected || Pixels.size() != Expected) return Fail("GPU readback failed.");
		auto Work = [Self = shared_from_this(), Slots = std::move(Slots), Pixels = std::move(Pixels)]() mutable {
			Self->Deliver(std::move(Slots), std::move(Pixels));
		};
		if (IsTaskSchedulerRunning()) (void)Tasks::Launch("BufferVisualization.Export", std::move(Work));
		else Work();
	}

	// Each canonical material delivers once. Duplicate slots share readback and encoding.
	void FBufferVisualizationCapture::Deliver(std::vector<size_t> Slots, FByteBuffer Pixels)
	{
		if (State != EState::Processing) return;
		FByteBuffer Encoded;
		const bool PNG = Request.Output == EBufferCaptureOutput::PNG;
		if (Request.Output != EBufferCaptureOutput::Pipe)
		{
			const auto Encode = PNG ? Image::EncodeRgba8Png(Pixels, Result.Width, Result.Height, Encoded)
				: Image::EncodeRgba32fPfm(Pixels, Result.Width, Result.Height, Encoded);
			if (!Encode) return Fail("Buffer encoding failed.");
		}
		for (size_t I : Slots)
		{
			auto& Image = Result.Images[I];
			std::filesystem::path File;
			if (Request.Output != EBufferCaptureOutput::Pipe)
			{
				std::string Name(Image.Name.ToString());
				for (auto& C : Name)
					if (!std::isalnum(static_cast<unsigned char>(C))) C = '_';
				Name.resize(std::min<size_t>(Name.size(), 80));
				for (uint32 Attempt = 0; Attempt < 1024 && State == EState::Processing; ++Attempt)
				{
					const auto Path = Request.Directory / std::format("F{}_V{}_{}_{}_{}.{}",
						Result.Frame, Result.ViewIndex, I, Name, Attempt, PNG ? "png" : "pfm");
					if (FFileHelper::SaveArrayToNewFile(Encoded, Path))
					{
						File = Path;
						break;
					}
					std::error_code Error;
					if (!std::filesystem::exists(Path, Error)) break;
				}
				if (File.empty()) return Fail("Could not write " + Name + " to " + Request.Directory.string());
			}
			FByteBuffer Output;
			if (Request.Output == EBufferCaptureOutput::Pipe)
				Output = I == Slots.back() ? std::move(Pixels) : Pixels;
			std::lock_guard Lock(Mutex);
			if (State != EState::Processing) return;
			Image.File = std::move(File);
			Image.Pixels = std::move(Output);
			if (--Remaining == 0) State = EState::Complete;
		}
	}
}
