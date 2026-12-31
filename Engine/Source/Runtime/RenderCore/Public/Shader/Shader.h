#pragma once

#include "CoreMinimal.h"
#include "ShaderCore.h"

#include "Shader/ShaderDiagnostics.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Serialization/SharedByteBuffer.h"
#include "Shader/ShaderMapContent.h"
#include "Shader/ShaderParameterMetadata.h"
#include "Shader/ShaderParameterSchema.h"
#include "Hash/XxHash.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"

#if DURIN_WITH_EDITOR
#include "ShaderCompilerCore.h"
#endif

namespace Durin
{
	class FRHIComputeCommandList;
	class FShaderType;
	class FShader;
	class FShaderMapBase;
	class FMemoryReader;
	class FMemoryWriter;
	class FVertexFactoryType;

	// Identifies the shader type and permutation being compiled or instantiated.
	struct FShaderPermutationParameters
	{
		const FShaderType* ShaderType = nullptr;
		std::string_view VirtualShaderPath;
		std::string_view EntryPoint;
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		FShaderTargetIdentity Target;
		uint32 PermutationId = 0;
		const FVertexFactoryType* VertexFactoryType = nullptr;
	};

	struct FShaderCompiledShaderInitializerType;
	using FShaderFactoryFunction = std::unique_ptr<FShader> (*)(FShaderCompiledShaderInitializerType&&);

	using FShouldCompilePermutationFunction = bool (*)(const FShaderPermutationParameters& Parameters);
#if DURIN_WITH_EDITOR
	using FModifyCompilationEnvironmentFunction = void (*)(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& CompileOptions);
#endif

	struct FShaderTypeCallbacks
	{
		FShouldCompilePermutationFunction ShouldCompilePermutation = nullptr;
#if DURIN_WITH_EDITOR
		FModifyCompilationEnvironmentFunction ModifyCompilationEnvironment = nullptr;
#endif
	};

	enum class EShaderTypeCategory : uint8 { Ordinary, Global, Material, MeshMaterial };

	// Registers a shader class's source, entry point, stage, and construction hooks.
	class FShaderType
	{
	public:
		RENDERCORE_API FShaderType(
			std::string_view InName,
			std::string_view InVirtualShaderPath,
			EShaderFrequency InFrequency,
			std::string_view InEntryPoint,
			std::string_view InDebugName = {},
			FShaderFactoryFunction InFactory = nullptr,
			FShaderTypeCallbacks InTypeCallbacks = {},
			const FShaderParametersMetadata* InParametersMetadata = nullptr,
			EShaderTypeCategory InCategory = EShaderTypeCategory::Ordinary
		);

		RENDERCORE_API ~FShaderType();

		FShaderType(const FShaderType&) = delete;
		auto operator=(const FShaderType&) -> FShaderType& = delete;

		auto GetName() const -> std::string_view { return Name; }
		auto GetCategory() const -> EShaderTypeCategory { return Category; }
		auto GetFName() const -> FName { return TypeName; }
		auto GetVirtualShaderPath() const -> std::string_view { return VirtualShaderPath; }
		auto GetFrequency() const -> EShaderFrequency { return Frequency; }
		auto GetEntryPoint() const -> std::string_view { return EntryPoint; }
		auto GetDebugName() const -> std::string_view { return DebugName; }
		RENDERCORE_API auto GetParameterLayout() const -> std::expected<const FRegisteredShaderParameters*, std::string>;
#if DURIN_WITH_EDITOR
		RENDERCORE_API auto BindParameters(const FShaderCompilerOutput& Output) const
			-> std::expected<FShaderBindingContent, std::string>;
#endif
		auto GetParametersMetadata() const -> const FShaderParametersMetadata* { return ParametersMetadata; }
		auto GetParameterMetadata() const -> std::span<const FShaderParameterMemberMetadata>
		{
			return ParametersMetadata ? ParametersMetadata->Members : std::span<const FShaderParameterMemberMetadata>{};
		}

		RENDERCORE_API auto ShouldCompilePermutation(const FShaderPermutationParameters& Parameters) const -> bool;
#if DURIN_WITH_EDITOR
		RENDERCORE_API auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& CompileOptions) const -> void;
		// Idempotent parameter policy shared by direct, prepared and Cook requests.
		RENDERCORE_API auto ApplyParameterCompilationEnvironment(FShaderCompileOptions& CompileOptions) const -> void;
#endif

		RENDERCORE_API static auto GetTypeList() -> const std::vector<const FShaderType*>&;

	private:
		friend class FShaderMapBase;
		auto CreateShaderInstance(FShaderMapBase& ShaderMap, const FShaderMapEntry& Entry, FResolvedShaderBindings Bindings) const
			-> std::expected<std::unique_ptr<FShader>, std::string>;
		std::unique_ptr<const FRegisteredShaderParameters> ParameterLayout;
		std::string ParameterLayoutError;
		std::string Name;
		FName TypeName;
		std::string VirtualShaderPath;
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		std::string EntryPoint;
		std::string DebugName;
		const FShaderParametersMetadata* ParametersMetadata = nullptr;
		EShaderTypeCategory Category;
		FShaderFactoryFunction Factory = nullptr;
		FShaderTypeCallbacks Callbacks;
	};

	struct FShaderCompiledShaderInitializerType
	{
		FShaderMapBase& ShaderMap;
		const FShaderMapEntry& Entry;
		FResolvedShaderBindings Bindings;
		FShaderOperationResult Status;
	};

	// Represents one typed shader instance backed by a compiled RHI shader.
	class FShader
	{
	public:
		using CompiledShaderInitializerType = FShaderCompiledShaderInitializerType;
		RENDERCORE_API explicit FShader(CompiledShaderInitializerType&& Initializer);
		virtual ~FShader() = default;

		auto GetType() const -> const FShaderType* { return Type; }
		auto GetShaderMap() const -> FShaderMapBase* { return ShaderMap; }
		auto GetResourceIndex() const -> uint32 { return ResourceIndex; }
		auto GetBindings() const -> const FShaderParameterBindings& { return Bindings; }

		RENDERCORE_API auto GetOrCreateRHIShader(bool bRequired = true) -> FRHIShader*;

	private:
		const FShaderType* Type;
		FShaderMapBase* ShaderMap;
		FShaderParameterBindings Bindings;
		uint32 ResourceIndex;
#if DURIN_WITH_EDITOR
		friend class FShaderMapBase;
		FShaderBindingContent ArchiveBindings;
#endif
	};

	template<typename ShaderType>
	auto CreateDefaultShaderInstance(FShaderCompiledShaderInitializerType&& Initializer) -> std::unique_ptr<FShader>
	{
		return std::make_unique<ShaderType>(std::move(Initializer));
	}

	template<typename ShaderType>
	auto MakeShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		std::string_view InDebugName = {},
		const FShaderParametersMetadata* InParametersMetadata = nullptr
	) -> FShaderType
	{
		return FShaderType(
			InName,
			InVirtualShaderPath,
			InFrequency,
			InEntryPoint,
			InDebugName,
			&CreateDefaultShaderInstance<ShaderType>,
			{},
			InParametersMetadata
		);
	}

	template<ERHIBindingType BindingType>
	struct TShaderParameterCppType;

	template<>
	struct TShaderParameterCppType<ERHIBindingType::Texture>
	{
		static constexpr auto MemberType = EShaderParameterType::Texture;
		using Type = FRHITexture*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::Sampler>
	{
		static constexpr auto MemberType = EShaderParameterType::Sampler;
		using Type = FRHISampler*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::UniformBuffer>
	{
		static constexpr auto MemberType = EShaderParameterType::UniformBuffer;
		using Type = FRHIUniformBufferRange;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::BufferSRV>
	{
		static constexpr auto MemberType = EShaderParameterType::BufferSRV;
		using Type = FRHIShaderResourceView*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::BufferUAV>
	{
		static constexpr auto MemberType = EShaderParameterType::BufferUAV;
		using Type = FRHIUnorderedAccessView*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::TexelBufferSRV>
	{
		static constexpr auto MemberType = EShaderParameterType::TexelBufferSRV;
		using Type = FRHIShaderResourceView*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::TexelBufferUAV>
	{
		static constexpr auto MemberType = EShaderParameterType::TexelBufferUAV;
		using Type = FRHIUnorderedAccessView*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::StorageImage>
	{
		static constexpr auto MemberType = EShaderParameterType::StorageImage;
		using Type = FRHIUnorderedAccessView*;
	};

	template<typename MemberType, typename ExpectedType>
	struct TShaderParameterArrayInfo
	{
		static constexpr bool IsValid = false;
		static constexpr uint32 Size = 1;
	};

	template<typename ElementType, size_t ArraySize, typename ExpectedType>
	struct TShaderParameterArrayInfo<std::array<ElementType, ArraySize>, ExpectedType>
	{
		static constexpr bool IsValid = std::same_as<ElementType, ExpectedType>;
		static constexpr uint32 Size = static_cast<uint32>(ArraySize);
	};

	template<ERHIBindingType BindingType, typename MemberType,
		bool bOptional = false>
	consteval auto MakeShaderParameterMemberMetadata(const char* Name, uint32 Offset) -> FShaderParameterMemberMetadata
	{
		using FExpectedType = typename TShaderParameterCppType<BindingType>::Type;
		constexpr bool bScalar = std::same_as<MemberType, FExpectedType>
			|| (BindingType == ERHIBindingType::Texture && std::same_as<MemberType, FRHIShaderResourceView*>);
		constexpr bool bArray =
			TShaderParameterArrayInfo<MemberType, FExpectedType>::IsValid;
		static_assert(bScalar || bArray,
			"Shader parameter member type does not match binding type");
		constexpr uint32 ArraySize = bScalar ? 1u
			: TShaderParameterArrayInfo<MemberType, FExpectedType>::Size;
		return FShaderParameterMemberMetadata{
			.Name = Name,
			.Offset = Offset,
			.Size = static_cast<uint32>(sizeof(MemberType)),
			.ArraySize = ArraySize,
			.Type = TShaderParameterCppType<BindingType>::MemberType,
			.bOptional = bOptional
		};
	}

	template<typename ShaderClass>
	auto GetShaderParametersMetadataOrNull() -> const FShaderParametersMetadata*
	{
		if constexpr (requires { ShaderClass::FParameters::GetStructMetadata(); })
			return ShaderClass::FParameters::GetStructMetadata();
		else
			return nullptr;
	}

	template<int Index>
	struct TShaderParameterTag {};

	template<typename Parameters, int First, int... Indices>
	auto GetShaderStructMetadata(const char* Name, std::integer_sequence<int, Indices...>) -> const FShaderParametersMetadata*
	{
		static const std::array<FShaderParameterMemberMetadata, sizeof...(Indices)> Members{
			Parameters::GetShaderParameterMemberMetadata(TShaderParameterTag<First + Indices>{})...};
		static const auto Metadata = MakeInlineShaderParametersMetadata<Parameters>(Name, Members);
		return &Metadata;
	}

	// Resolves parameter values without allocating views or retaining resources.
	RENDERCORE_API auto ResolveShaderParameterResources(const FShaderParametersMetadata& Metadata,
		const FShaderParameterBindings& Bindings, const void* Data)
		-> std::vector<FRHIShaderParameterResource>;

	RENDERCORE_API auto SetShaderParametersImpl(FRHIComputeCommandList& Commands, FShader& Shader,
		std::span<const std::byte> Parameters) -> void;

	#define PRIVATE_SHADER_PARAMETER(MemberType, MemberName, BindingTypeValue, OptionalValue) \
		MemberType MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<BindingTypeValue, decltype(FParameters::MemberName), OptionalValue>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define PRIVATE_SHADER_PARAMETER_ARRAY(MemberType, MemberName, ArrayCount, BindingTypeValue, OptionalValue) \
		std::array<MemberType, ArrayCount> MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<BindingTypeValue, decltype(FParameters::MemberName), OptionalValue>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define DURIN_MATERIAL_PARAMETER(MemberName, SlangType, BindingType, Optional) \
		PRIVATE_MATERIAL_PARAMETER(MemberName, BindingType, Optional)

	#define PRIVATE_MATERIAL_PARAMETER(MemberName, BindingType, Optional, ...) \
		typename TShaderParameterCppType<ERHIBindingType::BindingType>::Type MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			auto Member = MakeShaderParameterMemberMetadata<ERHIBindingType::BindingType, decltype(FParameters::MemberName), Optional>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
			__VA_ARGS__ \
			return Member; \
		}

	#define BEGIN_NAMED_SHADER_PARAMETERS(StructName) \
	public: \
		struct FParameters { \
			static constexpr const char* ParameterStructName = StructName; \
			static constexpr int FirstField = __COUNTER__ + 1;

	#define BEGIN_SHADER_PARAMETERS() BEGIN_NAMED_SHADER_PARAMETERS("FParameters")

	#define SHADER_PARAMETER_TEXTURE(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITexture*, MemberName, ERHIBindingType::Texture, false)

	#define SHADER_PARAMETER_TEXTURE_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITexture*, MemberName, ERHIBindingType::Texture, true)

	#define SHADER_PARAMETER_TEXTURE_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHITexture*, MemberName, ArrayCount, ERHIBindingType::Texture, false)

	// Explicit views preserve exact subresource ranges in ordinary typed submission.
	#define SHADER_PARAMETER_TEXTURE_VIEW(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIShaderResourceView*, MemberName, ERHIBindingType::Texture, false)

	#define SHADER_PARAMETER_STORAGE_IMAGE_VIEW(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUnorderedAccessView*, MemberName, ERHIBindingType::StorageImage, false)

	#define SHADER_PARAMETER_SAMPLER(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHISampler*, MemberName, ERHIBindingType::Sampler, false)

	#define SHADER_PARAMETER_SAMPLER_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHISampler*, MemberName, ERHIBindingType::Sampler, true)

	#define SHADER_PARAMETER_SAMPLER_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHISampler*, MemberName, ArrayCount, ERHIBindingType::Sampler, false)

	#define SHADER_PARAMETER_STORAGE_IMAGE(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUnorderedAccessView*, MemberName, ERHIBindingType::StorageImage, false)

	#define SHADER_PARAMETER_STORAGE_IMAGE_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHITexture*, MemberName, ArrayCount, ERHIBindingType::StorageImage, false)

	#define SHADER_PARAMETER_UNIFORM_BUFFER_LAYOUT(MemberName, PayloadType) \
		FRHIUniformBufferRange MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			auto Member = MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBuffer, decltype(FParameters::MemberName)>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
			Member.ConstantBufferSize = sizeof(PayloadType); Member.ConstantMembers = PayloadType::GetShaderConstantMembers(); return Member; \
		}

	#define SHADER_PARAMETER_UNIFORM_BUFFER(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUniformBufferRange, MemberName, ERHIBindingType::UniformBuffer, false)

	#define SHADER_PARAMETER_UNIFORM_BUFFER_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIUniformBufferRange, MemberName, ArrayCount, ERHIBindingType::UniformBuffer, false)

	#define SHADER_PARAMETER_BUFFER_SRV(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIShaderResourceView*, MemberName, ERHIBindingType::BufferSRV, false)

	#define SHADER_PARAMETER_BUFFER_SRV_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIShaderResourceView*, MemberName, ERHIBindingType::BufferSRV, true)

	#define SHADER_PARAMETER_BUFFER_SRV_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIShaderResourceView*, MemberName, ArrayCount, ERHIBindingType::BufferSRV, false)

	#define SHADER_PARAMETER_BUFFER_UAV(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUnorderedAccessView*, MemberName, ERHIBindingType::BufferUAV, false)

	#define SHADER_PARAMETER_BUFFER_UAV_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUnorderedAccessView*, MemberName, ERHIBindingType::BufferUAV, true)

	#define SHADER_PARAMETER_BUFFER_UAV_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIUnorderedAccessView*, MemberName, ArrayCount, ERHIBindingType::BufferUAV, false)

	#define SHADER_PARAMETER_TEXEL_BUFFER_SRV(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIShaderResourceView*, MemberName, ERHIBindingType::TexelBufferSRV, false)

	#define SHADER_PARAMETER_TEXEL_BUFFER_SRV_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIShaderResourceView*, MemberName, ERHIBindingType::TexelBufferSRV, true)

	#define SHADER_PARAMETER_TEXEL_BUFFER_SRV_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIShaderResourceView*, MemberName, ArrayCount, ERHIBindingType::TexelBufferSRV, false)

	#define SHADER_PARAMETER_TEXEL_BUFFER_UAV(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUnorderedAccessView*, MemberName, ERHIBindingType::TexelBufferUAV, false)

	#define SHADER_PARAMETER_TEXEL_BUFFER_UAV_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHIUnorderedAccessView*, MemberName, ERHIBindingType::TexelBufferUAV, true)

	#define SHADER_PARAMETER_TEXEL_BUFFER_UAV_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIUnorderedAccessView*, MemberName, ArrayCount, ERHIBindingType::TexelBufferUAV, false)

	#define END_SHADER_PARAMETERS() \
			static auto GetStructMetadata() -> const FShaderParametersMetadata* \
			{ \
				return GetShaderStructMetadata<FParameters, FirstField>(ParameterStructName, \
					std::make_integer_sequence<int, __COUNTER__ - FirstField>{}); \
			} \
		};

	#define SHADER_PARAMETER_STRUCT_INCLUDE(ParameterOwner, MemberName) \
		ParameterOwner::FParameters MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return {.Name = #MemberName, .Offset = offsetof(FParameters, MemberName), .Size = sizeof(MemberName), \
				.Type = EShaderParameterType::StructInclude, .StructMetadata = ParameterOwner::FParameters::GetStructMetadata()}; \
		}

	#define DURIN_DECLARE_SHADER_NAMED(ShaderClass, SuperClass, TypeNameLiteral, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		explicit ShaderClass(FShaderCompiledShaderInitializerType&& Initializer) \
			: SuperClass(std::move(Initializer)) \
		{ \
		} \
 \
		static auto GetParametersMetadata() -> const FShaderParametersMetadata* \
		{ \
			return GetShaderParametersMetadataOrNull<ShaderClass>(); \
		} \
 \
		static auto StaticType() -> FShaderType& \
		{ \
			static FShaderType ShaderType = MakeShaderType<ShaderClass>( \
				TypeNameLiteral, \
				VirtualPathLiteral, \
				FrequencyValue, \
				EntryPointLiteral, \
				{}, \
				GetShaderParametersMetadataOrNull<ShaderClass>() \
			); \
			return ShaderType; \
		}

	#define DURIN_DECLARE_SHADER(ShaderClass, SuperClass, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		DURIN_DECLARE_SHADER_NAMED(ShaderClass, SuperClass, #ShaderClass, VirtualPathLiteral, FrequencyValue, EntryPointLiteral)

	#define DURIN_DECLARE_SHADER_TYPE(ShaderClass, TypeNameLiteral, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		DURIN_DECLARE_SHADER_NAMED(ShaderClass, FShader, TypeNameLiteral, VirtualPathLiteral, FrequencyValue, EntryPointLiteral)

	#define DURIN_DECLARE_SHADER_TYPE_WITH_PARAMETERS(ShaderClass, TypeNameLiteral, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		DURIN_DECLARE_SHADER_NAMED(ShaderClass, FShader, TypeNameLiteral, VirtualPathLiteral, FrequencyValue, EntryPointLiteral)

	class FShaderMapResource final
	{
	public:
		RENDERCORE_API ~FShaderMapResource();
		auto GetNumShaders() const -> uint32 { return static_cast<uint32>(Stages.size()); }
		auto GetStages() const -> std::span<const FShaderCode> { return Stages; }
		auto GetStage(uint32 Index) const -> const FShaderCode& { return Stages[Index]; }

		// The caller retains the resource through use. Shutdown drains users before ReleaseRHI.
		auto GetShader(uint32 Index, bool bRequired = true) const -> FRHIShader*
		{
			check(Index < GetNumShaders());
			auto* Shader = Shaders[Index].load(std::memory_order_acquire);
			return Shader ? Shader : CreateShader(Index, bRequired);
		}

	private:
		friend class FShaderMapBase;
		friend class FShaderCookedLibrary;
		FShaderMapResource(std::vector<FShaderCode> InStages, FShaderCookedLibrary InLibrary);
		const FShaderCookedLibrary Library;
		const std::vector<FShaderCode> Stages;
		auto ReleaseRHI() -> void;
		RENDERCORE_API auto CreateShader(uint32 Index, bool bRequired) const -> FRHIShader*;
		auto ResolveStage(const FShaderCode& Stage) const
			-> std::expected<FShaderCode, std::string>;
		std::unique_ptr<std::atomic<FRHIShader*>[]> Shaders;
	};

	// One lookup domain. Multiple domains may reference the same code and device slot.
	class FShaderMapContent
	{
	public:
		auto GetShader(const FShaderType* Type, uint32 PermutationId = 0) const -> FShader*
		{
			const auto It = Shaders.find({Type, PermutationId});
			return It == Shaders.end() ? nullptr : It->second.get();
		}
		auto GetNumShaders() const -> size_t { return Shaders.size(); }
	private:
		friend class FShaderMapBase;
		std::map<std::pair<const FShaderType*, uint32>, std::unique_ptr<FShader>> Shaders;
	};

	// Maps registered shader types to compiled instances sharing one resource bundle.
	class FShaderMapBase
	{
	public:
		// Construct instances against the destination map. Publish the completed domains together.
		class FBuilder
		{
		public:
			FBuilder(FShaderMapBase& InMap, FShaderTargetIdentity InTarget)
				: Map(InMap), Target(InTarget) {}
#if DURIN_WITH_EDITOR
			RENDERCORE_API auto AddShaderCompilerOutput(const FShaderCompilerOutput& Output)
				-> std::expected<uint32, std::string>;
#endif
			RENDERCORE_API auto AddShader(FShaderMapEntry Entry) -> FShaderOperationResult;
			RENDERCORE_API auto FinalizeContent() -> FShaderOperationResult;
		private:
			friend class FShaderMapBase;
			FShaderMapBase& Map;
			FShaderTargetIdentity Target;
			std::shared_ptr<FShaderMapResource> Shared;
			std::vector<FShaderCode> Resources;
#if DURIN_WITH_EDITOR
			std::map<std::pair<FXxHash128, FXxHash128>, uint32> OutputIndices;
#endif
			FShaderMapContent Content;
			std::map<const FVertexFactoryType*, FShaderMapContent> Mesh;
		};

		RENDERCORE_API FShaderMapBase();
		virtual ~FShaderMapBase() = default;

		auto GetResource() const -> FShaderMapResource* { return Resource.get(); }
		auto GetResourceRef() const -> std::shared_ptr<const FShaderMapResource> { return Resource; }

#if DURIN_WITH_EDITOR
		RENDERCORE_API auto Initialize(
			std::span<const FShaderType* const> ShaderTypes,
			const FShaderCompilerResult& Output,
			const FShaderTargetIdentity& Target) -> FShaderOperationResult;
		RENDERCORE_API auto SaveArchive(FMemoryWriter& Writer, FShaderMapResourceCode& Code,
			const FShaderRuntimeRequest* Request = nullptr) const
			-> FShaderOperationResult;
#endif
		// Keys come from the registered inventory. Each context is consumed before requesting the next.
		RENDERCORE_API auto LoadArchive(FMemoryReader& Reader, const FShaderCookedLibrary& Library,
			std::span<const FShaderMapKey> Keys,
			const std::function<const FShaderBindingContext*(const FShaderMapKey&)>& GetContext = {},
			uint32 MaxDescriptors = INDEX_NONE_U32) -> FShaderOperationResult;
		auto GetContent(const FVertexFactoryType* Factory) const -> const FShaderMapContent*
		{
			if (!Factory) return &Content;
			const auto It = MeshShaderMaps.find(Factory);
			return It == MeshShaderMaps.end() ? nullptr : &It->second;
		}
		auto GetShader(const FShaderType* Type) const -> FShader* { return Content.GetShader(Type); }

		RENDERCORE_API auto Reset() -> void;

	private:
		std::shared_ptr<FShaderMapResource> Resource;
		FShaderMapContent Content;
		std::map<const FVertexFactoryType*, FShaderMapContent> MeshShaderMaps;
	};

	template<typename ShaderType>
	// Non-owning reference. The caller keeps the shader map alive.
	class TShaderRef
	{
	public:
		TShaderRef() = default;

		explicit TShaderRef(ShaderType* InShader) : ShaderContent(InShader) {}

		auto GetResource() const -> FShaderMapResource*
		{
			check(ShaderContent);
			return GetShaderMap()->GetResource();
		}

		auto GetShader() const -> ShaderType* { return ShaderContent; }
		auto GetShaderMap() const -> FShaderMapBase* { return ShaderContent ? ShaderContent->GetShaderMap() : nullptr; }

		auto GetRHIShader(bool bRequired = true) const -> FRHIShader*
		{
			return ShaderContent
				? ShaderContent->GetOrCreateRHIShader(bRequired)
				: nullptr;
		}

		explicit operator bool() const
		{
			return ShaderContent != nullptr;
		}

	private:
		ShaderType* ShaderContent = nullptr;
	};

	template<typename ShaderType>
	auto SetShaderParameters(FRHIComputeCommandList& Commands, const TShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Parameters) -> void
	{
		static_assert(std::is_standard_layout_v<typename ShaderType::FParameters>, "Shader parameter structs must use standard layout");
		require(Shader.GetShader());
		SetShaderParametersImpl(Commands, *Shader.GetShader(), std::as_bytes(std::span{&Parameters, 1}));
	}

#if DURIN_WITH_EDITOR
	RENDERCORE_API auto BuildShaderMapCompileOptions(std::span<const FShaderType* const> ShaderTypes,
		FShaderCompileOptions& Options) -> FShaderOperationResult;
#endif
}
