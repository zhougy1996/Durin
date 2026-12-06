#pragma once

#include "CoreMinimal.h"

#include "Shader/ShaderDiagnostics.h"
#include "Shader/ShaderParameterMap.h"

#include "RenderCoreAPI.h"
#include "RHIResources.h"
#include "RHIShaderParameters.h"
#include "RDG/RDGParameters.h"

#include "ShaderCompilerCore.h"

namespace Durin
{
	class FRHICommandListBase;
	class FShaderType;
	struct FShaderParameterSchema;
	class FShader;
	class FShaderMapBase;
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

	using FShaderFactoryFunction = std::unique_ptr<FShader> (*)(
		const FShaderType* ShaderType,
		FShaderMapBase* ShaderMap,
		const FShaderReflectionData& Reflection
	);

	using FShouldCompilePermutationFunction = bool (*)(const FShaderPermutationParameters& Parameters);
	using FModifyCompilationEnvironmentFunction = void (*)(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& CompileOptions);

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
			FShouldCompilePermutationFunction InShouldCompilePermutation = nullptr,
			FModifyCompilationEnvironmentFunction InModifyCompilationEnvironment = nullptr,
			const FShaderParametersMetadata* InParametersMetadata = nullptr
		);

		RENDERCORE_API ~FShaderType();

		FShaderType(const FShaderType&) = delete;
		auto operator=(const FShaderType&) -> FShaderType& = delete;

		auto GetName() const -> std::string_view { return Name; }
		auto GetFName() const -> FName { return TypeName; }
		auto GetVirtualShaderPath() const -> std::string_view { return VirtualShaderPath; }
		auto GetFrequency() const -> EShaderFrequency { return Frequency; }
		auto GetEntryPoint() const -> std::string_view { return EntryPoint; }
		auto GetDebugName() const -> std::string_view { return DebugName; }
		RENDERCORE_API auto GetParameterSchemaIdentity() const -> std::expected<FXxHash128, std::string>;
		auto GetParametersMetadata() const -> const FShaderParametersMetadata* { return ParametersMetadata; }
		auto GetParameterMetadata() const -> std::span<const FShaderParameterMemberMetadata>
		{
			return ParametersMetadata ? ParametersMetadata->Members : std::span<const FShaderParameterMemberMetadata>{};
		}

		RENDERCORE_API auto CreateShaderInstance(FShaderMapBase* ShaderMap, const FShaderReflectionData& Reflection) const -> std::unique_ptr<FShader>;
		RENDERCORE_API auto ShouldCompilePermutation(const FShaderPermutationParameters& Parameters) const -> bool;
		RENDERCORE_API auto ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& CompileOptions) const -> void;
		// Idempotent parameter policy shared by direct, prepared and Cook requests.
		RENDERCORE_API auto ApplyParameterCompilationEnvironment(FShaderCompileOptions& CompileOptions) const -> void;

		RENDERCORE_API static auto GetTypeList() -> const std::vector<const FShaderType*>&;

	private:
		friend class FShaderParameterBindings;
		std::unique_ptr<const FShaderParameterSchema> ParameterSchema;
		std::string ParameterSchemaError;
		std::vector<FShaderParameterBinding> ParameterHostBindings;
		std::string Name;
		FName TypeName;
		std::string VirtualShaderPath;
		EShaderFrequency Frequency = EShaderFrequency::Vertex;
		std::string EntryPoint;
		std::string DebugName;
		const FShaderParametersMetadata* ParametersMetadata = nullptr;
		FShaderFactoryFunction Factory = nullptr;
		FShouldCompilePermutationFunction ShouldCompilePermutationFn = nullptr;
		FModifyCompilationEnvironmentFunction ModifyCompilationEnvironmentFn = nullptr;
	};

	// Represents one typed shader instance backed by a compiled RHI shader.
	class FShader
	{
	public:
		RENDERCORE_API FShader(const FShaderType* InType, FShaderMapBase* InShaderMap, const FShaderReflectionData& InReflection);
		virtual ~FShader() = default;

		auto GetType() const -> const FShaderType* { return Type; }
		auto GetShaderMap() const -> FShaderMapBase* { return ShaderMap; }
		auto GetReflection() const -> const FShaderReflectionData& { return Reflection; }
		auto GetBindings() const -> const FShaderParameterBindings& { return Bindings; }
		auto GetParameterBindings() const -> std::span<const FShaderParameterBinding> { return Bindings.GetResources(); }

		RENDERCORE_API auto GetOrCreateRHIShader(bool bRequired = true) -> FRHIShader*;
		RENDERCORE_API virtual auto InitializeParameterBindings() -> FShaderOperationResult;

	protected:
		const FShaderType* Type = nullptr;
		FShaderMapBase* ShaderMap = nullptr;
		FShaderReflectionData Reflection;
		FShaderParameterBindings Bindings;
	};

	template<typename ShaderType>
	auto CreateDefaultShaderInstance(
		const FShaderType* InType,
		FShaderMapBase* InShaderMap,
		const FShaderReflectionData& InReflection
	) -> std::unique_ptr<FShader>
	{
		return std::make_unique<ShaderType>(InType, InShaderMap, InReflection);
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
			nullptr,
			nullptr,
			InParametersMetadata
		);
	}

	template<typename ParameterStruct, size_t N>
	constexpr auto MakeInlineShaderParametersMetadata(
		std::string_view StructName,
		const std::array<FShaderParameterMemberMetadata, N>& Members
	) -> FShaderParametersMetadata
	{
		return FShaderParametersMetadata{
			.StructName = StructName.data(),
			.StructSize = sizeof(ParameterStruct),
			.StructAlignment = alignof(ParameterStruct),
			.IncludedParameters = nullptr,
			.Members = Members
		};
	}

	template<typename ShaderClass>
	struct TShaderParametersOwnerTag
	{
	};

	template<ERHIBindingType BindingType>
	struct TShaderParameterCppType;

	template<>
	struct TShaderParameterCppType<ERHIBindingType::Texture>
	{
		using Type = FRHITexture*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::Sampler>
	{
		using Type = FRHISampler*;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::UniformBuffer>
	{
		using Type = FRHIUniformBufferRange;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::UniformBufferDynamic>
	{
		using Type = FRHIUniformBufferRange;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::StorageBuffer>
	{
		using Type = FRHIStorageBufferRange;
	};

	template<>
	struct TShaderParameterCppType<ERHIBindingType::StorageImage>
	{
		using Type = FRHITexture*;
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
		bool bOptional = false, bool bGraphResource = false>
	consteval auto MakeShaderParameterMemberMetadata(const char* Name, uint32 Offset) -> FShaderParameterMemberMetadata
	{
		using FExpectedType = typename TShaderParameterCppType<BindingType>::Type;
		constexpr bool bScalar = std::same_as<MemberType, FExpectedType>
			|| ((BindingType == ERHIBindingType::Texture || BindingType == ERHIBindingType::StorageImage)
				&& std::same_as<MemberType, FRHITextureView*>);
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
			.Type = BindingType,
			.Kind = EShaderParameterMemberKind::Resource,
			.bOptional = bOptional,
			.bGraphResource = bGraphResource
		};
	}

	inline auto GetOwnShaderParametersMetadata(...) -> const FShaderParametersMetadata* { return nullptr; }
	inline auto GetIncludedShaderParametersMetadata(...) -> const FShaderParametersMetadata* { return nullptr; }

	template<typename ShaderClass>
	auto GetOwnShaderParametersMetadataOrNull() -> const FShaderParametersMetadata*
	{
		return GetOwnShaderParametersMetadata(TShaderParametersOwnerTag<ShaderClass>{});
	}

	template<typename ShaderClass>
	auto GetIncludedShaderParametersMetadataOrNull() -> const FShaderParametersMetadata*
	{
		return GetIncludedShaderParametersMetadata(TShaderParametersOwnerTag<ShaderClass>{});
	}

	RENDERCORE_API auto BuildCombinedShaderParametersMetadataStorage(
		std::string_view StructName,
		uint32 StructSize,
		uint32 StructAlignment,
		std::span<const FShaderParameterMemberMetadata> OwnMembers,
		const FShaderParametersMetadata* IncludedParameters
	) -> FShaderParametersMetadataStorage;

	template<typename ShaderClass>
	auto GetShaderParametersMetadataOrNull() -> const FShaderParametersMetadata*
	{
		const FShaderParametersMetadata* OwnParameters = GetOwnShaderParametersMetadataOrNull<ShaderClass>();
		const FShaderParametersMetadata* IncludedParameters = GetIncludedShaderParametersMetadataOrNull<ShaderClass>();
		if (OwnParameters == nullptr)
		{
			return IncludedParameters;
		}

		static const FShaderParametersMetadataStorage Storage = BuildCombinedShaderParametersMetadataStorage(
			OwnParameters->StructName ? OwnParameters->StructName : "FParameters",
			OwnParameters->StructSize,
			OwnParameters->StructAlignment,
			OwnParameters->Members,
			IncludedParameters
		);
		return &Storage.Metadata;
	}

	RENDERCORE_API auto BuildShaderParameterBindings(
		const FShaderParametersMetadata* ParametersMetadata,
		const FShaderReflectionData& Reflection,
		std::vector<FShaderParameterBinding>& OutBindings) -> FShaderOperationResult;

	// Resolves parameter values without allocating views or retaining resources.
	RENDERCORE_API auto ResolveShaderParameterResources(const FShaderParametersMetadata& Metadata,
		std::span<const FShaderParameterBinding> Bindings, const void* Data)
		-> std::vector<FRHIShaderParameterResource>;

	RENDERCORE_API auto PrepareShaderParametersImpl(FRHIShader* Shader,
		const FShaderParametersMetadata& Metadata,
		std::span<const FShaderParameterBinding> Bindings, const void* Data)
		-> std::shared_ptr<const FRHIShaderParameterBatch>;

	RENDERCORE_API auto SetShaderParametersImpl(
		FRHICommandListBase& RHICmdList,
		FRHIShader* RHIShader,
		const FShaderParametersMetadata& ParametersMetadata,
		std::span<const FShaderParameterBinding> ParameterBindings,
		const void* ParameterData
	) -> void;

	RENDERCORE_API auto SetRDGShaderParametersImpl(
		FRHICommandListBase& RHICmdList,
		FRHIShader* RHIShader,
		std::string_view ShaderName,
		EShaderFrequency ShaderFrequency,
		const FShaderParameterBindings& ParameterBindings,
		const FRDGParametersMetadata* GraphMetadata,
		const FShaderParametersMetadata* OrdinaryParametersMetadata,
		const void* ParameterData
	) -> void;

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

	#define MATERIAL_PARAMETER(Owner, MemberName, SlangType, Reflected, Runtime, Optional, Usage) \
		typename TShaderParameterCppType<ERHIBindingType::Runtime>::Type MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			auto Member = MakeShaderParameterMemberMetadata<ERHIBindingType::Runtime, decltype(FParameters::MemberName), Optional>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
			Member.ShaderType = #SlangType; Member.OwnerName = #Owner; \
			Member.Scope = EShaderParameterBindingScope::Usage; return Member; \
		}

	#define BEGIN_SHADER_PARAMETERS(ShaderClass) \
	private: \
		using FShaderParametersOwner = ShaderClass; \
		template<int Index> struct TShaderParameterTag {}; \
		static constexpr int ShaderParameterCounterBegin = __COUNTER__; \
	public: \
		struct FParameters {

	// A draw may select among pass-declared inputs after a producer publishes its result.
	struct FPassShaderTexture
	{
		const FRDGTextureParameter* Field = nullptr;
		FRHITexture* External = nullptr;

		FPassShaderTexture() = default;
		FPassShaderTexture(FRHITexture* Texture) : External(Texture) {}
		FPassShaderTexture(const FTextureRHIRef& Texture) : External(Texture.GetReference()) {}
		static auto FromPass(const FRDGTextureParameter& Input) -> FPassShaderTexture
		{
			FPassShaderTexture Result;
			if (Input.Texture) Result.Field = &Input;
			return Result;
		}
		explicit operator bool() const { return Field || External; }
		auto GetExtent() const -> FIntPoint
		{
			if (!Field) return External ? FIntPoint(External->GetSizeX(), External->GetSizeY()) : FIntPoint(0, 0);
			const auto Extent = Field->Texture->Desc.Extent;
			const auto Shift = std::min(Field->Range.FirstMip, 31u);
			return FIntPoint(std::max(1u, static_cast<uint32>(Extent.x) >> Shift), std::max(1u, static_cast<uint32>(Extent.y) >> Shift));
		}
	};

	#define BEGIN_PASS_SHADER_PARAMETERS(ShaderClass) \
		BEGIN_SHADER_PARAMETERS(ShaderClass) \
		using FSelectedPassBindings = void;

	#define PRIVATE_PASS_SHADER_RESOURCE(MemberName, FieldType, BindingType) \
		FieldType MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return {.Name = #MemberName, .Offset = offsetof(FParameters, MemberName), .Size = sizeof(FieldType), \
				.Type = BindingType, .bGraphResource = true}; \
		}

	#define PASS_SHADER_TEXTURE(Member) PRIVATE_PASS_SHADER_RESOURCE(Member, FPassShaderTexture, ERHIBindingType::Texture)
	#define PASS_SHADER_STORAGE_IMAGE(Member) PRIVATE_PASS_SHADER_RESOURCE(Member, FPassShaderTexture, ERHIBindingType::StorageImage)
	#define PASS_SHADER_BUFFER_SRV(Member) PRIVATE_PASS_SHADER_RESOURCE(Member, const FRDGBufferAccess*, ERHIBindingType::StorageBuffer)

	RENDERCORE_API auto SetPassShaderParametersImpl(FRHICommandListBase& Commands, FRHIShader* Shader, std::string_view ShaderName,
		EShaderFrequency Frequency, std::span<const FShaderParameterBinding> Bindings, std::span<const std::byte> Data) -> void;

	#define SHADER_PARAMETER_TEXTURE(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITexture*, MemberName, ERHIBindingType::Texture, false)

	#define SHADER_PARAMETER_TEXTURE_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITexture*, MemberName, ERHIBindingType::Texture, true)

	#define SHADER_PARAMETER_TEXTURE_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHITexture*, MemberName, ArrayCount, ERHIBindingType::Texture, false)

	// Explicit views preserve exact subresource ranges in ordinary typed submission.
	#define SHADER_PARAMETER_TEXTURE_VIEW(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITextureView*, MemberName, ERHIBindingType::Texture, false)

	#define SHADER_PARAMETER_STORAGE_IMAGE_VIEW(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITextureView*, MemberName, ERHIBindingType::StorageImage, false)

	#define SHADER_PARAMETER_GRAPH_TEXTURE(MemberName, ...) \
		FRHITexture* MemberName = nullptr; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			auto Member = MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, decltype(FParameters::MemberName), false, true>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
			Member.ShaderType = "" __VA_ARGS__; return Member; \
		}

	#define SHADER_PARAMETER_GRAPH_TEXTURE_ARRAY(MemberName, ArrayCount) \
		std::array<FRHITexture*, ArrayCount> MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::Texture, decltype(FParameters::MemberName), false, true>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
		}

	#define SHADER_PARAMETER_SAMPLER(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHISampler*, MemberName, ERHIBindingType::Sampler, false)

	#define SHADER_PARAMETER_SAMPLER_OPTIONAL(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHISampler*, MemberName, ERHIBindingType::Sampler, true)

	#define SHADER_PARAMETER_SAMPLER_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHISampler*, MemberName, ArrayCount, ERHIBindingType::Sampler, false)

	#define SHADER_PARAMETER_STORAGE_IMAGE(MemberName) \
		PRIVATE_SHADER_PARAMETER(FRHITexture*, MemberName, ERHIBindingType::StorageImage, false)

	#define SHADER_PARAMETER_STORAGE_IMAGE_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHITexture*, MemberName, ArrayCount, ERHIBindingType::StorageImage, false)

	#define SHADER_PARAMETER_GRAPH_STORAGE_IMAGE(MemberName, ...) \
		FRHITexture* MemberName = nullptr; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			auto Member = MakeShaderParameterMemberMetadata<ERHIBindingType::StorageImage, decltype(FParameters::MemberName), false, true>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
			Member.ShaderType = "" __VA_ARGS__; return Member; \
		}

	#define SHADER_PARAMETER_UNIFORM_BUFFER_LAYOUT(MemberName, PayloadType, BindingTypeValue) \
		FRHIUniformBufferRange MemberName{}; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			auto Member = MakeShaderParameterMemberMetadata<BindingTypeValue, decltype(FParameters::MemberName), false>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
			Member.ConstantBufferSize = sizeof(PayloadType); Member.ConstantMembers = PayloadType::GetShaderConstantMembers(); return Member; \
		}

	#define SHADER_PARAMETER_UNIFORM_BUFFER(MemberName) \
		FRHIUniformBufferRange MemberName; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBuffer, decltype(FParameters::MemberName)>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define SHADER_PARAMETER_UNIFORM_BUFFER_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIUniformBufferRange, MemberName, ArrayCount, ERHIBindingType::UniformBuffer, false)

	#define SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC(MemberName) \
		FRHIUniformBufferRange MemberName; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic, decltype(FParameters::MemberName)>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC_OPTIONAL(MemberName) \
		FRHIUniformBufferRange MemberName; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::UniformBufferDynamic, decltype(FParameters::MemberName), true>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define SHADER_PARAMETER_UNIFORM_BUFFER_DYNAMIC_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIUniformBufferRange, MemberName, ArrayCount, ERHIBindingType::UniformBufferDynamic, false)

	#define SHADER_PARAMETER_STORAGE_BUFFER(MemberName) \
		FRHIStorageBufferRange MemberName; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::StorageBuffer, decltype(FParameters::MemberName)>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define SHADER_PARAMETER_STORAGE_BUFFER_OPTIONAL(MemberName) \
		FRHIStorageBufferRange MemberName; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::StorageBuffer, decltype(FParameters::MemberName), true>( \
				#MemberName, \
				static_cast<uint32>(offsetof(FParameters, MemberName)) \
			); \
		}

	#define SHADER_PARAMETER_STORAGE_BUFFER_ARRAY(MemberName, ArrayCount) \
		PRIVATE_SHADER_PARAMETER_ARRAY(FRHIStorageBufferRange, MemberName, ArrayCount, ERHIBindingType::StorageBuffer, false)

	#define SHADER_PARAMETER_GRAPH_STORAGE_BUFFER(MemberName) \
		FRHIStorageBufferRange MemberName; \
		static auto GetShaderParameterMemberMetadata(TShaderParameterTag<__COUNTER__>) -> FShaderParameterMemberMetadata \
		{ \
			return MakeShaderParameterMemberMetadata<ERHIBindingType::StorageBuffer, decltype(FParameters::MemberName), false, true>( \
				#MemberName, static_cast<uint32>(offsetof(FParameters, MemberName))); \
		}

	#define END_SHADER_PARAMETERS() \
		}; \
	private: \
		static constexpr int ShaderParameterCounterEnd = __COUNTER__; \
		template<int... Indices> \
		static auto BuildShaderParameterMemberMetadata(std::integer_sequence<int, Indices...>) \
			-> std::array<FShaderParameterMemberMetadata, sizeof...(Indices)> \
		{ \
			return {FParameters::GetShaderParameterMemberMetadata(TShaderParameterTag<ShaderParameterCounterBegin + 1 + Indices>{})...}; \
		} \
	public: \
		static auto GetOwnParametersMetadata() -> const FShaderParametersMetadata* \
		{ \
			static_assert(std::is_standard_layout_v<FParameters>, "Shader parameter structs must use standard layout"); \
			static const auto Members = BuildShaderParameterMemberMetadata(std::make_integer_sequence<int, ShaderParameterCounterEnd - ShaderParameterCounterBegin - 1>{}); \
			static const FShaderParametersMetadata ParametersMetadata = MakeInlineShaderParametersMetadata<FParameters>("FParameters", Members); \
			return &ParametersMetadata; \
		} \
 \
		friend auto GetOwnShaderParametersMetadata(TShaderParametersOwnerTag<FShaderParametersOwner>) -> const FShaderParametersMetadata* \
		{ \
			return GetOwnParametersMetadata(); \
		}

	#define INCLUDE_SHADER_PARAMETERS(ParameterOwnerClass) \
		friend auto GetIncludedShaderParametersMetadata(TShaderParametersOwnerTag<FShaderParametersOwner>) -> const FShaderParametersMetadata* \
		{ \
			return GetShaderParametersMetadataOrNull<ParameterOwnerClass>(); \
		}

	#define INCLUDE_SHADER_PARAMETERS_FOR(ShaderClass, ParameterOwnerClass) \
		friend auto GetIncludedShaderParametersMetadata(TShaderParametersOwnerTag<ShaderClass>) -> const FShaderParametersMetadata* \
		{ \
			return GetShaderParametersMetadataOrNull<ParameterOwnerClass>(); \
		}

	#define DURIN_DECLARE_SHADER_NAMED(ShaderClass, SuperClass, TypeNameLiteral, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		ShaderClass(const FShaderType* InType, FShaderMapBase* InShaderMap, const FShaderReflectionData& InReflection) \
			: SuperClass(InType, InShaderMap, InReflection) \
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

	RENDERCORE_API auto MakeShaderCreateDesc(const FShaderCode& CompiledShader) -> FRHIShaderCreateDesc;
	RENDERCORE_API auto MakeShaderCreateDesc(std::shared_ptr<const FShaderCode> Code) -> FRHIShaderCreateDesc;
	RENDERCORE_API auto BuildPipelineLayoutFromReflection(
		std::span<const FShaderReflectionData> ReflectionData,
		FPipelineLayoutDesc& OutPipelineLayout) -> FShaderOperationResult;
	RENDERCORE_API auto BuildPipelineLayoutFromShaders(
		std::span<const FShaderCode> CompiledShaders,
		FPipelineLayoutDesc& OutPipelineLayout) -> FShaderOperationResult;
	// Reports cache occupancy for compiled shader-map resource code.
	struct FShaderMapResourceCacheStats
	{
		uint64 EntryCount = 0;
		uint64 LiveEntryCount = 0;
	};
	RENDERCORE_API auto GetShaderMapResourceCacheStats() -> FShaderMapResourceCacheStats;
	RENDERCORE_API auto ClearShaderMapResourceCache() -> void;

	// Owns compiled shader binaries and lazily creates their RHI resources.
	class FShaderMapResourceCode
	{
	public:
		auto GetNumShaders() const -> uint32 { return static_cast<uint32>(CompiledShaders.size()); }

		auto GetCompiledShader(uint32 ShaderIndex) const -> const FShaderCode&
		{
			check(ShaderIndex < CompiledShaders.size());
			return *CompiledShaders[ShaderIndex];
		}

		auto GetSharedShaderCode(uint32 ShaderIndex) const -> std::shared_ptr<const FShaderCode>
		{
			check(ShaderIndex < CompiledShaders.size());
			return CompiledShaders[ShaderIndex];
		}

		RENDERCORE_API auto AddCompiledShader(const FShaderCode& CompiledShader) -> uint32;

	private:
		std::vector<std::shared_ptr<const FShaderCode>> CompiledShaders;
	};

	// Provides indexed access to the RHI shaders created for one shader map.
	class FShaderMapResource
	{
	public:
		RENDERCORE_API explicit FShaderMapResource(std::shared_ptr<FShaderMapResourceCode> InCode);
		~FShaderMapResource() = default;

		RENDERCORE_API auto AddShaderCompilerOutput(const FShaderCompilerOutput& Output) -> void;
		RENDERCORE_API auto GetShader(uint32 ShaderIndex, bool bRequired = true) const -> FRHIShader*;
		RENDERCORE_API auto CreateRHIShader(uint32 ShaderIndex, bool bRequired = true) const -> FRHIShader*;

		auto GetCode() const -> const FShaderMapResourceCode& { return *Code; }

	protected:
		auto ReleaseRHIShader(uint32 ShaderIndex) -> FRHIShader*;

		std::shared_ptr<FShaderMapResourceCode> Code;
		mutable std::vector<FShaderRHIRef> Shaders;
		mutable std::mutex Mutex;
	};

	// Maps registered shader types to compiled instances sharing one resource bundle.
	class FShaderMapBase
	{
	public:
		RENDERCORE_API FShaderMapBase();
		virtual ~FShaderMapBase() = default;

		auto GetResource() const -> FShaderMapResource* { return Resource.get(); }
		auto GetCode() const -> FShaderMapResourceCode* { return Code.get(); }
		auto GetMergedPipelineLayout() const -> const FPipelineLayoutDesc& { return MergedPipelineLayout; }
		auto GetCacheKey() const -> FXxHash128 { return CacheKey; }

		RENDERCORE_API auto Initialize(
			std::span<const FShaderType* const> ShaderTypes,
			const FShaderCompilerOutput& Output) -> FShaderOperationResult;
		RENDERCORE_API auto Initialize(
			std::span<const FShaderType* const> ShaderTypes,
			const FShaderCompilerOutput& Output,
			const FShaderCompileOptions& CompileOptions,
			bool bAllowMixedSources = false) -> FShaderOperationResult;
		RENDERCORE_API auto FindShaderIndex(const FShaderType* ShaderType) const -> const uint32*;
		RENDERCORE_API auto GetShader(const FShaderType* ShaderType) const -> FShader*;
		RENDERCORE_API auto GetOrCreateShaderRHI(const FShaderType* ShaderType, bool bRequired = true) -> FRHIShader*;

		RENDERCORE_API auto Reset() -> void;

		std::shared_ptr<FShaderMapResource> Resource;
	protected:
		std::shared_ptr<FShaderMapResourceCode> Code;
		std::unordered_map<const FShaderType*, uint32> ShaderTypeToIndex;
		std::unordered_map<const FShaderType*, std::unique_ptr<FShader>> ShaderInstances;
		FPipelineLayoutDesc MergedPipelineLayout;
		FXxHash128 CacheKey{};
	};

	template<typename ShaderType>
	// Provides typed access to a shader instance while retaining its owning shader map.
	class TShaderRef
	{
	public:
		TShaderRef() = default;

		TShaderRef(ShaderType* InShader, FShaderMapBase* InShaderMap)
			: ShaderContent(InShader)
			, ShaderMap(InShaderMap)
		{
		}

		auto GetResource() const -> FShaderMapResource*
		{
			check(ShaderMap);
			return ShaderMap->GetResource();
		}

		auto GetShader() const -> ShaderType* { return ShaderContent; }
		auto GetShaderMap() const -> FShaderMapBase* { return ShaderMap; }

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
		FShaderMapBase* ShaderMap = nullptr;
	};

	namespace RDGPrivate
	{
		RENDERCORE_API auto ClearUnusedGraphResourcesImpl(void* Parameters,
			const FRDGParameterLayout& Layout, std::span<const FShader* const> Shaders) -> void;
	}

	// Call before registration for fields used only as shader bindings. Supply every shader
	// the pass may submit. Unannotated fields are preserved.
	template<CRDGParameters ParameterStruct>
	auto ClearUnusedGraphResources(TRDGParametersRef<ParameterStruct>& Parameters,
		std::span<const FShader* const> Shaders) -> void
	{
		if (const auto* Layout = GetRDGParameterLayout<ParameterStruct>(); Layout)
			RDGPrivate::ClearUnusedGraphResourcesImpl(std::addressof(Parameters.Get()), *Layout, Shaders);
	}

	template<CRDGParameters ParameterStruct>
	auto ClearUnusedGraphResources(TRDGParametersRef<ParameterStruct>& Parameters,
		std::initializer_list<const FShader*> Shaders) -> void
	{
		ClearUnusedGraphResources(Parameters,
			std::span<const FShader* const>(Shaders.begin(), Shaders.size()));
	}

	template<CRDGParameters ParameterStruct, typename ShaderType>
	auto ClearUnusedGraphResources(TRDGParametersRef<ParameterStruct>& Parameters,
		const TShaderRef<ShaderType>& Shader) -> void
	{
		ClearUnusedGraphResources(Parameters, {Shader.GetShader()});
	}

	template<typename ShaderType>
		requires (!CRDGParameters<typename ShaderType::FParameters>)
	auto SetShaderParameters(FRHICommandListBase& RHICmdList, const TShaderRef<ShaderType>& Shader, const typename ShaderType::FParameters& Parameters) -> void
	{
		const ShaderType* ShaderContent = Shader.GetShader();
		check(ShaderContent);
		static_assert(std::is_standard_layout_v<typename ShaderType::FParameters>, "Shader parameter structs must use standard layout");

		const FShaderParametersMetadata* ParametersMetadata = ShaderContent->GetType() ? ShaderContent->GetType()->GetParametersMetadata() : nullptr;
		checkf(ParametersMetadata, "Shader '{}' must provide parameter metadata", ShaderContent->GetType() ? ShaderContent->GetType()->GetName() : "<unknown>");
		checkf(
			ParametersMetadata->StructSize == sizeof(typename ShaderType::FParameters),
			"Shader '{}' parameter struct size mismatch",
			ShaderContent->GetType() ? ShaderContent->GetType()->GetName() : "<unknown>"
		);
		if constexpr (requires { typename ShaderType::FParameters::FSelectedPassBindings; })
			SetPassShaderParametersImpl(RHICmdList, Shader.GetRHIShader(), ShaderContent->GetType()->GetName(), ShaderContent->GetType()->GetFrequency(),
				ShaderContent->GetParameterBindings(), std::as_bytes(std::span(&Parameters, 1)));
		else SetShaderParametersImpl(RHICmdList, Shader.GetRHIShader(), *ParametersMetadata, ShaderContent->GetParameterBindings(), &Parameters);
	}

	template<typename ShaderType>
		requires CRDGParameters<typename ShaderType::FParameters>
	auto SetShaderParameters(FRHICommandListBase& Commands, const TShaderRef<ShaderType>& Shader,
		const typename ShaderType::FParameters& Parameters) -> void
	{
		const auto* Content = Shader.GetShader();
		require(Content && Content->GetType());
		const auto& Type = *Content->GetType();
		SetRDGShaderParametersImpl(Commands, Shader.GetRHIShader(), Type.GetName(), Type.GetFrequency(),
			Content->GetBindings(), ShaderType::FParameters::GetRDGParametersMetadata(), Type.GetParametersMetadata(), &Parameters);
	}
	RENDERCORE_API auto BuildShaderMapCompileOptions(std::span<const FShaderType* const> ShaderTypes,
		const FShaderCompileOptions* Input, FShaderCompileOptions& Output, bool AllowMixedSources = false) -> FShaderOperationResult;
	RENDERCORE_API auto NormalizeShaderMacros(const FShaderCompileOptions& Options,
		std::vector<FShaderMacroDefinition>& OutMacros) -> FShaderOperationResult;
}
