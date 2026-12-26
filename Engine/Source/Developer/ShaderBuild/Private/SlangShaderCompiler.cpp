#include "SlangShaderCompiler.h"

#include "Hash/XxHash.h"
#include "RHIResources.h"
#include "ShaderCore.h"
#include "MetalShaderTranslator.h"
#include "SlangSessionEnvironment.h"
#include "SlangModuleCache.h"
#include "ShaderFormat.h"

namespace Durin
{
	namespace
	{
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

		auto ResolvePushConstantByteSize(slang::TypeLayoutReflection* TypeLayout) -> uint32
		{
			if (!TypeLayout)
			{
				return 0;
			}

			slang::TypeLayoutReflection* SizeLayout = TypeLayout;
			const slang::TypeReflection::Kind TypeKind = TypeLayout->getKind();
			if (TypeKind == slang::TypeReflection::Kind::ConstantBuffer || TypeKind == slang::TypeReflection::Kind::ParameterBlock)
			{
				if (slang::TypeLayoutReflection* ElementTypeLayout = TypeLayout->getElementTypeLayout())
				{
					SizeLayout = ElementTypeLayout;
				}
			}

			const size_t UniformSize = SizeLayout->getSize(slang::ParameterCategory::Uniform);
			if (UniformSize != SLANG_UNKNOWN_SIZE && UniformSize != SLANG_UNBOUNDED_SIZE)
			{
				return static_cast<uint32>(UniformSize);
			}

			const size_t PushConstantSize = SizeLayout->getSize(slang::ParameterCategory::PushConstantBuffer);
			if (PushConstantSize != SLANG_UNKNOWN_SIZE && PushConstantSize != SLANG_UNBOUNDED_SIZE)
			{
				return static_cast<uint32>(PushConstantSize);
			}

			return 0;
		}

		auto CollectPushConstantOffsets(
			slang::VariableLayoutReflection* VariableLayout,
			EShaderStageFlags StageFlags,
			std::unordered_map<std::string, FPushConstantRange>& OutPushConstantRanges
		) -> void
		{
			if (!VariableLayout)
			{
				return;
			}

			slang::TypeLayoutReflection* TypeLayout = VariableLayout->getTypeLayout();
			if (!TypeLayout)
			{
				return;
			}

			if (VariableLayout->getCategory() == slang::ParameterCategory::PushConstantBuffer)
			{
				const size_t Offset = VariableLayout->getOffset(slang::ParameterCategory::PushConstantBuffer);
				const uint32 Size = ResolvePushConstantByteSize(TypeLayout);
				if (Offset != SLANG_UNKNOWN_SIZE
					&& Offset != SLANG_UNBOUNDED_SIZE
					&& Size > 0)
				{
					const std::string Name = VariableLayout->getName() ? VariableLayout->getName() : "";
					OutPushConstantRanges[Name] = FPushConstantRange{
						StageFlags,
						static_cast<uint32>(Offset),
						Size
					};
				}
			}

			for (unsigned FieldIndex = 0; FieldIndex < TypeLayout->getFieldCount(); ++FieldIndex)
			{
				CollectPushConstantOffsets(TypeLayout->getFieldByIndex(FieldIndex), StageFlags, OutPushConstantRanges);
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

		auto AppendPushConstantRange(FShaderReflectionData& OutReflection, FPushConstantRange Range) -> void
		{
			const auto FoundIt = std::ranges::find_if(OutReflection.PushConstantRanges, [&Range](const FPushConstantRange& ExistingRange) {
				return ExistingRange.Offset == Range.Offset && ExistingRange.Size == Range.Size;
			});
			if (FoundIt == OutReflection.PushConstantRanges.end())
			{
				OutReflection.PushConstantRanges.push_back(Range);
				return;
			}

			FoundIt->StageFlags |= Range.StageFlags;
		}

		auto CollectUsedPushConstantVariableNamesFromSpirv(std::span<const uint32> SpirvWords, std::unordered_set<std::string>& OutNames) -> bool
		{
			OutNames.clear();
			if (SpirvWords.size() < 5)
			{
				return false;
			}

			constexpr uint32 SpvMagicNumber = 0x07230203u;
			constexpr uint16 OpName = 5u;
			constexpr uint16 OpVariable = 59u;
			constexpr uint32 StorageClassPushConstant = 9u;

			std::unordered_map<uint32, std::string> DebugNames;
			std::unordered_set<uint32> PushConstantVariableIds;

			for (size_t WordIndex = 5; WordIndex < SpirvWords.size();)
			{
				const uint32 InstructionWord = SpirvWords[WordIndex];
				const uint16 WordCount = static_cast<uint16>(InstructionWord >> 16);
				const uint16 Opcode = static_cast<uint16>(InstructionWord & 0xffffu);
				if (WordCount == 0 || WordIndex + WordCount > SpirvWords.size())
				{
					return false;
				}

				switch (Opcode)
				{
				case OpName:
				{
					if (WordCount >= 3)
					{
						const uint32 TargetId = SpirvWords[WordIndex + 1];
						const char* NameChars = reinterpret_cast<const char*>(SpirvWords.data() + WordIndex + 2);
						DebugNames[TargetId] = NameChars ? std::string(NameChars) : std::string();
					}
					break;
				}
				case OpVariable:
				{
					if (WordCount >= 4)
					{
						const uint32 ResultId = SpirvWords[WordIndex + 2];
						const uint32 StorageClass = SpirvWords[WordIndex + 3];
						if (StorageClass == StorageClassPushConstant)
						{
							PushConstantVariableIds.insert(ResultId);
						}
					}
					break;
				}
				default:
					break;
				}

				WordIndex += WordCount;
			}

			if (SpirvWords[0] != SpvMagicNumber)
			{
				return false;
			}

			for (const uint32 VariableId : PushConstantVariableIds)
			{
				if (const auto FoundIt = DebugNames.find(VariableId); FoundIt != DebugNames.end())
				{
					OutNames.insert(FoundIt->second);
				}
			}

			return !PushConstantVariableIds.empty();
		}

		auto AppendUsedPushConstantRanges(
			const std::unordered_map<std::string, FPushConstantRange>& PushConstantRanges,
			std::span<const uint32> SpirvWords,
			FShaderReflectionData& OutReflection
		) -> void
		{
			std::unordered_set<std::string> UsedVariableNames;
			const bool bHasPushConstantVariables = CollectUsedPushConstantVariableNamesFromSpirv(SpirvWords, UsedVariableNames);
			if (!bHasPushConstantVariables)
			{
				return;
			}

			if (UsedVariableNames.empty())
			{
				for (const auto& [Name, Range] : PushConstantRanges)
				{
					AppendPushConstantRange(OutReflection, Range);
				}
				return;
			}

			for (const std::string& UsedName : UsedVariableNames)
			{
				if (const auto FoundIt = PushConstantRanges.find(UsedName); FoundIt != PushConstantRanges.end())
				{
					AppendPushConstantRange(OutReflection, FoundIt->second);
				}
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
			case slang::BindingType::PushConstant:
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
			const std::unordered_map<std::string, FPushConstantRange>& PushConstantRanges,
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
                        Binding.ConstantBufferSize = ResolvePushConstantByteSize(Leaf);
                        auto* Data = Leaf;
                        if (Leaf->getKind() == slang::TypeReflection::Kind::ConstantBuffer || Leaf->getKind() == slang::TypeReflection::Kind::ParameterBlock)
                            Data = Leaf->getElementTypeLayout();
                        if (!Data || Data->getFieldCount() > 2048) return std::unexpected("Unsupported constant-buffer layout");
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
				case slang::BindingType::PushConstant:
				{
					slang::TypeLayoutReflection* LeafTypeLayout = TypeLayout->getBindingRangeLeafTypeLayout(BindingRangeIndex);
					const uint32 Size = ResolvePushConstantByteSize(LeafTypeLayout);
					if (Size == 0)
					{
						return std::unexpected(std::format("Shader parameter '{}' has an unsupported push constant size.", (std::string(BindingName))));
					}

					FPushConstantRange Range{
						StageFlags,
						0,
						Size
					};
					if (const auto FoundIt = PushConstantRanges.find(BindingName); FoundIt != PushConstantRanges.end())
					{
						Range.Offset = FoundIt->second.Offset;
						Range.Size = FoundIt->second.Size;
					}
					AppendPushConstantRange(OutReflection, Range);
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
			std::span<const uint32> SpirvWords,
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
			std::unordered_map<std::string, FPushConstantRange> PushConstantRanges;
			CollectPushConstantOffsets(ProgramLayout->getGlobalParamsVarLayout(), StageFlags, PushConstantRanges);
			CollectPushConstantOffsets(EntryPointReflection->getVarLayout(), StageFlags, PushConstantRanges);

			if (auto Result = ExtractBindingsFromTypeLayout(ProgramLayout->getGlobalParamsTypeLayout(), StageFlags, PushConstantRanges, Metadata, OutReflection); !Result)
			{
				return Result;
			}
			if (auto Result = ExtractBindingsFromTypeLayout(EntryPointReflection->getTypeLayout(), StageFlags, PushConstantRanges, Metadata, OutReflection); !Result)
			{
				return Result;
			}

			AppendUsedPushConstantRanges(PushConstantRanges, SpirvWords, OutReflection);
			for (auto& Binding : OutReflection.ResourceBindings)
				if (Binding.ArraySize == 1)
					Binding.StaticUniform = FRHIShaderStaticSlotLayout::GetInstanceCullingMember(Binding.Name, Binding.Type);
			OutReflection.StaticSlotLayoutId = FRHIShaderStaticSlotLayout::ExpectedIdForReflection(OutReflection);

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
		FShaderCode& OutCompiledShader) -> FShaderOperationResult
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
		OutCompiledShader.CodeHash = FXxHash128::HashBuffer(OutCompiledShader.Code);

		std::vector<uint32> SpirvWords(OutCompiledShader.Code.size() / sizeof(uint32));
		std::memcpy(SpirvWords.data(), OutCompiledShader.Code.data(), OutCompiledShader.Code.size());

		if (auto Result = BuildReflectionData(ProgramLayout, Metadata.get(), SpirvWords, 0, OutCompiledShader.Frequency, OutCompiledShader.Reflection); !Result)
		{
			Result.error() = std::format("Shader entry point '{}': {}", OutCompiledShader.SourceEntryPoint, Result.error());
			return Result;
		}

		return {};
	}

	FShaderCompilerOutput FSlangShaderCompiler::CompileModule(
		slang::IModule* Module, const FShaderCompileOptions& Options)
	{
		FShaderCompilerOutput Output;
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

		Output.CompiledShaders.resize(EntryPointCount);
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

			if (auto Result = FillCompiledShaderOutput(ComposedProgram, Options.VirtualShaderPath, EntryPoints[Index].c_str(), Options.Frequencies[Index], Output.CompiledShaders[Index]); !Result)
			{
				Output.AddError(std::move(Result.error()));
				return Output;
			}
			if ((Options.Frequencies[Index] == EShaderFrequency::Vertex || Options.Frequencies[Index] == EShaderFrequency::Fragment)
				&& std::ranges::any_of(Options.Macros, [](const auto& M) { return M.Name == "DURIN_STAGE_PARAMETER_SPACES" && M.Value == "1"; }))
			{
				if (auto Result = ShaderFormat::ApplyGraphicsStageParameterSpaces(Output.CompiledShaders[Index]); !Result)
				{ Output.AddError(Result.error()); return Output; }
			}
			if (Options.Target == MetalShaderTarget)
			{
				for (const auto& Binding : Output.CompiledShaders[Index].Reflection.ResourceBindings)
				{
					if (!IsTexelBufferBinding(Binding.Type)) continue;
					Output.AddError(std::format("Metal does not support texel buffer '{}'", Binding.Name));
					return Output;
				}
				if (auto Result = TranslateMetalShader(Output.CompiledShaders[Index]); !Result)
				{
					Output.AddError(std::move(Result.error()));
					return Output;
				}
			}
		}

		Output.Status = EShaderBuildStatus::Ok;
		return Output;
	}

	FShaderCompilerOutput FSlangShaderCompiler::Compile(
		std::string_view ShaderSourceFilePath,
		const FShaderCompileOptions& Options)
	{
		auto GlobalSession = GlobalSessions.Acquire();
		FShaderCompilerOutput Output;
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

	FShaderCompilerOutput FSlangShaderCompiler::CompileSource(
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
				return FShaderCompilerOutput::Failure(Result.error());
			Slang::ComPtr<slang::IBlob> Diagnostics;
			auto* Module = Session->loadModuleFromSourceString(Name.c_str(), Path.c_str(), Text.c_str(), Diagnostics.writeRef());
			if (!Module)
				return FShaderCompilerOutput::Failure(FormatSlangDiagnostic("Module", Diagnostics ? static_cast<const char*>(Diagnostics->getBufferPointer()) : ""));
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
