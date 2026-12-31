#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "ShaderSharedOutput.h"
#include "ShaderBuildSession.h"
#include "Shader/ShaderCompiledOutput.h"
#include "Misc/StringConvert.h"
#include "Serialization/MemoryArchive.h"
#include "Serialization/CompactBinary.h"

namespace Durin::ShaderSharedOutput
{
	namespace
	{
		auto WriteDiagnostic(const FShaderCompilerError& Error) -> FCbObject
		{
			FCbWriter Writer;
			const std::pair<std::string_view, std::string_view> Fields[] = {
				{"Line", Error.ErrorLineString}, {"Marker", Error.HighlightedLineMarker},
				{"Message", Error.StrippedErrorMessage}, {"Path", Error.ErrorVirtualFilePath},
				{"Source", Error.HighlightedLine}};
			for (const auto& [Name, Text] : Fields)
			{
				const auto Value = Text.substr(0, ShaderBuildDiagnosticMaxBytes);
				if (!StringUtils::IsValidUtf8WithoutNulls(Value)) return {};
				Writer.AddString(Value, Name);
			}
			return Writer.SaveObject();
		}
	}
	auto SaveErrors(DerivedData::FBuildContext& Context, std::span<const FShaderCompilerError> Errors) -> void
	{
		for (size_t Index = 0; Index < std::min(Errors.size(), ShaderCompilerMaxDiagnostics); ++Index) {
			if (auto Object = WriteDiagnostic(Errors[Index]); Object.IsValid())
				Context.AddObservation(DerivedData::FValueId::FromName(std::format("ShaderError.{}", Index)), std::move(Object));
		}
		Context.FailExecution("Shader build failed.");
	}
	auto ReadErrors(const DerivedData::FBuildOutput& Output) -> std::vector<FShaderCompilerError>
	{
		std::vector<FShaderCompilerError> Errors;
		const bool FromMetadata = Output.GetObservations().empty();
		const auto& Diagnostics = FromMetadata ? Output.GetMetadata() : Output.GetObservations();
		for (size_t Index = 0; Index < ShaderCompilerMaxDiagnostics; ++Index) {
			const auto Found = std::ranges::find(Diagnostics, DerivedData::FValueId::FromName(std::format("ShaderError.{}", Index)), &DerivedData::FBuildOutputMeta::Id);
			if (Found == Diagnostics.end()) break;
			const auto Object = Found->Object.GetView();
			auto ReadText = [&](std::string_view Name) -> std::string_view
			{
				const auto Text = Object.Find(Name).AsString();
				if (FromMetadata && !StringUtils::IsValidUtf8WithoutNulls(Text)) return {};
				return Text;
			};
			FShaderCompilerError Error{std::string(ReadText("Message"))};
			Error.ErrorVirtualFilePath = ReadText("Path");
			Error.ErrorLineString = ReadText("Line");
			Error.HighlightedLine = ReadText("Source");
			Error.HighlightedLineMarker = ReadText("Marker");
			Errors.push_back(std::move(Error));
		}
		return Errors;
	}

	using namespace DerivedData;
	namespace
	{
		constexpr uint64 MaximumStringBytes = 32768;
		constexpr uint64 MaximumMetadataBytes = 4 + 8 + MaximumStringBytes + 4 * 4 + 16
			+ 32 * (2 * (8 + MaximumStringBytes) + 8 + 16 + 12);
		auto ValidRequest(const FShaderCompileOptions& Options) -> bool
		{
			if ((Options.Target != VulkanShaderTarget && !IsMetalShaderTarget(Options.Target))
				|| Options.VirtualShaderPath.size() > MaximumStringBytes
				|| Options.EntryPoints.empty() || Options.EntryPoints.size() > ShaderCompiledOutput::MaximumEntryPoints
				|| Options.Frequencies.size() != Options.EntryPoints.size()) return false;
			std::set<std::pair<std::string_view, uint32>> Unique;
			for (size_t Index = 0; Index < Options.EntryPoints.size(); ++Index)
			{
				const std::string_view Name = Options.EntryPoints[Index];
				if (Name.empty() || Name.size() > MaximumStringBytes || uint32(Options.Frequencies[Index]) > uint32(EShaderFrequency::RayMiss)
					|| !Unique.emplace(Name, uint32(Options.Frequencies[Index])).second) return false;
			}
			return true;
		}
		struct FEntry
		{
			std::string SourceName, BinaryName;
			EShaderFrequency Frequency;
			std::array<uint32, 3> ComputeThreadGroupSize{};
			FXxHash128 Hash;
			FSharedByteBuffer Code, Descriptor;
		};
		auto ValueId(uint32 Index, bool Descriptor) -> FValueId
		{ return FValueId::FromName("Durin.Shader.EntryValue").MakeIndexed(Index * 2 + uint32(Descriptor)); }
		auto ReadLayout(const FShaderCompileOptions& Options, const FBuildOutput& Output) -> std::expected<std::vector<FEntry>, std::string>
		{
			if (!ValidRequest(Options)) return std::unexpected(std::string("Shader payload request or output count is invalid."));
			const auto Metadata = GetBuildMetadataPayload(Output);
			if (Output.GetSchema() != "Shader.Output" || Output.GetSchemaVersion() != ShaderCompileOutputSchemaVersion
				|| Metadata.size() > MaximumMetadataBytes
				|| !Output.CheckLimits({.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes}))
				return std::unexpected(std::string("Shader payload header is incompatible or malformed."));
			FMemoryReader Reader(Metadata.GetBytes(), {.MaximumTotalBytes = MaximumMetadataBytes});
			uint32 Count = 0; std::string VirtualShaderPath; FShaderTargetIdentity Target;
			if (!Reader.ReadInteger<uint32>(Count) || !Reader.ReadString(VirtualShaderPath, MaximumStringBytes)
				|| !ShaderCompiledOutput::ReadTarget(Reader, Target) || Target != Options.Target
				|| VirtualShaderPath != Options.VirtualShaderPath
				|| Count != Options.EntryPoints.size() || Output.GetValues().size() != Count * 2)
				return std::unexpected(std::string("Shader payload header is incompatible or malformed."));
			std::vector<FEntry> Entries; Entries.reserve(Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
			FEntry Entry; uint32 Frequency = 0, Format = 0;
				if (!Reader.ReadString(Entry.SourceName, MaximumStringBytes) || !Reader.ReadString(Entry.BinaryName, MaximumStringBytes)
					|| !Reader.ReadInteger<uint32>(Frequency) || !Reader.ReadInteger<uint32>(Format)
					|| !Reader.ReadInteger<uint32>(Entry.ComputeThreadGroupSize[0])
					|| !Reader.ReadInteger<uint32>(Entry.ComputeThreadGroupSize[1])
					|| !Reader.ReadInteger<uint32>(Entry.ComputeThreadGroupSize[2])
					|| !Reader.ReadInteger<uint64>(Entry.Hash.HashLow) || !Reader.ReadInteger<uint64>(Entry.Hash.HashHigh)
					|| Entry.SourceName != Options.EntryPoints[Index] || Entry.BinaryName.empty()
					|| Frequency != uint32(Options.Frequencies[Index])
					|| Format != uint32(Target.OutputFormat))
					return std::unexpected(std::string("Shader payload entry identity is invalid."));
				Entry.Frequency = EShaderFrequency(Frequency);
				const auto* Code = Output.FindValue(ValueId(Index, false));
				const auto* Descriptor = Output.FindValue(ValueId(Index, true));
				if (!Code || !Descriptor) return std::unexpected(std::string("Shader payload entry identity is invalid."));
				if (Code->GetRawHash() != Entry.Hash)
					return std::unexpected(IsMetalShaderTarget(Target) ? std::string("Shader payload Metal code hash is invalid.") : std::string("Shader payload SPIR-V hash is invalid."));
				Entry.Code = Code->GetData(); Entry.Descriptor = Descriptor->GetData();
				Entries.push_back(std::move(Entry));
			}
			if (!Reader.IsAtEnd()) return std::unexpected(std::string("Shader payload contains trailing bytes."));
			return Entries;
		}
	}

	auto Write(FBuildContext& Context, const FShaderCompileOptions& Options, const FShaderCompilerResult& Product) -> void
	{
		if (!Product) return SaveErrors(Context, Product.Errors);
		const auto Fail = [&](std::string Message) {
			const FShaderCompilerError Error(std::move(Message));
			SaveErrors(Context, std::span(&Error, 1));
		};
		if (Context.IsCanceled()) return;
		if (!ValidRequest(Options) || Product.CompiledShaders.size() != Options.EntryPoints.size())
			return Fail("Shader payload request or output count is invalid.");
		// A canceled context may expose its current output. Finish encoding before publishing any entry.
		std::vector<FSharedByteBuffer> Descriptors;
		Descriptors.reserve(Product.CompiledShaders.size());
		uint64 DataBytes = 0;
		FByteBuffer MetadataStorage;
		FMemoryWriter Metadata(MetadataStorage, {.MaximumTotalBytes = MaximumMetadataBytes});
		Metadata.WriteInteger<uint32>(uint32(Product.CompiledShaders.size())); Metadata.WriteString(Options.VirtualShaderPath);
		ShaderCompiledOutput::WriteTarget(Metadata, Options.Target);
		for (size_t Index = 0; Index < Product.CompiledShaders.size(); ++Index)
		{
			if (Context.IsCanceled()) return;
			const auto& Shader = Product.CompiledShaders[Index].GetShaderCode();
			if (!Shader || Shader.GetTarget() != Options.Target
				|| Shader->SourceEntryPoint != Options.EntryPoints[Index] || Shader->Frequency != Options.Frequencies[Index]
				|| Shader->SourceEntryPoint.size() > MaximumStringBytes || Shader->BinaryEntryPoint.empty() || Shader->BinaryEntryPoint.size() > MaximumStringBytes
				|| Shader.GetCode().IsEmpty())
				return Fail("Shader payload contains invalid compiled output.");
			Metadata.WriteString(Shader->SourceEntryPoint); Metadata.WriteString(Shader->BinaryEntryPoint);
			Metadata.WriteInteger(uint32(Shader->Frequency)); Metadata.WriteInteger<uint32>(uint32(Shader.GetCodeFormat()));
			for (uint32 Axis : Shader->ComputeThreadGroupSize) Metadata.WriteInteger<uint32>(Axis);
			Metadata.WriteInteger<uint64>(Shader.GetCodeHash().HashLow); Metadata.WriteInteger<uint64>(Shader.GetCodeHash().HashHigh);
			if (Shader.GetCode().size() > ShaderCompiledOutput::MaximumValueBytes - DataBytes
				|| Metadata.Tell() > ShaderCompiledOutput::MaximumValueBytes - DataBytes - Shader.GetCode().size())
				return Fail("Shader payload exceeds its DDC value limit.");
			FByteBuffer DescriptorStorage;
			FMemoryWriter Descriptor(DescriptorStorage, {.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes - DataBytes - Shader.GetCode().size() - Metadata.Tell()});
			if (auto Result = Product.CompiledShaders[Index].WriteDescriptor(Descriptor); !Result)
				return Fail(Result.error());
			DataBytes += Shader.GetCode().size() + Descriptor.Tell();
			Descriptors.push_back(FSharedByteBuffer::Take(std::move(DescriptorStorage)));
		}
		if (Context.IsCanceled()) return;
		if (Metadata.IsError()) return Fail("Shader payload exceeds its DDC value limit.");
		auto Meta = MakeBuildMetadata(MetadataStorage);
		uint64 MetadataBytes = Meta.GetBytes().GetSize();
		std::vector<FCbObject> Diagnostics;
		const auto Count = std::min(Product.Errors.size(), ShaderCompilerMaxDiagnostics);
		Diagnostics.reserve(Count);
		for (size_t Index = 0; Index < Count; ++Index) {
			auto Diagnostic = WriteDiagnostic(Product.Errors[Index]);
			if (!Diagnostic.IsValid()) return Fail("Shader diagnostic contains invalid UTF-8.");
			MetadataBytes += Diagnostic.GetBytes().GetSize();
			Diagnostics.push_back(std::move(Diagnostic));
		}
		if (MetadataBytes > FBuildOutputLimits{}.MaximumMetadataBytes || MetadataBytes > ShaderCompiledOutput::MaximumValueBytes - DataBytes)
			return Fail("Shader payload exceeds its DDC value limit.");
		if (Context.IsCanceled()) return;
		for (size_t Index = 0; Index < Descriptors.size(); ++Index) {
			if (!Context.AddValue(ValueId(uint32(Index), false), Product.CompiledShaders[Index].GetShaderCode().GetCode())
				|| !Context.AddValue(ValueId(uint32(Index), true), std::move(Descriptors[Index])))
				return Fail("Shader payload exceeds its DDC value limit.");
		}
		if (!Context.AddMeta(FValueId::FromName("Metadata"), std::move(Meta)))
			return Fail("Shader payload exceeds its DDC value limit.");
		for (size_t Index = 0; Index < Diagnostics.size(); ++Index) {
			if (!Context.AddMeta(FValueId::FromName(std::format("ShaderError.{}", Index)), std::move(Diagnostics[Index])))
				return Fail("Shader diagnostic metadata exceeds its byte limit.");
		}
	}

	auto Assemble(const FShaderCompileOptions& Options, const FBuildOutput& Output)
		-> FShaderCompilerResult
	{
		auto Entries = ReadLayout(Options, Output); if (!Entries) return FShaderCompilerResult::Failure(Entries.error());
		FShaderCompilerResult Product{.Status = EShaderBuildStatus::Ok}; Product.CompiledShaders.reserve(Entries->size());
		Product.Errors = ReadErrors(Output);
		for (size_t Index = 0; Index < Entries->size(); ++Index)
		{
			auto& Entry = (*Entries)[Index];
			FShaderCodeBuilder Shader;
			Shader.Target = Options.Target; Shader.CodeFormat = Options.Target.OutputFormat;
			Shader.Frequency = Entry.Frequency; Shader.SourceEntryPoint = std::move(Entry.SourceName);
			Shader.ComputeThreadGroupSize = Entry.ComputeThreadGroupSize;
			Shader.BinaryEntryPoint = std::move(Entry.BinaryName);
			Shader.DebugName = Options.VirtualShaderPath.empty() ? Shader.SourceEntryPoint : Options.VirtualShaderPath + "::" + Shader.SourceEntryPoint;
			Shader.Code = std::move(Entry.Code);
			FMemoryReader Reader(Entry.Descriptor.GetBytes(), {.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes});
			auto Stage = FShaderCompilerOutput::ReadDescriptor(Reader, std::move(Shader), Entry.Hash);
			if (!Stage) return FShaderCompilerResult::Failure(Stage.error());
			if (!Reader.IsAtEnd()) return FShaderCompilerResult::Failure("Trailing shader descriptor data");
			Product.CompiledShaders.push_back(std::move(*Stage));
		}
		return Product;
	}
}
