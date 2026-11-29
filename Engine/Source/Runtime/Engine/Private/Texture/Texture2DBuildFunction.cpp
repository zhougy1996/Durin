#include "TextureDerivedDataBuild.h"
#include "Serialization/BinaryFormat.h"
#if DURIN_WITH_EDITOR
#include "Texture/ITextureCompressorModule.h"
#include "Texture/TextureDerivedData.h"
#include "TextureDerivedDataKey.h"
#include "Texture2DSharedOutput.h"

namespace Durin::TexturePrivate
{
	using namespace DerivedData;
	namespace
	{

		auto Identity(const FTextureSource& Source) -> FBuildInputReference
		{ return {"Source", Source.GetIdentity(), "TextureSource", TextureSourceSchemaVersion, "Texture2D.RGBA8", 1}; }

		auto ReadSettings(const FBuildContext& Context) -> std::expected<FTexture2DBuildInput, std::string>
		{
			const auto* Usage = Context.FindConstant<uint64>("Usage");
			const auto* Quality = Context.FindConstant<uint64>("Quality");
			const auto* Alpha = Context.FindConstant<uint64>("AlphaMode");
			const auto* Resolution = Context.FindConstant<uint64>("MaximumResolution");
			const auto* Threshold = Context.FindConstant<float>("AlphaThreshold");
			const auto* SRGB = Context.FindConstant<bool>("SRGB");
			const auto* Platform = Context.FindConstant<uint64>("TargetPlatform");
			const auto* Profile = Context.FindConstant<uint64>("TargetProfile");
			if (!Usage || !Quality || !Alpha || !Resolution
				|| !Threshold || !SRGB || !Platform || !Profile || *Usage > 255 || *Quality > 255
				|| *Alpha > 255 || *Resolution > UINT32_MAX)
				return std::unexpected("Texture2D constants are invalid.");
			if ((*Platform != static_cast<uint64>(ECookTargetPlatform::Win64)
					&& *Platform != static_cast<uint64>(ECookTargetPlatform::MacOS))
				|| *Profile != static_cast<uint64>(ECookTargetProfile::Game))
				return std::unexpected("Texture2D target is unsupported.");
			FTexture2DBuildInput Input{.Settings = {.Usage = static_cast<ETextureUsage>(*Usage),
				.CompressionQuality = static_cast<ETextureCompressionQuality>(*Quality),
				.AlphaMipMode = static_cast<ETextureAlphaMipMode>(*Alpha), .AlphaCoverageThreshold = *Threshold,
				.MaxResolution = static_cast<uint32>(*Resolution), .bSRGB = *SRGB},
				.TargetPlatform = static_cast<ECookTargetPlatform>(*Platform), .TargetProfile = static_cast<ECookTargetProfile>(*Profile)};
			if (auto Valid = ValidateTexture2DBuildSettings(Input.Settings); !Valid)
				return std::unexpected(FormatTexture2DInputError(Valid.error()));
			return Input;
		}

		class FTexture2DResolver final : public IBuildInputResolver
		{
		public:
			explicit FTexture2DResolver(const FTextureSource& Source) : Source(Source.CopyTornOff()) {}
			auto ResolveInputMeta(const FBuildDefinition& Definition, IRequestOwner& Owner, FOnBuildInputMetaResolved&& OnResolved) const -> void override
			{
				const auto Sources = Definition.GetSources();
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				if (Sources.size() != 1 || Sources[0].Name != "Source" || Sources[0].Source != "CapturedSource"
					|| !ValidateTexture2DBuildSource(Source) || Source.GetIdentity().IsZero())
					return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				return OnResolved({std::vector{Identity(Source)}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
			}
			auto ResolveInputData(const FBuildAction& Action, IRequestOwner& Owner, FOnBuildInputDataResolved&& OnResolved) const -> void override
			{
				const auto Inputs = Action.GetInputs();
				if (Owner.IsCanceled()) return OnResolved({{}, EStatus::Canceled});
				if (Inputs.size() != 1 || Inputs[0] != Identity(Source))
					return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				// GetMipData verifies the decoded payload hash against captured semantic metadata.
				const auto Mips = Source.GetMipData();
				if (!Mips.IsValid()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				const auto Count = Source.GetLayers()[0].NumMips;
				FBinaryWriter Metadata({.MaximumTotalBytes = 4 + MaximumTextureMipCount * 12});
				Metadata.WriteU32(Count);
				FBuildInput Result{.Identity = Inputs[0]};
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					if (Owner.IsCanceled()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
					const auto Info = Mips.GetMipImage(0, 0, Index).GetInfo();
					Metadata.WriteU32(Info.Width); Metadata.WriteU32(Info.Height);
					Metadata.WriteU32(Info.GammaSpace == Image::EImageGammaSpace::SRGB ? 2 : Info.GammaSpace == Image::EImageGammaSpace::Linear ? 1 : 0);
					auto Pixels = Mips.GetMipData(0, 0, Index);
					if (Info.Format != Image::ERawImageFormat::RGBA8)
					{
						auto Expanded = Image::ConvertImage(Mips.GetMipImage(0, 0, Index), Image::ERawImageFormat::RGBA8, Info.GammaSpace);
						if (!Expanded) return OnResolved({{}, EStatus::Error});
						Pixels = Expanded->GetView().GetBuffer();
					}
					Result.Values.push_back({std::format("Mip/{}", Index), std::move(Pixels)});
				}
				if (Metadata.HasError()) return OnResolved({{}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Error});
				Result.Metadata = FSharedByteBuffer::Take(Metadata.TakeBytes());
				return OnResolved({std::vector<FBuildInput>{std::move(Result)}, Owner.IsCanceled() ? EStatus::Canceled : EStatus::Ok});
			}
		private:
			FTextureSource Source;
		};

		class FTexture2DFunction final : public IBuildFunction
		{
		public:
			auto GetName() const -> std::string_view override { return "Durin.Texture2D"; }
			auto GetVersion() const -> uint32 override { return Texture2DBuildFunctionVersion; }
			auto Configure(FBuildConfigContext& Context) const -> void override
			{ const auto D = GetTextureBuildDescriptor(ETextureBuildKind::Texture2D); Context.SetConstantsSchema(D.ConstantsSchema); Context.SetOutput(D.OutputType, D.OutputSchema); Context.SetCacheBucket(D.Bucket); }
			auto Build(FBuildContext& Context) const -> void override
			{
				auto Fail = [&](std::string Text) { Context.AddError(std::move(Text)); };
				auto* Module = ITextureCompressorModule::Get();
				if (!Module) return Context.FailExecution("The TextureCompressor module is unavailable.");
				const auto* BuilderVersion = Context.FindConstant<uint64>("BuilderVersion");
				if (!BuilderVersion || !*BuilderVersion || *BuilderVersion != Module->GetBuildVersion(ETextureBuildKind::Texture2D))
					return Context.FailExecution("Texture2D builder identity does not match the action.");
				auto Input = ReadSettings(Context); if (!Input) return Fail(std::move(Input.error()));
				const auto* Source = Context.FindInput("Source");
				if (!Source || Source->Identity.IdentityScheme != "TextureSource" || Source->Identity.IdentityVersion != TextureSourceSchemaVersion
					|| Source->Identity.Representation != "Texture2D.RGBA8" || Source->Identity.RepresentationVersion != 1) return Fail("Texture2D input representation is invalid.");
				FBinaryReader Reader(Source->Metadata.GetBytes(), {.MaximumTotalBytes = 4 + MaximumTextureMipCount * 12});
				uint32 Count = 0;
				if (!Reader.ReadU32(Count) || !Count || Count > MaximumTextureMipCount || Source->Values.size() != Count) return Fail("Texture2D input mip count is invalid.");
				std::vector<Image::FImage> Mips;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					Image::FImageInfo Info{.Format = Image::ERawImageFormat::RGBA8};
					uint32 Gamma = 0;
					if (!Reader.ReadU32(Info.Width) || !Reader.ReadU32(Info.Height) || !Reader.ReadU32(Gamma) || Gamma > 2)
						return Fail("Texture2D input mip descriptor is invalid.");
					Info.GammaSpace = Gamma == 2 ? Image::EImageGammaSpace::SRGB : Gamma == 1 ? Image::EImageGammaSpace::Linear : Image::EImageGammaSpace::Unknown;
					const auto Name = std::format("Mip/{}", Index);
					const auto Value = std::find_if(Source->Values.begin(), Source->Values.end(), [&](const FBuildInputValue& Value) { return Value.Name == Name; });
					if (Value == Source->Values.end()) return Fail("Texture2D input mip is missing.");
					auto Mip = Image::FImage::TryCreate(Info, Value->Data);
					if (!Mip) return Fail(Mip.error().ToString());
					Mips.push_back(std::move(*Mip));
				}
				if (!Reader.IsAtEnd()) return Fail("Texture2D input has trailing metadata.");
				if (auto Valid = ValidateTexture2DSourceMips(Mips); !Valid)
					return Fail(FormatTexture2DInputError(Valid.error()));
				Input->SourceMips = Mips;
				Input->ShouldCancel = [&Context] { return Context.IsCanceled(); };
				auto Built = Module->BuildTexture2D(*Input);
				if (Context.IsCanceled()) return;
				if (!Built) return Context.FailExecution(std::move(Built.error()));
				auto Output = MakeTexture2DSharedOutput(*Built,
					Input->TargetPlatform, Input->TargetProfile);
				if (!Output) return Context.FailExecution(std::move(Output.error()));
				for (const auto& Value : Output->GetValues()) Context.AddValue(Value.Id, Value.Value.GetData());
				for (const auto& Meta : Output->GetMetadata()) Context.AddMeta(Meta.Id, Meta.Object);
			}
		};
	}
	auto MakeTexture2DBuildFunction() -> std::shared_ptr<const IBuildFunction>
	{ return std::make_shared<FTexture2DFunction>(); }
	auto MakeTexture2DInputResolver(const FTextureSource& Source) -> std::shared_ptr<const IBuildInputResolver>
	{ return std::make_shared<FTexture2DResolver>(Source); }
	auto MakeTexture2DSessionDefinition(const FTexture2DBuildRequest& Request)
		-> std::expected<FBuildDefinition, FBuildDefinitionError>
	{
		auto* Module = ITextureCompressorModule::Get();
		if (!Module) return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidConstant, "BuilderVersion"});
		const auto& S = Request.Settings;
		return MakeTexture2DSessionDefinition(FTexture2DBuildKeyInput{
			.Usage = S.Usage, .bSRGB = ResolveTexture2DSRGB(S),
			.CompressionQuality = S.CompressionQuality, .AlphaMipMode = S.AlphaMipMode,
			.MaximumResolution = S.MaxResolution, .AlphaCoverageThreshold = S.AlphaCoverageThreshold,
			.BuilderVersion = Module->GetBuildVersion(ETextureBuildKind::Texture2D),
			.TargetPlatform = Request.TargetPlatform, .TargetProfile = Request.TargetProfile});
	}
	auto MakeTexture2DSessionDefinition(const FTexture2DBuildKeyInput& Input)
		-> std::expected<FBuildDefinition, FBuildDefinitionError>
	{
		if (!Input.BuilderVersion) return std::unexpected(FBuildDefinitionError{EBuildDefinitionError::InvalidConstant, "BuilderVersion"});
		FBuildDefinitionBuilder Builder("Durin.Texture2D");
		Builder.AddConstant("BuilderVersion", Input.BuilderVersion).AddConstant("Usage", uint64(Input.Usage)).AddConstant("SRGB", Input.bSRGB)
			.AddConstant("Quality", uint64(Input.CompressionQuality)).AddConstant("AlphaMode", uint64(Input.AlphaMipMode))
			.AddConstant("MaximumResolution", uint64(Input.MaximumResolution)).AddConstant("AlphaThreshold", Input.AlphaCoverageThreshold)
			.AddConstant("TargetPlatform", uint64(Input.TargetPlatform)).AddConstant("TargetProfile", uint64(Input.TargetProfile))
			.AddInput("Source", "CapturedSource");
		return std::move(Builder).Build();
	}
}
#endif
