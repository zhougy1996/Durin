#pragma once

#include "CoreMinimal.h"
#include "RHIResources.h"

#include "RenderCoreAPI.h"

#include "RHI.h"
#include "RenderResource.h"
#include "Misc/EnumClassFlags.h"
#include "Shader/Shader.h"
#include "Shader/ShaderParameterSchema.h"

namespace Durin
{
	class FRHICommandListImmediate;

	enum class EVertexInputStreamType : uint8
	{
		Default,
		PositionOnly,
		PositionAndNormalOnly,
		Count,
	};

	enum class EVertexFactoryFlags : uint32
	{
		None = 0,
		SupportsPositionOnly = 1u << 5,
		SupportsPSOPrecaching = 1u << 13,
		SupportsManualVertexFetch = 1u << 14,
	};
	ENUM_CLASS_FLAGS(EVertexFactoryFlags);

	using FGetPSOPrecacheVertexFetchElements = void (*)(EVertexInputStreamType, FVertexDeclarationElementList&);

	class FVertexFactoryBinding;
	template<EShaderFrequency Frequency, class FactoryClass>
	struct TVertexFactoryParameterTraits;

#define DURIN_IMPLEMENT_VERTEX_FACTORY_PARAMETER_TYPE(FactoryClass, Frequency, ParametersClass) \
	template<> struct TVertexFactoryParameterTraits<Frequency, FactoryClass> { using ParameterClass = ParametersClass; }

	// Immutable geometry source and policy shared by generated material requests.
	struct FVertexFactoryShaderDescription
	{
#if DURIN_WITH_EDITOR
		std::vector<std::string_view> ShaderModules;
		std::string_view MaterialEntryInclude;
#endif
		FShouldCompilePermutationFunction ShouldCompile = nullptr;
#if DURIN_WITH_EDITOR
		FModifyCompilationEnvironmentFunction ModifyEnvironment = nullptr;
#endif
		using FBindElement = bool (*)(const FShaderParameterBindings&,
			const FVertexFactoryBinding&, std::vector<FRHIShaderParameterResource>&);
		struct FParameterLayout
		{
			RENDERCORE_API FParameterLayout(const FShaderParametersMetadata& Metadata, FBindElement InBind);
			FBindElement Bind;
			std::expected<FRegisteredShaderParameters, std::string> Parameters;
		};
		std::array<const FParameterLayout*, size_t(EShaderFrequency::Count)> ParameterLayouts{};

		template<class FactoryClass, EShaderFrequency Frequency>
		auto RegisterParameters() && -> FVertexFactoryShaderDescription
		{
			using Owner = typename TVertexFactoryParameterTraits<Frequency, FactoryClass>::ParameterClass;
			static const FParameterLayout Layout(*Owner::GetParametersMetadata(), [](const FShaderParameterBindings& Parameters,
				const FVertexFactoryBinding& Binding,
				std::vector<FRHIShaderParameterResource>& Out) {
				typename Owner::FParameters Values{};
				if (!Owner::GetElementShaderBindings(Binding, Values)) return false;
				auto Resources = ResolveShaderParameterResources(*Owner::GetParametersMetadata(), Parameters, &Values);
				if (std::ranges::any_of(Resources, [](const auto& Resource) { return !Resource.Resource; })) return false;
				if (Out.empty()) Out = std::move(Resources);
				else Out.insert(Out.end(), Resources.begin(), Resources.end());
				return true;
			});
			ParameterLayouts[size_t(Frequency)] = &Layout;
			return std::move(*this);
		}
	};

	class FVertexFactoryType
	{
	public:
		RENDERCORE_API explicit FVertexFactoryType(std::string_view InName);
		RENDERCORE_API FVertexFactoryType(std::string_view InName, EVertexFactoryFlags InFlags,
			FGetPSOPrecacheVertexFetchElements InGetPSOPrecacheVertexFetchElements = nullptr,
			FVertexFactoryShaderDescription InShaderDescription = {});
		FVertexFactoryType(const FVertexFactoryType&) = delete;
		auto operator=(const FVertexFactoryType&) -> FVertexFactoryType& = delete;
		auto GetShaderParameterElementShaderBindings(EShaderFrequency Frequency, const FShaderParameterBindings& Parameters,
			const FVertexFactoryBinding& Binding, std::vector<FRHIShaderParameterResource>& Out) const -> bool
		{
			const auto* Layout = ShaderDescription.ParameterLayouts[size_t(Frequency)];
			return !Layout || Layout->Bind(Parameters, Binding, Out);
		}
		auto GetShaderParameterLayout(EShaderFrequency Frequency) const
			-> std::expected<const FRegisteredShaderParameters*, std::string>
		{
			const auto* Layout = ShaderDescription.ParameterLayouts[size_t(Frequency)];
			if (!Layout) return nullptr;
			if (!Layout->Parameters) return std::unexpected(Layout->Parameters.error());
			return &*Layout->Parameters;
		}
		RENDERCORE_API auto CreateShaderParameters(EShaderFrequency Frequency, const FShaderReflectionData& Reflection) const
			-> FShaderParameterBindings;
		auto GetShaderDescription() const -> const FVertexFactoryShaderDescription& { return ShaderDescription; }
		auto ShouldCompilePermutation(const FShaderPermutationParameters& P) const -> bool
		{ return !ShaderDescription.ShouldCompile || ShaderDescription.ShouldCompile(P); }
#if DURIN_WITH_EDITOR
		auto ModifyCompilationEnvironment(const FShaderPermutationParameters& P, FShaderCompileOptions& Options) const -> void
		{ if (ShaderDescription.ModifyEnvironment) ShaderDescription.ModifyEnvironment(P, Options); }
#endif
		auto GetName() const -> std::string_view { return Name; }
		auto GetFlags() const -> EVertexFactoryFlags { return Flags; }
		auto SupportsPSOPrecaching() const -> bool { return EnumHasAnyFlags(Flags, EVertexFactoryFlags::SupportsPSOPrecaching); }
		auto HasPSOPrecacheVertexFetchElements() const -> bool { return GetPSOPrecacheVertexFetchElementsFunction != nullptr; }
		RENDERCORE_API auto GetPSOPrecacheVertexFetchElements(EVertexInputStreamType StreamType,
			FVertexDeclarationElementList& Elements) const -> void;
		auto GetVertexShader() const -> const FShaderType* { return VertexShader; }

	private:
		friend class FShaderType;
		// Linked by the default vertex shader during static shader type initialization.
		mutable const FShaderType* VertexShader = nullptr;
		FVertexFactoryShaderDescription ShaderDescription;
		std::string Name;
		EVertexFactoryFlags Flags = EVertexFactoryFlags::None;
		FGetPSOPrecacheVertexFetchElements GetPSOPrecacheVertexFetchElementsFunction = nullptr;
	};

	struct FVertexStreamComponent
	{
		const FVertexBuffer* VertexBuffer = nullptr;
		uint32 Offset = 0;
		uint16 Stride = 0;
		EVertexElementType Type = EVertexElementType::None;
		uint8 AttributeIndex = 0;
		uint8 StreamIndex = 0;

		auto IsValid() const -> bool
		{
			return VertexBuffer != nullptr && Stride > 0
				&& Offset <= std::numeric_limits<uint8>::max()
				&& Type != EVertexElementType::None;
		}
	};

	struct FVertexInputStream
	{
		uint8 StreamIndex = 0;
		FBufferRHIRef VertexBuffer;
		uint32 Offset = 0;
		uint16 Stride = 0;
		FRHIVertexElementIdentity::EInputRate InputRate = FRHIVertexElementIdentity::EInputRate::Vertex;
		// Optional logical end for suballocated vertex buffers.
		uint64 BufferBytes = 0;
	};

	// Immutable, naturally aligned factory payload retained by collected frames.
	// Concrete factories own the payload type; collection never interprets bytes.
	class FVertexFactoryBinding
	{
	public:
		virtual ~FVertexFactoryBinding() = default;
		virtual auto GetType() const -> const FVertexFactoryType& = 0;
		virtual auto SupportsCachingMeshDrawCommands() const -> bool { return false; }
	};

	// Shared across sections, shadow geometry and deformation-only revisions.
	struct FVertexFactoryInput
	{
		RENDERCORE_API FVertexFactoryInput(FVertexDeclarationRHIRef InDeclaration,
			std::vector<FVertexInputStream> InStreams, int32 InPrimitiveIdStreamIndex);
		FVertexDeclarationRHIRef Declaration;
		std::vector<FVertexInputStream> Streams;
		int32 PrimitiveIdStreamIndex;
		// Only publish a drawable capacity after the complete input has been checked.
		uint64 NumVertices = 0;
		uint64 NumInstances = UINT64_MAX;
		uint32 MaxFirstInstance = UINT32_MAX;

		auto HasInstanceData() const -> bool { return NumInstances != UINT64_MAX; }
	};

	class FVertexFactoryInputBinding : public FVertexFactoryBinding
	{
	public:
		// Mesh shaders consume a view-local scene ID after the eight local vertex attributes.
		static auto PrimitiveIdElement(uint8 Stream) -> FVertexElement
		{
			return {Stream, 0, EVertexElementType::UInt, 8, sizeof(uint32), FRHIVertexElementIdentity::EInputRate::Instance};
		}
		FVertexFactoryInputBinding(FVertexDeclarationRHIRef Declaration, std::vector<FVertexInputStream> Streams,
			int32 PrimitiveIdStreamIndex = INDEX_NONE)
			: Input(std::make_shared<const FVertexFactoryInput>(std::move(Declaration), std::move(Streams), PrimitiveIdStreamIndex)) {}

		auto GetInput() const -> const FVertexFactoryInput& { return *Input; }

	private:
		const std::shared_ptr<const FVertexFactoryInput> Input;
	};

	// Owns vertex declaration lifetime and draw-facing stream bindings.
	class FVertexFactory : public FRenderResource
	{
	public:
		RENDERCORE_API FVertexFactory();
		RENDERCORE_API ~FVertexFactory() override;

		auto GetPrimitiveIdStreamIndex() const -> int32 { return PrimitiveIdStreamIndex; }
		RENDERCORE_API auto ReleaseRHI() -> void override;
		auto GetFriendlyName() const -> std::string override
		{
			return "FVertexFactory";
		}
		virtual auto GetTypeName() const -> std::string_view
		{
			return "FVertexFactory";
		}
		auto GetDeclaration() const -> const FVertexDeclarationRHIRef&
		{
			return VertexDeclarationRHI;
		}
		auto GetStreams() const -> const std::vector<FVertexInputStream>&
		{
			return Streams;
		}
		auto IsReady() const -> bool
		{
			return VertexDeclarationRHI != nullptr && !Streams.empty()
				&& std::ranges::all_of(
					Streams,
					[](const FVertexInputStream& Stream) {
						return Stream.VertexBuffer != nullptr
							&& Stream.Stride > 0;
					});
		}
		RENDERCORE_API auto BindStreams(
			FRHICommandListImmediate& CommandList) const -> void;

	protected:
		RENDERCORE_API auto InitDeclaration(const FVertexDeclarationElementList& Elements, int32 InPrimitiveIdStreamIndex) -> void;
		auto SetStreams(std::vector<FVertexInputStream> InStreams) -> void
		{
			Streams = std::move(InStreams);
		}

	private:
		int32 PrimitiveIdStreamIndex = INDEX_NONE;
		FVertexDeclarationRHIRef VertexDeclarationRHI;
		std::vector<FVertexInputStream> Streams;
	};
}
