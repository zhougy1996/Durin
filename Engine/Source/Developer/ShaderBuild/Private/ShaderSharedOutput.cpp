#include "ShaderFormat.h"
#include "ShaderCore.h"
#include "ShaderSharedOutput.h"
#include "ShaderBuildSession.h"
#include "Shader/ShaderCompiledOutput.h"
#include "Serialization/BinaryFormat.h"
#include "Serialization/CompactBinary.h"

namespace Durin::ShaderSharedOutput
{
	namespace
	{
		auto WriteDiagnostic(const FShaderCompilerError& Error) -> std::expected<FCbObject, std::string>
		{
			FCbWriter Writer;
			Writer.AddString(Error.StrippedErrorMessage.substr(0, ShaderBuildDiagnosticMaxBytes), "Message");
			Writer.AddString(Error.ErrorVirtualFilePath.substr(0, ShaderBuildDiagnosticMaxBytes), "Path"); Writer.AddString(Error.ErrorLineString.substr(0, ShaderBuildDiagnosticMaxBytes), "Line");
			Writer.AddString(Error.HighlightedLine.substr(0, ShaderBuildDiagnosticMaxBytes), "Source"); Writer.AddString(Error.HighlightedLineMarker.substr(0, ShaderBuildDiagnosticMaxBytes), "Marker");
			return Writer.SaveObject();
		}
	}
	auto SaveErrors(DerivedData::FBuildContext& Context, std::span<const FShaderCompilerError> Errors) -> void
	{
		for (size_t Index = 0; Index < std::min(Errors.size(), ShaderCompilerMaxDiagnostics); ++Index) {
			if (auto Object = WriteDiagnostic(Errors[Index])) Context.AddObservation(DerivedData::FValueId::FromName(std::format("ShaderError.{}", Index)), std::move(*Object));
		}
		Context.FailExecution("Shader build failed.");
	}
	auto ReadErrors(const DerivedData::FBuildOutput& Output) -> std::vector<FShaderCompilerError>
	{
		std::vector<FShaderCompilerError> Errors;
		const auto& Diagnostics = Output.GetObservations().empty() ? Output.GetMetadata() : Output.GetObservations();
		for (size_t Index = 0; Index < ShaderCompilerMaxDiagnostics; ++Index) {
			const auto Found = std::ranges::find(Diagnostics, DerivedData::FValueId::FromName(std::format("ShaderError.{}", Index)), &DerivedData::FBuildOutputMeta::Id);
			if (Found == Diagnostics.end()) break;
			const auto Object = Found->Object.GetView();
			FShaderCompilerError Error{std::string(Object.Find("Message").AsString().value_or(""))};
			Error.ErrorVirtualFilePath = Object.Find("Path").AsString().value_or("");
			Error.ErrorLineString = Object.Find("Line").AsString().value_or("");
			Error.HighlightedLine = Object.Find("Source").AsString().value_or("");
			Error.HighlightedLineMarker = Object.Find("Marker").AsString().value_or("");
			Errors.push_back(std::move(Error));
		}
		return Errors;
	}

	using namespace DerivedData;
	namespace
	{
		constexpr uint64 MaximumCodeBytes = 64ull * 1024 * 1024;
		constexpr uint32 MaximumReflectionEntries = 65536;
		constexpr uint32 MaximumDescriptorIndex = 65535;
		constexpr uint32 MaximumPushBytes = 65536;
		constexpr uint64 MaximumStringBytes = 32768;
		constexpr uint64 MaximumMetadataBytes = 4 + 8 + MaximumStringBytes + 4 * 4 + 16
			+ 32 * (2 * (8 + MaximumStringBytes) + 8 + 16 + 12);
		auto WriteTarget(FBinaryWriter& Writer, const FShaderTargetIdentity& Target) -> void
		{
			Writer.WriteU32(uint32(Target.Platform)); Writer.WriteU32(uint32(Target.Backend));
			Writer.WriteU32(uint32(Target.IntermediateFormat)); Writer.WriteU32(uint32(Target.OutputFormat));
			Writer.WriteU64(Target.SettingsDigest.HashLow); Writer.WriteU64(Target.SettingsDigest.HashHigh);
		}
		auto ReadTarget(FBinaryReader& Reader, FShaderTargetIdentity& Target) -> bool
		{
			uint32 Platform = 0, Backend = 0, Intermediate = 0, Output = 0;
			if (!Reader.ReadU32(Platform) || !Reader.ReadU32(Backend)
				|| !Reader.ReadU32(Intermediate) || !Reader.ReadU32(Output)
				|| !Reader.ReadU64(Target.SettingsDigest.HashLow)
				|| !Reader.ReadU64(Target.SettingsDigest.HashHigh)) return false;
			Target.Platform = EShaderTargetPlatform(Platform); Target.Backend = EShaderRuntimeBackend(Backend);
			Target.IntermediateFormat = EShaderCodeFormat(Intermediate);
			Target.OutputFormat = EShaderCodeFormat(Output);
			return true;
		}
		auto ValidFlags(uint32 Flags) -> bool
		{
			constexpr uint32 Mask = uint32(EShaderStageFlags::Vertex) | uint32(EShaderStageFlags::Fragment)
				| uint32(EShaderStageFlags::Compute) | uint32(EShaderStageFlags::Geometry);
			return (Flags & ~Mask) == 0;
		}
		auto ValidBinding(const FShaderResourceBinding& Binding) -> bool
		{
			if (Binding.ResourceShape > EShaderResourceShape::Texture1DArray || Binding.ConstantBufferSize > 16 * 1024 * 1024
				|| Binding.ConstantMembers.size() > 2048) return false;
			std::set<std::string_view> Names;
			uint32 End = 0;
			for (const auto& M : Binding.ConstantMembers) {
				if (M.Name.empty() || M.Name.size() > 256 || !Names.insert(M.Name).second || !M.Size
					|| M.Offset < End || M.Offset > Binding.ConstantBufferSize || M.Size > Binding.ConstantBufferSize - M.Offset) return false;
				End = M.Offset + M.Size;
			}
			return Binding.Name.size() <= MaximumStringBytes && ValidFlags(uint32(Binding.StageFlags))
				&& Binding.SetIndex <= MaximumDescriptorIndex && Binding.BindingIndex <= MaximumDescriptorIndex
				&& uint32(Binding.Type) <= uint32(ERHIBindingType::StorageImage)
				&& Binding.ArraySize && Binding.ArraySize <= MaximumReflectionEntries;
		}
		auto ValidRange(const FPushConstantRange& Range) -> bool
		{
			return ValidFlags(uint32(Range.StageFlags)) && Range.Size && Range.Size <= MaximumPushBytes
				&& Range.Offset <= MaximumPushBytes - Range.Size;
		}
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
		auto ReadReflection(const FSharedByteBuffer& Block, size_t Entry, FShaderCode& Shader) -> FShaderOperationResult
		{
			FBinaryReader Reader(Block.GetBytes(), {.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes});
			uint32 Count = 0;
			if (!Reader.ReadU32(Count) || Count > MaximumReflectionEntries) return std::unexpected(std::string("Shader payload binding count is invalid."));
			Shader.Reflection.ResourceBindings.reserve(Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FShaderResourceBinding Binding; uint32 Flags = 0, Type = 0;
				if (!Reader.ReadString(Binding.Name, MaximumStringBytes) || !Reader.ReadU32(Flags)
					|| !Reader.ReadU32(Binding.SetIndex) || !Reader.ReadU32(Binding.BindingIndex)
					|| !Reader.ReadU32(Type) || !Reader.ReadU32(Binding.ArraySize)
					|| Type > uint32(ERHIBindingType::StorageImage) || !ValidFlags(Flags))
					return std::unexpected(std::string("Shader payload resource reflection is invalid."));
				Binding.StageFlags = EShaderStageFlags(Flags); Binding.Type = ERHIBindingType(Type);
				uint32 Shape = 0, Members = 0;
				if (!Reader.ReadU32(Shape) || Shape > uint32(EShaderResourceShape::Texture1DArray)
					|| !Reader.ReadU32(Binding.ConstantBufferSize) || !Reader.ReadU32(Members) || Members > 2048)
					return std::unexpected("Invalid shared shader constant layout");
				Binding.ResourceShape = EShaderResourceShape(Shape);
				for (uint32 M = 0; M < Members; ++M) {
					FShaderConstantMember Member;
					if (!Reader.ReadString(Member.Name, 256) || !Reader.ReadU32(Member.Offset) || !Reader.ReadU32(Member.Size))
						return std::unexpected("Invalid shared shader constant member");
					Binding.ConstantMembers.push_back(std::move(Member));
				}
				if (!ValidBinding(Binding)) return std::unexpected(std::string("Shader payload resource reflection is invalid."));
				Shader.Reflection.ResourceBindings.push_back(std::move(Binding));
			}
			if (!Reader.ReadU32(Count) || Count > MaximumReflectionEntries) return std::unexpected(std::string("Shader payload push-constant count is invalid."));
			Shader.Reflection.PushConstantRanges.reserve(Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
				FPushConstantRange Range{}; uint32 Flags = 0, Reserved = 0;
				if (!Reader.ReadU32(Flags) || !Reader.ReadU32(Range.Offset) || !Reader.ReadU32(Range.Size)
					|| !Reader.ReadU32(Reserved) || Reserved || !ValidFlags(Flags))
					return std::unexpected(std::string("Shader payload push constants are invalid."));
				Range.StageFlags = EShaderStageFlags(Flags);
				if (!ValidRange(Range)) return std::unexpected(std::string("Shader payload push constants are invalid."));
				Shader.Reflection.PushConstantRanges.push_back(Range);
			}
			uint64 Size = 0; FByteBuffer Bytes; FXxHash128 Identity{};
			if (!Reader.ReadU64(Shader.Reflection.StaticSlotLayoutId) || !Reader.ReadU32(Shader.PlatformDataVersion) || !Reader.ReadU64(Size)
				|| !Reader.ReadBytes(Bytes, Size, ShaderFormat::MaximumMetadataBytes)
				|| !Reader.ReadU64(Identity.HashLow) || !Reader.ReadU64(Identity.HashHigh))
				return std::unexpected(std::string("Shader payload resource reflection is invalid."));
			Shader.PlatformData = FSharedByteBuffer::Take(std::move(Bytes));
			const auto IdentityValue = ShaderFormat::ComputeShaderIdentity(Shader);
			if (!ShaderFormat::ValidateShaderCode(Shader) || IdentityValue != Identity) return std::unexpected(std::string("Shader payload resource reflection is invalid."));
			if (!Reader.IsAtEnd()) return std::unexpected(std::string("Shader payload contains trailing bytes."));
			return {};
		}
		struct FEntry
		{
			std::string SourceName, BinaryName;
			EShaderFrequency Frequency;
			std::array<uint32, 3> ComputeThreadGroupSize{};
			FXxHash128 Hash;
			FSharedByteBuffer Code, Reflection;
		};
		auto ValueId(uint32 Index, bool Reflection) -> FValueId
		{ return FValueId::FromName("Durin.Shader.EntryValue").MakeIndexed(Index * 2 + uint32(Reflection)); }
		auto ReadLayout(const FShaderCompileOptions& Options, const FBuildOutput& Output) -> std::expected<std::vector<FEntry>, std::string>
		{
			if (!ValidRequest(Options)) return std::unexpected(std::string("Shader payload request or output count is invalid."));
			const auto Metadata = GetBuildMetadataPayload(Output);
			if (Output.GetSchema() != "Shader.Output" || Output.GetSchemaVersion() != ShaderCompileOutputSchemaVersion
				|| Metadata.size() > MaximumMetadataBytes
				|| !Output.CheckLimits({.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes}))
				return std::unexpected(std::string("Shader payload header is incompatible or malformed."));
			FBinaryReader Reader(Metadata.GetBytes(), {.MaximumTotalBytes = MaximumMetadataBytes});
			uint32 Count = 0; std::string VirtualShaderPath; FShaderTargetIdentity Target;
			if (!Reader.ReadU32(Count) || !Reader.ReadString(VirtualShaderPath, MaximumStringBytes)
				|| !ReadTarget(Reader, Target) || Target != Options.Target
				|| VirtualShaderPath != Options.VirtualShaderPath
				|| Count != Options.EntryPoints.size() || Output.GetValues().size() != Count * 2)
				return std::unexpected(std::string("Shader payload header is incompatible or malformed."));
			std::vector<FEntry> Entries; Entries.reserve(Count);
			for (uint32 Index = 0; Index < Count; ++Index)
			{
			FEntry Entry; uint32 Frequency = 0, Format = 0;
				if (!Reader.ReadString(Entry.SourceName, MaximumStringBytes) || !Reader.ReadString(Entry.BinaryName, MaximumStringBytes)
					|| !Reader.ReadU32(Frequency) || !Reader.ReadU32(Format)
					|| !Reader.ReadU32(Entry.ComputeThreadGroupSize[0])
					|| !Reader.ReadU32(Entry.ComputeThreadGroupSize[1])
					|| !Reader.ReadU32(Entry.ComputeThreadGroupSize[2])
					|| !Reader.ReadU64(Entry.Hash.HashLow) || !Reader.ReadU64(Entry.Hash.HashHigh)
					|| Entry.SourceName != Options.EntryPoints[Index] || Entry.BinaryName.empty()
					|| Frequency != uint32(Options.Frequencies[Index])
					|| Format != uint32(Target.OutputFormat)
					|| !ShaderFormat::ValidateExecutionMetadata(Target, EShaderFrequency(Frequency), Entry.ComputeThreadGroupSize))
					return std::unexpected(std::string("Shader payload entry identity is invalid."));
				Entry.Frequency = EShaderFrequency(Frequency);
				const auto* Code = Output.FindValue(ValueId(Index, false));
				const auto* Reflection = Output.FindValue(ValueId(Index, true));
				if (!Code || !Reflection) return std::unexpected(std::string("Shader payload entry identity is invalid."));
				if (!ShaderFormat::ValidateCode(Target, Target.OutputFormat, Code->GetData().GetBytes()))
					return std::unexpected(IsMetalShaderTarget(Target) ? std::string("Shader payload Metal code is invalid.") : std::string("Shader payload SPIR-V is invalid."));
				if (Code->GetRawHash() != Entry.Hash)
					return std::unexpected(IsMetalShaderTarget(Target) ? std::string("Shader payload Metal code hash is invalid.") : std::string("Shader payload SPIR-V hash is invalid."));
				Entry.Code = Code->GetData(); Entry.Reflection = Reflection->GetData();
				Entries.push_back(std::move(Entry));
			}
			if (!Reader.IsAtEnd()) return std::unexpected(std::string("Shader payload contains trailing bytes."));
			return Entries;
		}
	}

	auto Write(FBuildContext& Context, const FShaderCompileOptions& Options, const FShaderCompilerOutput& Product) -> void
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
		FBinaryWriter Metadata({.MaximumTotalBytes = MaximumMetadataBytes});
		Metadata.WriteU32(uint32(Product.CompiledShaders.size())); Metadata.WriteString(Options.VirtualShaderPath);
		WriteTarget(Metadata, Options.Target);
		for (size_t Index = 0; Index < Product.CompiledShaders.size(); ++Index)
		{
			if (Context.IsCanceled()) return;
			const auto& Shader = Product.CompiledShaders[Index];
			if (Shader.Target != Options.Target || Shader.CodeFormat != Options.Target.OutputFormat
				|| Shader.SourceEntryPoint != Options.EntryPoints[Index] || Shader.Frequency != Options.Frequencies[Index]
				|| Shader.SourceEntryPoint.size() > MaximumStringBytes || Shader.BinaryEntryPoint.empty() || Shader.BinaryEntryPoint.size() > MaximumStringBytes
				|| !ShaderFormat::ValidateShaderCode(Shader))
				return Fail("Shader payload contains invalid compiled output.");
			Metadata.WriteString(Shader.SourceEntryPoint); Metadata.WriteString(Shader.BinaryEntryPoint);
			Metadata.WriteU32(uint32(Shader.Frequency)); Metadata.WriteU32(uint32(Shader.CodeFormat));
			for (uint32 Axis : Shader.ComputeThreadGroupSize) Metadata.WriteU32(Axis);
			Metadata.WriteU64(Shader.CodeHash.HashLow); Metadata.WriteU64(Shader.CodeHash.HashHigh);
			const auto& Reflection = Shader.Reflection;
			if (Reflection.ResourceBindings.size() > MaximumReflectionEntries || Reflection.PushConstantRanges.size() > MaximumReflectionEntries)
				return Fail("Shader payload contains invalid compiled output.");
			if (Shader.Code.size() > ShaderCompiledOutput::MaximumValueBytes - DataBytes
				|| Metadata.Tell() > ShaderCompiledOutput::MaximumValueBytes - DataBytes - Shader.Code.size())
				return Fail("Shader payload exceeds its DDC value limit.");
			FBinaryWriter Descriptor({.MaximumTotalBytes = ShaderCompiledOutput::MaximumValueBytes - DataBytes - Shader.Code.size() - Metadata.Tell()});
			Descriptor.WriteU32(uint32(Reflection.ResourceBindings.size()));
			for (const auto& Binding : Reflection.ResourceBindings)
			{
				if (Context.IsCanceled()) return;
				if (!ValidBinding(Binding)) return Fail("Shader payload resource reflection is invalid.");
				Descriptor.WriteString(Binding.Name); Descriptor.WriteU32(uint32(Binding.StageFlags));
				Descriptor.WriteU32(Binding.SetIndex); Descriptor.WriteU32(Binding.BindingIndex);
				Descriptor.WriteU32(uint32(Binding.Type)); Descriptor.WriteU32(Binding.ArraySize);
				Descriptor.WriteU32(uint32(Binding.ResourceShape)); Descriptor.WriteU32(Binding.ConstantBufferSize);
				Descriptor.WriteU32(uint32(Binding.ConstantMembers.size()));
				for (const auto& M : Binding.ConstantMembers) {
					Descriptor.WriteString(M.Name); Descriptor.WriteU32(M.Offset); Descriptor.WriteU32(M.Size);
				}
			}
			Descriptor.WriteU32(uint32(Reflection.PushConstantRanges.size()));
			for (const auto& Range : Reflection.PushConstantRanges)
			{
				if (Context.IsCanceled()) return;
				if (!ValidRange(Range)) return Fail("Shader payload push constants are invalid.");
				Descriptor.WriteU32(uint32(Range.StageFlags)); Descriptor.WriteU32(Range.Offset); Descriptor.WriteU32(Range.Size); Descriptor.WriteU32(0);
			}
			Descriptor.WriteU64(Shader.Reflection.StaticSlotLayoutId);
			Descriptor.WriteU32(Shader.PlatformDataVersion); Descriptor.WriteU64(Shader.PlatformData.GetSize());
			Descriptor.WriteBytes(Shader.PlatformData.GetBytes());
			const auto IdentityValue = ShaderFormat::ComputeShaderIdentity(Shader);
			Descriptor.WriteU64(IdentityValue.HashLow); Descriptor.WriteU64(IdentityValue.HashHigh);
			if (Descriptor.HasError()) return Fail("Shader payload exceeds its DDC value limit.");
			DataBytes += Shader.Code.size() + Descriptor.Tell();
			Descriptors.push_back(FSharedByteBuffer::Take(Descriptor.TakeBytes()));
		}
		if (Context.IsCanceled()) return;
		if (Metadata.HasError()) return Fail("Shader payload exceeds its DDC value limit.");
		auto Meta = MakeBuildMetadata(FSharedByteBuffer::Take(Metadata.TakeBytes()));
		if (!Meta) return Fail("Shader payload exceeds its DDC value limit.");
		uint64 MetadataBytes = Meta->GetBytes().GetSize();
		std::vector<FCbObject> Diagnostics;
		const auto Count = std::min(Product.Errors.size(), ShaderCompilerMaxDiagnostics);
		Diagnostics.reserve(Count);
		for (size_t Index = 0; Index < Count; ++Index) {
			auto Diagnostic = WriteDiagnostic(Product.Errors[Index]);
			if (!Diagnostic) return Fail("Shader diagnostic metadata exceeds its byte limit.");
			MetadataBytes += Diagnostic->GetBytes().GetSize();
			Diagnostics.push_back(std::move(*Diagnostic));
		}
		if (MetadataBytes > FBuildOutputLimits{}.MaximumMetadataBytes || MetadataBytes > ShaderCompiledOutput::MaximumValueBytes - DataBytes)
			return Fail("Shader payload exceeds its DDC value limit.");
		if (Context.IsCanceled()) return;
		for (size_t Index = 0; Index < Descriptors.size(); ++Index) {
			if (!Context.AddValue(ValueId(uint32(Index), false), Product.CompiledShaders[Index].Code)
				|| !Context.AddValue(ValueId(uint32(Index), true), std::move(Descriptors[Index])))
				return Fail("Shader payload exceeds its DDC value limit.");
		}
		if (!Context.AddMeta(FValueId::FromName("Metadata"), std::move(*Meta)))
			return Fail("Shader payload exceeds its DDC value limit.");
		for (size_t Index = 0; Index < Diagnostics.size(); ++Index) {
			if (!Context.AddMeta(FValueId::FromName(std::format("ShaderError.{}", Index)), std::move(Diagnostics[Index])))
				return Fail("Shader diagnostic metadata exceeds its byte limit.");
		}
	}

	auto AssembleImpl(const FShaderCompileOptions& Options, const FBuildOutput& Output, const std::function<bool()>& Cancel)
		-> FShaderCompilerOutput;
	auto Validate(const FShaderCompileOptions& Options, const FBuildOutput& Output, const std::function<bool()>& Cancel) -> FShaderCompletion
	{
		auto Product = AssembleImpl(Options, Output, Cancel); if (!Product) return FShaderCompletion(Product.Status, FormatShaderCompilerErrors(Product.Errors)); return {};
	}

	auto AssembleImpl(const FShaderCompileOptions& Options, const FBuildOutput& Output, const std::function<bool()>& Cancel)
		-> FShaderCompilerOutput
	{
		if (Cancel && Cancel()) return {.Status = EShaderBuildStatus::Canceled};
		auto Entries = ReadLayout(Options, Output); if (!Entries) return FShaderCompilerOutput::Failure(Entries.error());
		FShaderCompilerOutput Product{.Status = EShaderBuildStatus::Ok}; Product.CompiledShaders.reserve(Entries->size());
		Product.Errors = ReadErrors(Output);
		for (size_t Index = 0; Index < Entries->size(); ++Index)
		{
			if (Cancel && Cancel()) return {.Status = EShaderBuildStatus::Canceled};
			auto& Entry = (*Entries)[Index];
			FShaderCode Shader;
			Shader.Target = Options.Target; Shader.CodeFormat = Options.Target.OutputFormat;
			Shader.Frequency = Entry.Frequency; Shader.SourceEntryPoint = std::move(Entry.SourceName);
			Shader.ComputeThreadGroupSize = Entry.ComputeThreadGroupSize;
			Shader.BinaryEntryPoint = std::move(Entry.BinaryName); Shader.CodeHash = Entry.Hash;
			Shader.DebugName = Options.VirtualShaderPath.empty() ? Shader.SourceEntryPoint : Options.VirtualShaderPath + "::" + Shader.SourceEntryPoint;
			Shader.Code = std::move(Entry.Code);
			if (auto Valid = ReadReflection(Entry.Reflection, Index, Shader); !Valid) return FShaderCompilerOutput::Failure(Valid.error());
			Product.CompiledShaders.push_back(std::move(Shader));
		}
		if (Cancel && Cancel()) return {.Status = EShaderBuildStatus::Canceled};
		return Product;
	}

	auto Assemble(const FShaderCompileOptions& Options, const FBuildOutput& Output,
		const std::function<bool()>& Cancel)
		-> FShaderCompilerOutput
	{ return AssembleImpl(Options, Output, Cancel); }
}
