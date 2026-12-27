#include "SlangShaderCompiler.h"

#include "Hash/XxHash.h"
#include "ShaderCore.h"
#include "MetalShaderTranslator.h"
#include "SlangSessionEnvironment.h"
#include "SlangModuleCache.h"
#include "ShaderFormat.h"

namespace Durin
{
	namespace
	{
		// Describes one resource binding reflected from a compiled shader stage.
		struct FShaderResourceBinding
		{
			std::string Name;
			EShaderStageFlags StageFlags = EShaderStageFlags::None;
			uint32 SetIndex = 0;
			uint32 BindingIndex = 0;
			ERHIBindingType Type = ERHIBindingType::UniformBuffer;
			uint32 ArraySize = 1;
			EShaderResourceShape ResourceShape = EShaderResourceShape::Unknown;
			uint32 ConstantBufferSize = 0;
			std::vector<FShaderConstantMember> ConstantMembers;

			FShaderStaticUniformMember StaticUniform;
			auto operator==(const FShaderResourceBinding&) const -> bool = default;
		};

		struct FShaderReflectionData
		{
			std::vector<FShaderResourceBinding> ResourceBindings;
		};

		auto ApplyGraphicsStageParameterSpaces(FShaderCodeBuilder& Shader) -> std::expected<void, std::string>
		{
			if (Shader.Frequency != EShaderFrequency::Vertex && Shader.Frequency != EShaderFrequency::Fragment)
				return std::unexpected("Graphics parameter spaces require a graphics stage");
			if (Shader.CodeFormat != EShaderCodeFormat::Spirv15 || Shader.Code.size() < 20 || Shader.Code.size() % 4)
				return std::unexpected("Graphics parameter spaces require SPIR-V intermediate code");
			if (Shader.Frequency == EShaderFrequency::Vertex) return {};
			constexpr uint32 Space = 1;
			std::vector<uint32> Words(Shader.Code.size() / 4);
			std::memcpy(Words.data(), Shader.Code.data(), Shader.Code.size());
			if (Words[0] != 0x07230203) return std::unexpected("Invalid SPIR-V header");
			for (size_t I = 5; I < Words.size();)
			{
				const uint32 Count = Words[I] >> 16;
				const uint32 Op = Words[I] & 0xffff;
				if (!Count || Count > Words.size() - I) return std::unexpected("Invalid SPIR-V instruction");
				// OpDecorate DescriptorSet. All default-space variables move together.
				if (Op == 71 && Count == 4 && Words[I + 2] == 34 && Words[I + 3] == 0) Words[I + 3] = Space;
				I += Count;
			}
			std::set<std::pair<uint32, uint32>> Locations;
			for (auto& B : Shader.Descriptors)
			{
				if (B.SetIndex == 0) B.SetIndex = Space;
				if (!Locations.emplace(B.SetIndex, B.BindingIndex).second)
					return std::unexpected("Explicit descriptor space conflicts with the graphics stage root layout");
			}
			FByteBuffer Bytes(Shader.Code.size());
			std::memcpy(Bytes.data(), Words.data(), Bytes.size());
			Shader.Code = FSharedByteBuffer::Take(std::move(Bytes));
			return {};
		}

		auto ToStageFlags(EShaderFrequency Frequency) -> EShaderStageFlags
		{
			switch (Frequency)
			{
			case EShaderFrequency::Vertex:
				return EShaderStageFlags::Vertex;
			case EShaderFrequency::Fragment:
				return EShaderStageFlags::Fragment;
			case EShaderFrequency::Compute:
				return EShaderStageFlags::Compute;
			default:
				return EShaderStageFlags::None;
			}
		}

		auto AppendResourceBinding(FShaderReflectionData& OutReflection, FShaderResourceBinding Binding) -> void
		{
			const auto FoundIt = std::ranges::find_if(OutReflection.ResourceBindings, [&Binding](const FShaderResourceBinding& ExistingBinding) {
				return ExistingBinding.SetIndex == Binding.SetIndex
					&& ExistingBinding.BindingIndex == Binding.BindingIndex
					&& ExistingBinding.Type == Binding.Type
					&& ExistingBinding.ArraySize == Binding.ArraySize;
			});
			if (FoundIt == OutReflection.ResourceBindings.end())
			{
				OutReflection.ResourceBindings.push_back(std::move(Binding));
				return;
			}

			FoundIt->StageFlags |= Binding.StageFlags;
			if (FoundIt->Name.empty())
			{
				FoundIt->Name = std::move(Binding.Name);
			}
		}

		// Explicit vk::binding spaces are carried by global variable layouts.
		// A type-layout descriptor range may instead describe an implicit set 0.
		auto ResolveDeclaredBindingLocation(slang::TypeLayoutReflection* TypeLayout,
			SlangInt BindingRangeIndex, slang::ParameterCategory Category,
			SlangInt& SpaceIndex, SlangInt& RegisterIndex) -> void
		{
			const auto* Leaf = TypeLayout->getBindingRangeLeafVariable(BindingRangeIndex);
			for (unsigned Index = 0; Index < TypeLayout->getFieldCount(); ++Index)
			{
				auto* Field = TypeLayout->getFieldByIndex(Index);
				if (Field->getVariable() != Leaf) continue;
				SpaceIndex = static_cast<SlangInt>(Field->getBindingSpace(Category));
				RegisterIndex = static_cast<SlangInt>(Field->getOffset(Category));
				return;
			}
		}

		auto IsBindingRangeUsed(
			slang::TypeLayoutReflection* TypeLayout,
			SlangInt BindingRangeIndex,
			slang::IMetadata* Metadata,
			std::string_view BindingName,
			bool& bOutUsed) -> FShaderOperationResult
		{
			bOutUsed = true;
			if (!TypeLayout || !Metadata)
			{
				return {};
			}

			const slang::BindingType BindingType = TypeLayout->getBindingRangeType(BindingRangeIndex);
			SlangInt SpaceIndex = 0;
			SlangInt RegisterIndex = 0;
			slang::ParameterCategory Category = slang::ParameterCategory::None;

			switch (BindingType)
			{
			case slang::BindingType::ConstantBuffer:
			case slang::BindingType::Texture:
			case slang::BindingType::MutableTexture:
			case slang::BindingType::TypedBuffer:
			case slang::BindingType::RawBuffer:
			case slang::BindingType::MutableTypedBuffer:
			case slang::BindingType::MutableRawBuffer:
			case slang::BindingType::Sampler:
			{
				const SlangInt DescriptorSetIndex = TypeLayout->getBindingRangeDescriptorSetIndex(BindingRangeIndex);
				const SlangInt DescriptorRangeIndex = TypeLayout->getBindingRangeFirstDescriptorRangeIndex(BindingRangeIndex);
				if (DescriptorSetIndex < 0 || DescriptorRangeIndex < 0)
				{
					return std::unexpected(std::format("Shader parameter '{}' has an invalid descriptor set.", (std::string(BindingName))));
				}

				// Slang's descriptor-set table is compact; its ordinal is not the
				// declared Vulkan space (notably when a shader only uses set 1).
				SpaceIndex = TypeLayout->getDescriptorSetSpaceOffset(DescriptorSetIndex);
				RegisterIndex = TypeLayout->getDescriptorSetDescriptorRangeIndexOffset(DescriptorSetIndex, DescriptorRangeIndex);
				Category = TypeLayout->getDescriptorSetDescriptorRangeCategory(DescriptorSetIndex, DescriptorRangeIndex);
				ResolveDeclaredBindingLocation(TypeLayout, BindingRangeIndex, Category, SpaceIndex, RegisterIndex);
				break;
			}
			case slang::BindingType::VaryingInput:
			case slang::BindingType::VaryingOutput:
				bOutUsed = false;
				return {};
			default:
				return std::unexpected(std::format("Shader parameter '{}' has unsupported binding type {}.", (std::string(BindingName)), (static_cast<uint64>(BindingType))));
			}

			if (RegisterIndex < 0)
			{
				return std::unexpected(std::format("Shader parameter '{}' has an invalid register.", (std::string(BindingName))));
			}

			bool bUsed = false;
			if (SLANG_FAILED(Metadata->isParameterLocationUsed(
				static_cast<SlangParameterCategory>(Category),
				static_cast<SlangUInt>(SpaceIndex),
				static_cast<SlangUInt>(RegisterIndex),
				bUsed)))
			{
				// Some Slang paths do not expose per-entry-point usage metadata for every
				// binding category. Fall back to keeping the binding instead of failing
				// shader compilation and blocking cache generation.
				bOutUsed = true;
				return {};
			}

			bOutUsed = bUsed;
			return {};
		}

		auto ExtractBindingsFromTypeLayout(
			slang::TypeLayoutReflection* TypeLayout,
			EShaderStageFlags StageFlags,
			slang::IMetadata* Metadata,
			FShaderReflectionData& OutReflection) -> FShaderOperationResult
		{
			if (!TypeLayout)
			{
				return {};
			}

			for (SlangInt BindingRangeIndex = 0; BindingRangeIndex < TypeLayout->getBindingRangeCount(); ++BindingRangeIndex)
			{
				const slang::BindingType BindingType = TypeLayout->getBindingRangeType(BindingRangeIndex);
				slang::VariableReflection* LeafVariable = TypeLayout->getBindingRangeLeafVariable(BindingRangeIndex);
				const std::string BindingName = (LeafVariable && LeafVariable->getName()) ? LeafVariable->getName() : "";
				bool bBindingUsed = true;
				if (auto Result = IsBindingRangeUsed(TypeLayout, BindingRangeIndex, Metadata, BindingName, bBindingUsed); !Result)
				{
					return Result;
				}
				if (!bBindingUsed)
				{
					continue;
				}

				switch (BindingType)
				{
				case slang::BindingType::ConstantBuffer:
				case slang::BindingType::Texture:
				case slang::BindingType::MutableTexture:
				case slang::BindingType::TypedBuffer:
				case slang::BindingType::RawBuffer:
				case slang::BindingType::MutableTypedBuffer:
				case slang::BindingType::MutableRawBuffer:
				case slang::BindingType::Sampler:
				{
					const SlangInt DescriptorSetIndex = TypeLayout->getBindingRangeDescriptorSetIndex(BindingRangeIndex);
					const SlangInt DescriptorRangeIndex = TypeLayout->getBindingRangeFirstDescriptorRangeIndex(BindingRangeIndex);
					if (DescriptorSetIndex < 0 || DescriptorRangeIndex < 0)
					{
						return std::unexpected(std::format("Shader parameter '{}' has an invalid descriptor set.", (std::string(BindingName))));
					}

					FShaderResourceBinding Binding;
					Binding.Name = BindingName;
					Binding.StageFlags = StageFlags;
					SlangInt SpaceIndex = TypeLayout->getDescriptorSetSpaceOffset(DescriptorSetIndex);
					SlangInt RegisterIndex = TypeLayout->getDescriptorSetDescriptorRangeIndexOffset(DescriptorSetIndex, DescriptorRangeIndex);
					const auto Category = TypeLayout->getDescriptorSetDescriptorRangeCategory(DescriptorSetIndex, DescriptorRangeIndex);
					ResolveDeclaredBindingLocation(TypeLayout, BindingRangeIndex, Category, SpaceIndex, RegisterIndex);
					Binding.SetIndex = static_cast<uint32>(SpaceIndex);
					Binding.BindingIndex = static_cast<uint32>(RegisterIndex);
					Binding.ArraySize = static_cast<uint32>(TypeLayout->getBindingRangeBindingCount(BindingRangeIndex));

					switch (BindingType)
					{
					case slang::BindingType::ConstantBuffer:
						Binding.Type = ERHIBindingType::UniformBuffer;
						break;
					case slang::BindingType::Texture:
						Binding.Type = ERHIBindingType::Texture;
						break;
					case slang::BindingType::MutableTexture:
						Binding.Type = ERHIBindingType::StorageImage;
						break;
					case slang::BindingType::TypedBuffer:
					case slang::BindingType::RawBuffer:
					case slang::BindingType::MutableTypedBuffer:
					case slang::BindingType::MutableRawBuffer:
						Binding.Type = BindingType == slang::BindingType::MutableRawBuffer
							|| BindingType == slang::BindingType::MutableTypedBuffer
							? ERHIBindingType::BufferUAV : ERHIBindingType::BufferSRV;
						break;
					case slang::BindingType::Sampler:
						Binding.Type = ERHIBindingType::Sampler;
						break;
					default:
						break;
					}

                    auto* Leaf = TypeLayout->getBindingRangeLeafTypeLayout(BindingRangeIndex);
					if (Leaf && Leaf->getResourceShape() == SLANG_TEXTURE_BUFFER)
					{
						const auto Access = Leaf->getResourceAccess();
						if (Access != SLANG_RESOURCE_ACCESS_READ && Access != SLANG_RESOURCE_ACCESS_READ_WRITE)
							return std::unexpected(std::format("Unsupported texel access for '{}'", BindingName));
						Binding.Type = Access == SLANG_RESOURCE_ACCESS_READ
							? ERHIBindingType::TexelBufferSRV : ERHIBindingType::TexelBufferUAV;
						auto* Result = Leaf->getResourceResultType();
						if (Result && Result->getKind() == slang::TypeReflection::Kind::Vector)
							Result = Result->getElementType();
						using Scalar = slang::TypeReflection::ScalarType;
						switch (Result ? Result->getScalarType() : Scalar::None)
						{
						case Scalar::UInt32: Binding.ResourceShape = EShaderResourceShape::TexelUInt; break;
						case Scalar::Int32: Binding.ResourceShape = EShaderResourceShape::TexelInt; break;
						case Scalar::Float32: Binding.ResourceShape = EShaderResourceShape::TexelFloat; break;
						default: return std::unexpected(std::format("Unsupported texel type for '{}'", BindingName));
						}
					}
					else if (IsBufferBinding(Binding.Type))
					{
						if (!Leaf || (Leaf->getResourceShape() != SLANG_STRUCTURED_BUFFER
							&& Leaf->getResourceShape() != SLANG_BYTE_ADDRESS_BUFFER))
							return std::unexpected(std::format("Unsupported buffer shape for '{}'", BindingName));
						const auto Access = Leaf->getResourceAccess();
						if (Access != SLANG_RESOURCE_ACCESS_READ && Access != SLANG_RESOURCE_ACCESS_READ_WRITE)
							return std::unexpected(std::format("Unsupported buffer access for '{}'", BindingName));
						Binding.ResourceShape = EShaderResourceShape::Buffer;
					}
                    if ((Binding.Type == ERHIBindingType::Texture || Binding.Type == ERHIBindingType::StorageImage) && Leaf) {
                        using S = EShaderResourceShape;
                        switch (Leaf->getResourceShape()) {
                        case SLANG_TEXTURE_1D: Binding.ResourceShape = S::Texture1D; break;
                        case SLANG_TEXTURE_1D_ARRAY: Binding.ResourceShape = S::Texture1DArray; break;
                        case SLANG_TEXTURE_2D: Binding.ResourceShape = S::Texture2D; break;
                        case SLANG_TEXTURE_2D_ARRAY: Binding.ResourceShape = S::Texture2DArray; break;
                        case SLANG_TEXTURE_3D: Binding.ResourceShape = S::Texture3D; break;
                        case SLANG_TEXTURE_CUBE: Binding.ResourceShape = S::TextureCube; break;
                        case SLANG_TEXTURE_CUBE_ARRAY: Binding.ResourceShape = S::TextureCubeArray; break;
                        case SLANG_TEXTURE_2D_MULTISAMPLE: Binding.ResourceShape = S::Texture2DMS; break;
                        case SLANG_TEXTURE_2D_MULTISAMPLE_ARRAY: Binding.ResourceShape = S::Texture2DMSArray; break;
                        default: break;
                        }
                    }
                    if (Binding.Type == ERHIBindingType::UniformBuffer && Leaf) {
                        auto* Data = Leaf;
                        if (Leaf->getKind() == slang::TypeReflection::Kind::ConstantBuffer || Leaf->getKind() == slang::TypeReflection::Kind::ParameterBlock)
                            Data = Leaf->getElementTypeLayout();
                        if (!Data || Data->getFieldCount() > 2048) return std::unexpected("Unsupported constant-buffer layout");
                        const size_t SizeInBytes = Data->getSize(slang::ParameterCategory::Uniform);
                        if (SizeInBytes == SLANG_UNKNOWN_SIZE || SizeInBytes == SLANG_UNBOUNDED_SIZE || SizeInBytes > UINT32_MAX)
                            return std::unexpected("Unsupported constant-buffer size");
                        Binding.ConstantBufferSize = static_cast<uint32>(SizeInBytes);
                        for (uint32 I = 0; I < Data->getFieldCount(); ++I) {
                            auto* Field = Data->getFieldByIndex(I);
                            const auto Offset = Field->getOffset(slang::ParameterCategory::Uniform);
                            const auto Size = Field->getTypeLayout()->getSize(slang::ParameterCategory::Uniform);
                            const char* Name = Field->getVariable()->getName();
                            if (!Name || Offset > Binding.ConstantBufferSize || Size > Binding.ConstantBufferSize - Offset)
                                return std::unexpected("Invalid reflected constant member range");
                            Binding.ConstantMembers.push_back({Name, static_cast<uint32>(Offset), static_cast<uint32>(Size)});
                        }
                    }
					AppendResourceBinding(OutReflection, std::move(Binding));
					break;
				}
				case slang::BindingType::VaryingInput:
				case slang::BindingType::VaryingOutput:
					break;
				default:
					return std::unexpected(std::format("Shader parameter '{}' has unsupported binding type {}.", (std::string(BindingName)), (static_cast<uint64>(BindingType))));
				}
			}

			return {};
		}

		auto BuildReflectionData(
			slang::ProgramLayout* ProgramLayout,
			slang::IMetadata* Metadata,
			uint32 EntryPointIndex,
			EShaderFrequency Frequency,
			FShaderReflectionData& OutReflection) -> FShaderOperationResult
		{
			OutReflection = {};

			slang::EntryPointReflection* EntryPointReflection = ProgramLayout ? ProgramLayout->getEntryPointByIndex(EntryPointIndex) : nullptr;
			if (!ProgramLayout || !EntryPointReflection)
			{
				return std::unexpected(std::string("Failed to access Slang program layout reflection"));
			}

			const EShaderStageFlags StageFlags = ToStageFlags(Frequency);
			if (auto Result = ExtractBindingsFromTypeLayout(ProgramLayout->getGlobalParamsTypeLayout(), StageFlags, Metadata, OutReflection); !Result)
			{
				return Result;
			}
			if (auto Result = ExtractBindingsFromTypeLayout(EntryPointReflection->getTypeLayout(), StageFlags, Metadata, OutReflection); !Result)
			{
				return Result;
			}

			return {};
		}
	}

	FSlangShaderCompiler::FSlangShaderCompiler() = default;
	FSlangShaderCompiler::~FSlangShaderCompiler() = default;

	auto FSlangShaderCompiler::CompileInternal(
		slang::ISession* InSession,
		slang::IModule* InModule,
		const std::span<const char8* const>& InEntryPoints,
		Slang::ComPtr<slang::IComponentType>& OutComposedProgram,
		Slang::ComPtr<slang::IBlob>& OutDiagnostics
	) const -> Slang::Result
	{
		if (!InSession || !InModule)
		{
			return SLANG_FAIL;
		}

		std::vector<slang::IComponentType*> ComponentTypes;
		ComponentTypes.push_back(InModule);

		std::vector<Slang::ComPtr<slang::IEntryPoint>> EntryPointObjects;
		for (const char8* Name : InEntryPoints)
		{
			Slang::ComPtr<slang::IEntryPoint> EntryPoint;
			SLANG_RETURN_ON_FAIL(InModule->findEntryPointByName(Name, EntryPoint.writeRef()));
			EntryPointObjects.push_back(EntryPoint);
			ComponentTypes.push_back(EntryPoint.get());
		}

		Slang::ComPtr<slang::IComponentType> ComposedProgram;
		SLANG_RETURN_ON_FAIL(InSession->createCompositeComponentType(
			ComponentTypes.data(),
			ComponentTypes.size(),
			ComposedProgram.writeRef(),
			OutDiagnostics.writeRef()
		));

		Slang::ComPtr<slang::IBlob> LinkDiagnostics;
		const Slang::Result LinkResult = ComposedProgram->link(
			OutComposedProgram.writeRef(),
			LinkDiagnostics.writeRef());
		if (LinkDiagnostics)
		{
			OutDiagnostics = LinkDiagnostics;
		}
		return LinkResult;
	}

	static auto ConvertBlobToArray(const Slang::ComPtr<slang::IBlob>& FromBlob, FByteBuffer& OutCode) -> bool
	{
		const void* BufferPtr = FromBlob->getBufferPointer();
		const size_t BufferSize = FromBlob->getBufferSize();

		if (BufferSize == 0 || BufferSize % sizeof(uint32) != 0)
		{
			DURIN_ERROR("Invalid SPIR-V size: {} bytes", BufferSize);
			return false;
		}

		OutCode.clear();
		OutCode.resize(BufferSize);
		std::memcpy(OutCode.data(), BufferPtr, BufferSize);
		return true;
	}

	static auto FillCompiledShaderOutput(
		Slang::ComPtr<slang::IComponentType>& ComposedProgram,
		std::string_view VirtualShaderPath,
		const char8* EntryPointName,
		EShaderFrequency Frequency,
		FShaderCodeBuilder& OutCompiledShader) -> FShaderOperationResult
	{
		Slang::ComPtr<slang::IBlob> LayoutDiagnostics;
		slang::ProgramLayout* ProgramLayout = ComposedProgram->getLayout(0, LayoutDiagnostics.writeRef());
		if (!ProgramLayout)
		{
			return std::unexpected(FormatSlangDiagnostic("Layout",
				LayoutDiagnostics ? static_cast<const char*>(LayoutDiagnostics->getBufferPointer()) : ""));
		}

		Slang::ComPtr<slang::IBlob> CodeBlob;
		Slang::ComPtr<slang::IBlob> CodeDiagnostics;
		const auto CodeResult = ComposedProgram->getEntryPointCode(
			0, 0, CodeBlob.writeRef(), CodeDiagnostics.writeRef());
		if (SLANG_FAILED(CodeResult))
		{
			return std::unexpected(FormatSlangDiagnostic("Code", CodeDiagnostics ? static_cast<const char*>(CodeDiagnostics->getBufferPointer()) : "", CodeResult));
		}

		Slang::ComPtr<slang::IMetadata> Metadata;
		ComposedProgram->getEntryPointMetadata(0, 0, Metadata.writeRef(), nullptr);

		OutCompiledShader = {};
		OutCompiledShader.Frequency = Frequency;
		if (Frequency == EShaderFrequency::Compute)
		{
			auto* Entry = ProgramLayout->getEntryPointByIndex(0);
			if (!Entry)
				return std::unexpected(std::string("Failed to convert Slang SPIR-V output"));
			SlangUInt GroupSize[3]{};
			Entry->getComputeThreadGroupSize(3, GroupSize);
			if (!GroupSize[0] || !GroupSize[1] || !GroupSize[2]
				|| GroupSize[0] > 1024 || GroupSize[1] > 1024
				|| GroupSize[2] > 1024
				|| uint64(GroupSize[0]) * GroupSize[1] * GroupSize[2] > 1024)
				return std::unexpected(std::string("Failed to convert Slang SPIR-V output"));
			for (uint32 Axis = 0; Axis < 3; ++Axis)
				OutCompiledShader.ComputeThreadGroupSize[Axis] =
					static_cast<uint32>(GroupSize[Axis]);
		}
		OutCompiledShader.SourceEntryPoint = EntryPointName ? std::string(EntryPointName) : std::string();
		// Slang's single-entry-point SPIR-V path currently emits `main` as the binary entry point.
		OutCompiledShader.BinaryEntryPoint = "main";
		OutCompiledShader.DebugName = VirtualShaderPath.empty()
			? OutCompiledShader.SourceEntryPoint
			: std::format("{}::{}", VirtualShaderPath, OutCompiledShader.SourceEntryPoint);
		FByteBuffer Code;
		if (!ConvertBlobToArray(CodeBlob, Code))
		{
			return std::unexpected(std::string("Failed to convert Slang SPIR-V output"));
		}
		OutCompiledShader.Code = FSharedByteBuffer::Take(std::move(Code));

		FShaderReflectionData Reflection;
		if (auto Result = BuildReflectionData(ProgramLayout, Metadata.get(), 0, OutCompiledShader.Frequency, Reflection); !Result)
		{
			Result.error() = std::format("Shader entry point '{}': {}", OutCompiledShader.SourceEntryPoint, Result.error());
			return Result;
		}

		OutCompiledShader.Descriptors.reserve(Reflection.ResourceBindings.size());
		for (auto& Binding : Reflection.ResourceBindings)
		{
			if (Binding.ConstantMembers.size() > 2048 || (!Binding.ConstantMembers.empty() && Binding.Type != ERHIBindingType::UniformBuffer))
				return std::unexpected("Invalid shader constant layout");
			std::set<std::string_view> Names;
			uint32 End = 0;
			for (const auto& M : Binding.ConstantMembers) {
				if (M.Name.empty() || M.Name.size() > 256 || !Names.insert(M.Name).second || !M.Size || M.Offset < End
					|| M.Offset > Binding.ConstantBufferSize || M.Size > Binding.ConstantBufferSize - M.Offset) return std::unexpected("Invalid shader constant member");
				End = M.Offset + M.Size;
			}
			OutCompiledShader.ParameterNames.push_back(std::move(Binding.Name));
			OutCompiledShader.Descriptors.push_back({Binding.StageFlags, Binding.SetIndex, Binding.BindingIndex, Binding.Type,
				Binding.ArraySize, Binding.ResourceShape, Binding.ConstantBufferSize,
				Binding.Type == ERHIBindingType::UniformBuffer ? ShaderFormat::ConstantLayoutHash(Binding.ConstantBufferSize, Binding.ConstantMembers) : 0,
				Binding.StaticUniform});
		}
		return {};
	}

	FShaderCompilerResult FSlangShaderCompiler::CompileModule(
		slang::IModule* Module, const FShaderCompileOptions& Options)
	{
		FShaderCompilerResult Output;
		if (Options.Target != VulkanShaderTarget && Options.Target != MetalShaderTarget)
		{
			Output.AddError(std::string("Shader entry-point request is invalid."));
			return Output;
		}

		const auto& EntryPoints = Options.EntryPoints;
		const uint32 EntryPointCount = static_cast<uint32>(EntryPoints.size());
		if (EntryPointCount == 0)
		{
			Output.AddError(std::string("No entry points found"));
			return Output;
		}

		if (EntryPointCount != Options.Frequencies.size())
		{
			Output.AddError(std::format(
				"Shader compile options frequency count ({}) does not match shader type count ({})",
				(Options.Frequencies.size()), (EntryPointCount)));
			return Output;
		}

		Output.CompiledShaders.reserve(EntryPointCount);
		for (uint32 Index = 0; Index < EntryPointCount; ++Index)
		{
			const std::array<const char8*, 1> SingleEntryPoint = {EntryPoints[Index].c_str()};

			Slang::ComPtr<slang::IBlob> DiagnosticsBlob;
			Slang::ComPtr<slang::IComponentType> ComposedProgram;
			const Slang::Result CompileResult = CompileInternal(
				Module->getSession(), Module, SingleEntryPoint,
				ComposedProgram, DiagnosticsBlob);
			if (SLANG_FAILED(CompileResult) && !ComposedProgram)
			{
				if (DiagnosticsBlob != nullptr)
				{
					Output.AddError(FormatSlangDiagnostic("EntryPoint", static_cast<const char*>(DiagnosticsBlob->getBufferPointer()), CompileResult));
				}
				else
				{
					Output.AddError(FormatSlangDiagnostic(std::format("EntryPoint '{}'", EntryPoints[Index]), {}, CompileResult));
				}
				return Output;
			}
			if (DiagnosticsBlob) Output.AddDiagnostics(static_cast<const char*>(DiagnosticsBlob->getBufferPointer()));

			FShaderCodeBuilder Stage;
			if (auto Result = FillCompiledShaderOutput(ComposedProgram, Options.VirtualShaderPath, EntryPoints[Index].c_str(), Options.Frequencies[Index], Stage); !Result)
			{
				Output.AddError(std::move(Result.error()));
				return Output;
			}
			if ((Options.Frequencies[Index] == EShaderFrequency::Vertex || Options.Frequencies[Index] == EShaderFrequency::Fragment)
				&& std::ranges::any_of(Options.Macros, [](const auto& M) { return M.Name == "DURIN_STAGE_PARAMETER_SPACES" && M.Value == "1"; }))
			{
				if (auto Result = ApplyGraphicsStageParameterSpaces(Stage); !Result)
				{ Output.AddError(Result.error()); return Output; }
			}
			for (size_t I = 0; I < Stage.Descriptors.size(); ++I)
			{
				auto& Binding = Stage.Descriptors[I];
				if (Binding.ArraySize != 1) continue;
				if (const auto It = Options.StaticUniforms.find(Stage.ParameterNames[I]); It != Options.StaticUniforms.end())
					Binding.StaticUniform = It->second;
			}
			if (Options.Target == MetalShaderTarget)
			{
				if (auto Result = TranslateMetalShader(Stage); !Result)
				{
					Output.AddError(std::move(Result.error()));
					return Output;
				}
			}
			auto Published = FShaderCompilerOutput::Finalize(std::move(Stage));
			if (!Published)
			{
				Output.AddError(std::format("Invalid compiled shader '{}': {}", EntryPoints[Index], Published.error()));
				return Output;
			}
			Output.CompiledShaders.push_back(std::move(*Published));
		}

		Output.Status = EShaderBuildStatus::Ok;
		return Output;
	}

	FShaderCompilerResult FSlangShaderCompiler::Compile(
		std::string_view ShaderSourceFilePath,
		const FShaderCompileOptions& Options)
	{
		auto GlobalSession = GlobalSessions.Acquire();
		FShaderCompilerResult Output;
		Slang::ComPtr<slang::ISession> Session;
		if (auto Result = FSlangSessionEnvironment::CreateSession(*GlobalSession, Options, Session); !Result)
		{
			Output.AddError(std::move(Result.error()));
			return Output;
		}
		const std::string Path(ShaderSourceFilePath);
		Slang::ComPtr<slang::IBlob> Diagnostics;
		slang::IModule* Module = Session->loadModule(
			Path.c_str(), Diagnostics.writeRef());
		if (!Module)
		{
			Output.AddError(FormatSlangDiagnostic("Module", Diagnostics ? static_cast<const char*>(Diagnostics->getBufferPointer()) : ""));
			return Output;
		}
		Output = CompileModule(Module, Options);
		if (Diagnostics) Output.AddDiagnostics(static_cast<const char*>(Diagnostics->getBufferPointer()));
		return Output;
	}

	FShaderCompilerResult FSlangShaderCompiler::CompileSource(
		std::string_view ModuleName, std::string_view SourcePathHint,
		std::string_view Source, const FShaderCompileOptions& Options,
		FSlangModuleCache* ModuleCache)
	{
		auto GlobalSession = GlobalSessions.Acquire();
		const auto SearchPath = std::filesystem::path(SourcePathHint).parent_path().generic_string();
		const std::string Name(ModuleName), Path(SourcePathHint), Text(Source);
		const auto ModuleKey = ModuleCache ? FSlangModuleCache::MakeKey(Options, SearchPath, Source) : std::nullopt;
		const auto Modules = ModuleKey ? ModuleCache->Find(*ModuleKey) : FSlangModuleCache::FModules{};
		const auto CompileWith = [&](const FShaderCompileOptions& SessionOptions) {
			Slang::ComPtr<slang::ISession> Session;
			if (auto Result = FSlangSessionEnvironment::CreateSession(*GlobalSession, SessionOptions, Session, SearchPath); !Result)
				return FShaderCompilerResult::Failure(Result.error());
			Slang::ComPtr<slang::IBlob> Diagnostics;
			auto* Module = Session->loadModuleFromSourceString(Name.c_str(), Path.c_str(), Text.c_str(), Diagnostics.writeRef());
			if (!Module)
				return FShaderCompilerResult::Failure(FormatSlangDiagnostic("Module", Diagnostics ? static_cast<const char*>(Diagnostics->getBufferPointer()) : ""));
			auto Output = CompileModule(Module, Options);
			if (Diagnostics) Output.AddDiagnostics(static_cast<const char*>(Diagnostics->getBufferPointer()));
			if (ModuleKey && Output && Output.Errors.empty() && !Diagnostics)
				ModuleCache->Store(*ModuleKey, *Session, *Module, *Options.SourceArtifacts, Modules);
			return Output;
		};
		if (!Modules.empty())
		{
			auto Files = Options.SourceArtifacts->GetFiles();
			Files.insert(Modules.begin(), Modules.end());
			auto Cached = Options;
			Cached.SourceArtifacts = std::make_shared<const FShaderSourceArtifacts>(std::move(Files), Options.SourceArtifacts->GetSearchRoots());
			auto Output = CompileWith(Cached);
			if (Output && Output.Errors.empty()) return Output;
			// The sealed source capture is authoritative for diagnostics and recovery.
		}
		return CompileWith(Options);
	}

	auto FSlangShaderCompiler::GetEnvironmentIdentity() const -> std::string
	{
		auto GlobalSession = GlobalSessions.Acquire();
		const char* BuildTag = GlobalSession->getBuildTagString();
		return std::format(
			"{}:{};target={};profile={}"
		#if defined(__APPLE__)
			";spirv-cross=" DURIN_SHADER_SPIRV_CROSS_REVISION
		#endif
			,
			FSlangSessionEnvironment::BackendName,
			BuildTag ? BuildTag : "unknown",
			FSlangSessionEnvironment::TargetIdentity,
			FSlangSessionEnvironment::TargetProfileName);
	}

} // namespace Durin
