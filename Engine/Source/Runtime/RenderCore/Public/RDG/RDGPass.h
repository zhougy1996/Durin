#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGParameters.h"
#include "RHICommandList.h"
#include "RHIDrawCounter.h"

#include <memory_resource>

namespace Durin
{
	struct FGraphUniformBuffer;

	// Dynamic inputs are borrowed only until AddPass copies them into graph storage.
	class FRDGEventName final
	{
	public:
		template<typename T>
		requires std::convertible_to<const T&, std::string_view>
		constexpr FRDGEventName(const T& Value) : Text(Value) {}

		static consteval auto Static(std::string_view Value) -> FRDGEventName
		{
			FRDGEventName Name(Value);
			Name.bStatic = true;
			return Name;
		}

		auto GetName() const -> std::string_view { return Text; }
		auto IsStatic() const -> bool { return bStatic; }

	private:
		std::string_view Text;
		bool bStatic = false;
	};
}

#define RDG_EVENT_NAME(Name) ::Durin::FRDGEventName::Static(Name)

namespace Durin::RDGPrivate
{
	struct FLoweredParameter;
	using FRDGArrayAllocator = std::pmr::polymorphic_allocator<>;

	template<typename T>
	using TRDGArray = std::pmr::vector<T>;

	// Compilation links compatible readers directly to the first reader.
	// The declared access stays intact for validation and explicit capture.
	struct FSharedReadInterval
	{
		ERHIAccess Access = ERHIAccess::None;
		std::array<uint32, 2> First;
		std::array<uint32, 2> Last;
		bool bRejected = false;
	};

	// Keep each single-queue run intact until the exit of the interval is known.
	struct FMergeState
	{
		FMergeState* Local = nullptr;
		FSharedReadInterval* Interval = nullptr;
		ERHIAccess Access = ERHIAccess::None;
		uint32 First = 0;
		uint32 Last = 0;
		bool bAsync = false;
		bool bFollowsShared = false;
	};
}

namespace Durin
{
	class FRDGPass
	{
	public:
		enum class EMode : uint8 { Immediate, Owned, Sentinel };
		struct FInitializer
		{
			std::string_view Name;
			ERDGPassType Type;
			RDGPrivate::FRDGArrayAllocator Allocator;
			std::optional<FRDGParameterStruct> Parameters;
			std::byte* Storage = nullptr;
		};

		// One resolved access per tracked subresource. A uniform texture range
		// shares a single state until distinct ranges require separate subresource states.
		struct FSubresourceState
		{
			const FRDGParameterLayoutElement* Element = nullptr;
			uint32 ResourceIndex = 0;
			ERHIAccess Access = ERHIAccess::None;
			ERHIAccess ResultAccess = ERHIAccess::None;
			ERDGResourceKind Kind = ERDGResourceKind::Texture;
			ERDGUse Use = ERDGUse::Read;
			bool bDiscard = false;
			bool bStore = true;
			bool bPassManagedTransition = false;

			void Merge(const RDGPrivate::FLoweredParameter& Declaration);
			void Merge(const FSubresourceState& Other);
		};

		struct FPassTextureSubresource
		{
			FSubresourceState State;
			uint32 SubresourceIndex;
			bool bFirstInRange;
		};

		struct FTextureState
		{
			FTextureState(FRDGTextureRef Handle, RDGPrivate::FRDGArrayAllocator Allocator)
				: Texture(Handle), PassSubresources(Allocator) {}

			void AddAccess(const RDGPrivate::FLoweredParameter& Use);

			FRDGTextureRef Texture;
			FSubresourceState State;
			FRHITextureSubresourceRange Range{};
			RDGPrivate::TRDGArray<FPassTextureSubresource> PassSubresources;
			uint32* PassSlotBySubresource = nullptr;
			mutable RDGPrivate::FMergeState MergeState;
			mutable RDGPrivate::FMergeState* SubresourceMerges = nullptr;
			uint32 ReferenceCount = 0;
			bool bDirectAccess = false;
		};

		struct FBufferState
		{
			FRDGBufferRef Buffer;
			FSubresourceState State;
			mutable RDGPrivate::FMergeState MergeState;
			uint32 ReferenceCount = 0;
			bool bDirectAccess = false;
		};

		RENDERCORE_API virtual ~FRDGPass();
		FRDGPass(const FRDGPass&) = delete;
		auto operator=(const FRDGPass&) -> FRDGPass& = delete;

		auto RecordsOwnedList() const -> bool { return Mode == EMode::Owned; }
		auto IsSentinel() const -> bool { return Mode == EMode::Sentinel; }

		auto GetParameters() const -> const FRDGParameterStruct&
		{
			check(Parameters);
			return *Parameters;
		}

		template<typename F>
		void EnumerateResources(F&& Visit) const
		{
			for (const auto& State : TextureStates)
				Visit(State.Texture->Index, ERDGResourceKind::Texture, State.ReferenceCount);
			for (const auto& State : BufferStates)
				Visit(State.Buffer->Index, ERDGResourceKind::Buffer, State.ReferenceCount);
		}

		const std::string_view Name;
		const ERDGPassType Type;
		const EMode Mode;
		bool bAsyncComputeEligible = false;
		std::optional<FRDGRasterPassOptions> Raster;
		bool bRenderPassOnlyWrites = true;
		// Indices into the immutable parameter layout, in native color-slot order followed by the optional depth slot.
		std::array<uint32, MaxSimultaneousRenderTargets + 1> RasterAttachmentIndices{};
		uint32 RasterAttachmentCount = 0;
		uint32 AccessCount = 0;

		RDGPrivate::TRDGArray<FTextureState> TextureStates;
		RDGPrivate::TRDGArray<FBufferState> BufferStates;
		RDGPrivate::TRDGArray<const FRDGTextureView*> TextureViews;
		RDGPrivate::TRDGArray<const FRDGBufferView*> BufferViews;
		RDGPrivate::TRDGArray<FGraphUniformBuffer*> UniformBuffers;
		std::array<FGraphUniformBuffer*, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> StaticUniformBuffers{};

		struct FProducer
		{
			uint32 PassIndex;
			uint32 ResourceIndex = UINT32_MAX;
			auto IsExplicit() const -> bool { return ResourceIndex == UINT32_MAX; }
		};
		RDGPrivate::TRDGArray<FProducer> Producers;
		// Declaration indices of live passes on the other logical queue, in graph order.
		uint32 CrossPipelineProducer = UINT32_MAX;
		RDGPrivate::TRDGArray<uint32> CrossPipelineConsumers;
		// Nonzero only for owned upload helpers; declarations stay independently addressable.
		const FRDGBufferParameter* BufferUpload = nullptr;
		bool bRoot = false;
		bool bDispatchAfter = false;

	protected:
		FRHIDrawCounter* DrawCounter = nullptr;
		RENDERCORE_API FRDGPass(const FInitializer& Init, EMode InMode);

	private:
		friend class FRDGBuilder;
		auto AddAccess(uint32 PassIndex, const RDGPrivate::FLoweredParameter& Use, RDGPrivate::FGraphResource& Resource) -> uint32;
		const std::optional<FRDGParameterStruct> Parameters;
		virtual void Execute(FRHICommandList& Commands) const = 0;
	};

	template<typename ParameterStruct, typename ExecuteLambdaType, FRDGPass::EMode TaskMode>
	class TRDGLambdaPass final : public FRDGPass
	{
	public:
		template<typename F>
		TRDGLambdaPass(const FInitializer& Init, F&& Callback)
			: FRDGPass(Init, TaskMode), ExecuteLambda(std::forward<F>(Callback)) {}

	private:
		void Execute(FRHICommandList& Commands) const override
		{
			using FList = std::conditional_t<TaskMode == EMode::Owned, FRHICommandList, FRHICommandListImmediate>;
			auto& List = static_cast<FList&>(Commands);
			const FRHIDrawCounter::FScope CountDraws(DrawCounter, Commands);
			const auto& Values = *static_cast<const ParameterStruct*>(GetParameters().GetContents());
			if constexpr (std::invocable<ExecuteLambdaType&, FList&, const ParameterStruct&>)
				std::invoke(ExecuteLambda, List, Values);
			else
				std::invoke(ExecuteLambda, List);
		}

		mutable ExecuteLambdaType ExecuteLambda;
	};
}
