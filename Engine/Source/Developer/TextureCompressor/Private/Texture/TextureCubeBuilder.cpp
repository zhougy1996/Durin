#include "Texture/TextureCubeBuilder.h"

#include "Math/Color.h"
#include "RHIResources.h"

namespace Durin::TextureCubeBuilder
{
	namespace
	{
		constexpr uint32 LDRChannelCount = 4;
		constexpr uint32 HDRChannelCount = 3;
		constexpr double Pi = 3.1415926535897932384626433832795;

		// Borrows either packed RGB floats or canonical RGBA32F bytes. Alpha is ignored.
		struct FReadOnlyHDRPanorama
		{
			FByteView Pixels;
			uint32 Width, Height, PixelStride;

			auto GetChannel(size_t Pixel, uint32 Channel) const -> float
			{
				float Value;
				std::memcpy(&Value, Pixels.data() + (Pixel * PixelStride + Channel) * sizeof(float), sizeof(float));
				return Value;
			}

			template <typename Predicate>
			auto AnyRGBChannel(Predicate&& Test) const -> bool
			{
				for (size_t Pixel = 0; Pixel < Pixels.size() / (PixelStride * sizeof(float)); ++Pixel)
					for (uint32 Channel = 0; Channel < HDRChannelCount; ++Channel)
						if (Test(GetChannel(Pixel, Channel))) return true;
				return false;
			}
		};

		auto ReadHDRPanorama(const FTextureCubePanoramaFloatImage& Panorama) -> FReadOnlyHDRPanorama
		{
			return {std::as_bytes(std::span(Panorama.Pixels)), Panorama.Width, Panorama.Height, HDRChannelCount};
		}

		struct FBilinearSample
		{
			std::array<size_t, 4> PixelIndices;
			std::array<double, 4> Weights;
		};

		auto WrapCoordinate(int64 Coordinate, uint32 Extent) -> uint32
		{
			const int64 SignedExtent = static_cast<int64>(Extent);
			const int64 Result = Coordinate % SignedExtent;
			return static_cast<uint32>(Result < 0 ? Result + SignedExtent : Result);
		}

		auto MakeBilinearSample(const FVector3& Direction, uint32 Width, uint32 Height) -> FBilinearSample
		{
			double U = 0.5 + std::atan2(Direction.y, Direction.x) / (2.0 * Pi);
			U -= std::floor(U);
			const double V = std::clamp(0.5 - std::asin(std::clamp(Direction.z, -1.0, 1.0)) / Pi, 0.0, 1.0);
			const double SourceX = U * Width - 0.5;
			const double SourceY = V * Height - 0.5;
			const int64 X0 = static_cast<int64>(std::floor(SourceX));
			const int64 Y0 = static_cast<int64>(std::floor(SourceY));
			const double FractionX = SourceX - std::floor(SourceX);
			const double FractionY = SourceY - std::floor(SourceY);
			const uint32 WrappedX0 = WrapCoordinate(X0, Width);
			const uint32 WrappedX1 = WrapCoordinate(X0 + 1, Width);
			const uint32 ClampedY0 = static_cast<uint32>(std::clamp<int64>(Y0, 0, Height - 1));
			const uint32 ClampedY1 = static_cast<uint32>(std::clamp<int64>(Y0 + 1, 0, Height - 1));
			return {
				.PixelIndices = {
					static_cast<size_t>(ClampedY0) * Width + WrappedX0,
					static_cast<size_t>(ClampedY0) * Width + WrappedX1,
					static_cast<size_t>(ClampedY1) * Width + WrappedX0,
					static_cast<size_t>(ClampedY1) * Width + WrappedX1,
				},
				.Weights = {
					(1.0 - FractionX) * (1.0 - FractionY),
					FractionX * (1.0 - FractionY),
					(1.0 - FractionX) * FractionY,
					FractionX * FractionY,
				},
			};
		}

		auto FilmicToneMap(double Value) -> double
		{
			const double Numerator = Value * (2.51 * Value + 0.03);
			const double Denominator = Value * (2.43 * Value + 0.59) + 0.14;
			return std::clamp(Numerator / Denominator, 0.0, 1.0);
		}

		auto ValidateLDRPanorama(FByteView Pixels, uint32 Width, uint32 Height) -> std::expected<void, FTextureCompressorDiagnostic>
		{
			const uint64 PixelCount = static_cast<uint64>(Width) * Height;
			if (PixelCount > std::numeric_limits<size_t>::max() / LDRChannelCount
				|| Pixels.size() != static_cast<size_t>(PixelCount) * LDRChannelCount)
			{
				return std::unexpected(FTextureCompressorDiagnostic{"LDR panorama pixel storage does not match its dimensions.", ETextureCubeValidationError::PixelStorage});
			}
			return {};
		}

		auto ValidateHDRPanorama(const FReadOnlyHDRPanorama& Panorama) -> std::expected<void, FTextureCompressorDiagnostic>
		{
			const uint64 PixelCount = static_cast<uint64>(Panorama.Width) * Panorama.Height;
			if (PixelCount > std::numeric_limits<size_t>::max() / Panorama.PixelStride
				|| Panorama.Pixels.size() / sizeof(float) != static_cast<size_t>(PixelCount) * Panorama.PixelStride)
			{
				return std::unexpected(FTextureCompressorDiagnostic{"HDR panorama pixel storage does not match its dimensions.", ETextureCubeValidationError::PixelStorage});
			}
			if (Panorama.AnyRGBChannel([](float Value) { return !std::isfinite(Value) || Value < 0.0f; }))
			{
				return std::unexpected(FTextureCompressorDiagnostic{"HDR panorama contains a negative or nonfinite channel.", ETextureCubeValidationError::InvalidRadiance});
			}
			return {};
		}

		auto ValidateHDRTextureCubePanorama(const FReadOnlyHDRPanorama& Panorama,
			const FTextureCubePanoramaBuildSettings& Settings) -> std::expected<void, FTextureCompressorDiagnostic>
		{
			uint32 Dimension = 0;
			if (Settings.Output != ETextureCubeOutput::HDR)
				return std::unexpected(FTextureCompressorDiagnostic{"HDR cube output is required.", ETextureCubeValidationError::OutputMode});
			if (auto Result = ValidateEquirectangularTextureCubeProjection(Panorama.Width, Panorama.Height,
				{Settings.FaceDimension, Settings.ExposureEV}, true, Dimension); !Result) return Result;
			if (auto Result = ValidateHDRPanorama(Panorama); !Result) return Result;
			if (Dimension > 512)
			{
				return std::unexpected(FTextureCompressorDiagnostic{"HDR cube output is limited to 512 pixels per face.", ETextureCubeValidationError::FaceDimensionLimit});
			}
			const double Exposure = std::exp2(static_cast<double>(Settings.ExposureEV));
			if (Panorama.AnyRGBChannel([Exposure](float Value) {
				return static_cast<double>(Value) * Exposure > 16384.0;
			}))
			{
				return std::unexpected(FTextureCompressorDiagnostic{"Exposed HDR radiance exceeds the 16384 lighting limit.", ETextureCubeValidationError::RadianceLimit});
			}
			return {};
		}

		template <typename PixelWriter>
		auto ProjectPanorama(uint32 Width, uint32 Height, uint32 FaceDimension,
			const std::function<bool()>& ShouldCancel, PixelWriter&& WritePixel)
			-> std::expected<FTextureCubeFaceImages, FTextureCompressorDiagnostic>
		{
			FTextureCubeFaceImages Projected;
			for (uint32 FaceIndex = 0; FaceIndex < TextureCubeFaceCount; ++FaceIndex)
			{
				FByteBuffer Pixels(static_cast<size_t>(FaceDimension) * FaceDimension * LDRChannelCount);
				for (uint32 Y = 0; Y < FaceDimension; ++Y)
				{
					if (ShouldCancel && ShouldCancel())
						return std::unexpected(FTextureCompressorDiagnostic{"Texture build cancelled."});
					for (uint32 X = 0; X < FaceDimension; ++X)
					{
						FVector3 Direction{};
						if (!ResolveTextureCubeFacePixelDirection(
							static_cast<ETextureCubeFace>(FaceIndex), X, Y, FaceDimension, Direction))
						{
							return std::unexpected(FTextureCompressorDiagnostic{"Unable to resolve a projected cube pixel direction."});
						}
						const FBilinearSample Sample = MakeBilinearSample(Direction, Width, Height);
						const size_t Destination = (static_cast<size_t>(Y) * FaceDimension + X) * LDRChannelCount;
						if (auto Result = WritePixel(Sample, Pixels.data() + Destination); !Result)
							return std::unexpected(std::move(Result.error()));
						if (Pixels[Destination + 3] != std::byte{255})
							Projected.TransparencyMask |= static_cast<uint8>(1u << FaceIndex);
					}
				}
				auto ImageResult = Image::FImage::TryCreate({.Width = FaceDimension, .Height = FaceDimension,
					.Format = Image::ERawImageFormat::RGBA8}, std::move(Pixels));
				if (!ImageResult)
				{
					return std::unexpected(FTextureCompressorDiagnostic{ImageResult.error().ToString()});
				}
				Projected.Faces[FaceIndex] = std::move(*ImageResult);
			}
			Projected.SourceChannelCount = LDRChannelCount;
			return Projected;
		}

	} // namespace

	auto ValidatePanorama(const FTextureCubePanoramaBuildInput& Input) -> std::string
	{
		const auto& Settings = Input.Settings;
		const auto* Float = std::get_if<FTextureCubePanoramaFloatImage>(&Input.Image);
		if (Settings.Output == ETextureCubeOutput::HDR)
		{
			if (!Float) return "HDR cube output requires a linear float panorama.";
			auto Valid = ValidateHDRTextureCubePanorama(ReadHDRPanorama(*Float), Settings);
			return Valid ? std::string{} : std::move(Valid.error().Diagnostic);
		}
		if (Settings.Output != ETextureCubeOutput::LDR) return "TextureCube output range is invalid.";
		return std::visit([&](const auto& Image) -> std::string {
			uint32 Dimension = 0;
			if (auto Valid = ValidateEquirectangularTextureCubeProjection(Image.Width, Image.Height,
				{Settings.FaceDimension, Settings.ExposureEV}, Float != nullptr, Dimension); !Valid)
				return std::move(Valid.error().Diagnostic);
			if constexpr (std::is_same_v<std::decay_t<decltype(Image)>, FTextureCubePanoramaFloatImage>)
			{
				if (auto Valid = ValidateHDRPanorama(ReadHDRPanorama(Image)); !Valid)
					return std::move(Valid.error().Diagnostic);
			}
			else if (auto Valid = ValidateLDRPanorama(Image.Pixels, Image.Width, Image.Height); !Valid)
				return std::move(Valid.error().Diagnostic);
			return {};
		}, Input.Image);
	}

	auto BuildHDRTextureCube(const Image::FImage& Panorama,
		const FTextureCubePanoramaBuildSettings& Settings, std::function<bool()> ShouldCancel) -> std::expected<FTextureCubePlatformData, std::string>
	{
		if (ShouldCancel && ShouldCancel()) return std::unexpected("Texture build cancelled.");
		if (!Panorama.IsValid() || Panorama.GetInfo().Format != Image::ERawImageFormat::RGBA32F
			|| Panorama.GetInfo().GammaSpace != Image::EImageGammaSpace::Linear
			|| Panorama.GetInfo().Depth != 1 || Panorama.GetInfo().SliceCount != 1)
		{
			return std::unexpected(std::string("HDR cube requires a single linear RGBA32F panorama."));
		}
		const FReadOnlyHDRPanorama Input{Panorama.GetPixels(), Panorama.GetInfo().Width,
			Panorama.GetInfo().Height, LDRChannelCount};
		if (auto Result = ValidateHDRTextureCubePanorama(Input, Settings); !Result)
		{
			return std::unexpected(std::move(Result.error().Diagnostic));
		}
		const uint32 BaseDimension = Settings.FaceDimension == 0
			? std::max(Input.Width / 4, 1u) : Settings.FaceDimension;
		const double Exposure = std::exp2(static_cast<double>(Settings.ExposureEV));
		FTextureCubePlatformData Candidate;
		Candidate.PixelFormat = EPixelFormat::RGBA32_FLOAT;
		for (uint32 Face = 0; Face < TextureCubeFaceCount; ++Face)
		{
			auto& Output = Candidate.Faces[Face];
			Output.PixelFormat = Candidate.PixelFormat;
			for (uint32 Dimension = BaseDimension;; Dimension = std::max(Dimension / 2, 1u))
			{
				if (ShouldCancel && ShouldCancel()) return std::unexpected("Texture build cancelled.");
				FTexture2DMipData Mip;
				Mip.Width = Mip.Height = Dimension;
				Mip.RowPitch = Dimension * 16;
				FByteBuffer Pixels(static_cast<size_t>(Mip.RowPitch) * Dimension);
				// Integrate each angular footprint against the original panorama. The
				// cube Jacobian avoids overweighting face corners in ordinary mips.
				const uint32 Grid = Dimension == BaseDimension ? 1u : 8u;
				for (uint32 Y = 0; Y < Dimension; ++Y)
					for (uint32 X = 0; X < Dimension; ++X)
					{
						if (X == 0 && ShouldCancel && ShouldCancel()) return std::unexpected("Texture build cancelled.");
						std::array<double, 3> Sum{};
						double Weight = 0;
						for (uint32 SY = 0; SY < Grid; ++SY)
							for (uint32 SX = 0; SX < Grid; ++SX)
							{
								FVector3 Direction;
								if (!ResolveTextureCubeFacePixelDirection(static_cast<ETextureCubeFace>(Face),
									X * Grid + SX, Y * Grid + SY, Dimension * Grid, Direction)) return std::unexpected(std::string("HDR cube projection failed."));
								const double A = 2.0 * (X + (SX + 0.5) / Grid) / Dimension - 1.0;
								const double B = 2.0 * (Y + (SY + 0.5) / Grid) / Dimension - 1.0;
								const double W = std::pow(1.0 + A * A + B * B, -1.5);
								const auto Sample = MakeBilinearSample(Direction, Input.Width, Input.Height);
								for (uint32 Channel = 0; Channel < 3; ++Channel)
									for (uint32 Tap = 0; Tap < 4; ++Tap)
										Sum[Channel] += W * Sample.Weights[Tap]
											* Input.GetChannel(Sample.PixelIndices[Tap], Channel);
								Weight += W;
							}
						const std::array<float, 4> Pixel{static_cast<float>(Sum[0] / Weight * Exposure),
							static_cast<float>(Sum[1] / Weight * Exposure),
							static_cast<float>(Sum[2] / Weight * Exposure), 1.0f};
						std::memcpy(Pixels.data() + static_cast<size_t>(Y) * Mip.RowPitch + X * 16,
							Pixel.data(), 16);
					}
				Mip.Pixels = FSharedByteBuffer::Take(std::move(Pixels));
				Output.Mips.push_back(std::move(Mip));
				if (Dimension == 1) break;
			}
		}
		if (!Candidate.IsValid()) return std::unexpected(std::string("HDR cube platform data is invalid."));
		return Candidate;
	}

	auto ValidateEquirectangularTextureCubeProjection(uint32 Width, uint32 Height,
		const FEquirectangularTextureCubeProjectionSettings& Settings, bool bHDR,
		uint32& OutFaceDimension) -> std::expected<void, FTextureCompressorDiagnostic>
	{
		OutFaceDimension = 0;
		if (Width == 0 || Height == 0)
		{
			return std::unexpected(FTextureCompressorDiagnostic{"Equirectangular panorama dimensions must be nonzero.", ETextureCubeValidationError::EmptyDimensions});
		}
		if (static_cast<uint64>(Height) * 2 != Width)
		{
			return std::unexpected(FTextureCompressorDiagnostic{std::format("Equirectangular panorama must have an exact 2:1 aspect ratio, but is {}x{}.", Width, Height), ETextureCubeValidationError::AspectRatio});
		}
		if (Width > MaximumTextureCubePanoramaDimension || Height > MaximumTextureCubePanoramaDimension)
		{
			return std::unexpected(FTextureCompressorDiagnostic{std::format("Equirectangular panorama dimensions exceed the {} pixel limit.", MaximumTextureCubePanoramaDimension), ETextureCubeValidationError::DimensionLimit});
		}
		const uint64 PixelCount = static_cast<uint64>(Width) * Height;
		if (PixelCount > MaximumTextureCubePanoramaPixels)
		{
			return std::unexpected(FTextureCompressorDiagnostic{"Equirectangular panorama decoded pixels exceed the 33554432 pixel limit.", ETextureCubeValidationError::PixelLimit});
		}
		if (!std::isfinite(Settings.ExposureEV)
			|| Settings.ExposureEV < MinimumTextureCubePanoramaExposureEV
			|| Settings.ExposureEV > MaximumTextureCubePanoramaExposureEV)
		{
			return std::unexpected(FTextureCompressorDiagnostic{"Panorama exposure must be finite and between -16 and 16 EV.", ETextureCubeValidationError::Exposure});
		}
		if (!bHDR && Settings.ExposureEV != 0.0f)
		{
			return std::unexpected(FTextureCompressorDiagnostic{"Exposure is available only for Radiance HDR panoramas.", ETextureCubeValidationError::LDRExposure});
		}

		const uint32 FaceDimension = Settings.FaceDimension == 0
			? std::max(Width / 4, 1u)
			: Settings.FaceDimension;
		if (FaceDimension > MaximumProjectedTextureCubeFaceDimension)
		{
			return std::unexpected(FTextureCompressorDiagnostic{std::format("Projected cube face dimension must be between 1 and {}.",
				MaximumProjectedTextureCubeFaceDimension), ETextureCubeValidationError::FaceDimensionLimit});
		}
		const uint64 ProjectedBytes = static_cast<uint64>(TextureCubeFaceCount) * FaceDimension * FaceDimension * LDRChannelCount;
		if (ProjectedBytes > std::numeric_limits<size_t>::max())
		{
			return std::unexpected(FTextureCompressorDiagnostic{"Projected cube byte count exceeds the addressable allocation limit.", ETextureCubeValidationError::AllocationLimit});
		}
		OutFaceDimension = FaceDimension;
		return {};
	}

	static auto ProjectRGBA8(FByteView Pixels, uint32 Width, uint32 Height,
		const FEquirectangularTextureCubeProjectionSettings& Settings, const std::function<bool()>& ShouldCancel)
		-> std::expected<FTextureCubeFaceImages, FTextureCompressorDiagnostic>
	{
		uint32 FaceDimension = 0;
		if (auto Result = ValidateEquirectangularTextureCubeProjection(
			Width, Height, Settings, false, FaceDimension); !Result) return std::unexpected(std::move(Result.error()));
		if (auto Result = ValidateLDRPanorama(Pixels, Width, Height); !Result) return std::unexpected(std::move(Result.error()));

		return ProjectPanorama(Width, Height, FaceDimension, ShouldCancel,
			[&](const FBilinearSample& Sample, std::byte* Destination) -> std::expected<void, FTextureCompressorDiagnostic> {
				for (uint32 Channel = 0; Channel < LDRChannelCount; ++Channel)
				{
					double Value = 0.0;
					for (uint32 Tap = 0; Tap < 4; ++Tap)
					{
						const uint8 Encoded = std::to_integer<uint8>(
							Pixels[Sample.PixelIndices[Tap] * LDRChannelCount + Channel]);
						Value += Sample.Weights[Tap] * (Channel < 3
							? ColorConvert::SRGB8ToLinear(Encoded)
							: static_cast<double>(Encoded) / 255.0);
					}
					Destination[Channel] = static_cast<std::byte>(
						Channel < 3 ? ColorConvert::LinearToSRGB8(Value) : ColorConvert::QuantizeUNorm8(Value));
				}
				return {};
			});
	}

	static auto ProjectFloat(const FReadOnlyHDRPanorama& Panorama,
		const FEquirectangularTextureCubeProjectionSettings& Settings, const std::function<bool()>& ShouldCancel)
		-> std::expected<FTextureCubeFaceImages, FTextureCompressorDiagnostic>
	{
		const auto Width = Panorama.Width;
		const auto Height = Panorama.Height;
		uint32 FaceDimension = 0;
		if (auto Result = ValidateEquirectangularTextureCubeProjection(
			Width, Height, Settings, true, FaceDimension); !Result) return std::unexpected(std::move(Result.error()));
		if (auto Result = ValidateHDRPanorama(Panorama); !Result) return std::unexpected(std::move(Result.error()));
		const double Exposure = std::exp2(static_cast<double>(Settings.ExposureEV));

		return ProjectPanorama(Width, Height, FaceDimension, ShouldCancel,
			[&](const FBilinearSample& Sample, std::byte* Destination) -> std::expected<void, FTextureCompressorDiagnostic> {
				for (uint32 Channel = 0; Channel < HDRChannelCount; ++Channel)
				{
					double Linear = 0.0;
					for (uint32 Tap = 0; Tap < 4; ++Tap)
						Linear += Sample.Weights[Tap] * Panorama.GetChannel(Sample.PixelIndices[Tap], Channel);
					const double Exposed = Linear * Exposure;
					if (!std::isfinite(Exposed))
					{
						return std::unexpected(FTextureCompressorDiagnostic{"HDR panorama exposure produced a nonfinite channel."});
					}
					Destination[Channel] = static_cast<std::byte>(
						ColorConvert::LinearToSRGB8(FilmicToneMap(Exposed)));
				}
				Destination[3] = static_cast<std::byte>(255);
				return {};
			});
	}

	auto ProjectPanoramaToLDR(const Image::FImage& Panorama, const FTextureCubePanoramaBuildSettings& Settings,
		const std::function<bool()>& ShouldCancel) -> std::expected<FTextureCubeFaceImages, FTextureCompressorDiagnostic>
	{
		const auto& Info = Panorama.GetInfo();
		const FEquirectangularTextureCubeProjectionSettings Projection{Settings.FaceDimension, Settings.ExposureEV};
		if (Panorama.IsValid() && Info.Depth == 1 && Info.SliceCount == 1)
		{
			if (Info.Format == Image::ERawImageFormat::RGBA8 && Info.GammaSpace == Image::EImageGammaSpace::SRGB)
				return ProjectRGBA8(Panorama.GetPixels(), Info.Width, Info.Height, Projection, ShouldCancel);
			if (Info.Format == Image::ERawImageFormat::RGBA32F && Info.GammaSpace == Image::EImageGammaSpace::Linear)
				return ProjectFloat({Panorama.GetPixels(), Info.Width, Info.Height, 4}, Projection, ShouldCancel);
		}
		return std::unexpected(FTextureCompressorDiagnostic{"Unsupported panorama source format."});
	}

	auto ProjectEquirectangularTextureCube(const FTextureCubePanoramaImage& Panorama,
		const FEquirectangularTextureCubeProjectionSettings& Settings,
		FTextureCubeFaceImages& OutSourceData) -> std::expected<void, FTextureCompressorDiagnostic>
	{
		OutSourceData = {};
		auto Projected = ProjectRGBA8(Panorama.Pixels, Panorama.Width, Panorama.Height, Settings, {});
		if (!Projected) return std::unexpected(std::move(Projected.error()));
		OutSourceData = std::move(*Projected);
		return {};
	}

	auto ProjectEquirectangularTextureCube(const FTextureCubePanoramaFloatImage& Panorama,
		const FEquirectangularTextureCubeProjectionSettings& Settings,
		FTextureCubeFaceImages& OutSourceData) -> std::expected<void, FTextureCompressorDiagnostic>
	{
		OutSourceData = {};
		auto Projected = ProjectFloat(ReadHDRPanorama(Panorama), Settings, {});
		if (!Projected) return std::unexpected(std::move(Projected.error()));
		OutSourceData = std::move(*Projected);
		return {};
	}
}
