#pragma once

#include "CoreMinimal.h"

#include "RDG/RDGParameters.h"
#include "RHICommandList.h"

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
	struct FGraphResource;
	using FRDGArrayAllocator = std::pmr::polymorphic_allocator<>;

	template<typename T>
	using TRDGArray = std::pmr::vector<T>;

	struct FPassDeclaredResources
	{
		// Compilation links compatible readers directly to the first reader.
		// The declared access stays intact for validation and explicit capture.
		struct FMergeState
		{
			FMergeState* Shared = nullptr;
			ERHIAccess Access = ERHIAccess::None;
			bool bAsync = false;
		};

		// One resolved access per tracked subresource. A uniform texture range
		// shares a single state until distinct ranges require independent cells.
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

			void Merge(const FLoweredParameter& Declaration);
			void Merge(const FSubresourceState& Other);
		};

		struct FTextureCell
		{
			FSubresourceState State;
			uint32 Index;
			bool bFirst;
		};

		struct FTextureState
		{
			FTextureState(FRDGTextureRef Handle, FRDGArrayAllocator Allocator)
				: Texture(Handle), Cells(Allocator) {}

			void AddAccess(const FLoweredParameter& Use, uint32& Allocations);

			FRDGTextureRef Texture;
			FSubresourceState State;
			FRHITextureSubresourceRange Range{};
			TRDGArray<FTextureCell> Cells;
			uint32* CellSlots = nullptr;
			mutable FMergeState MergeState;
			mutable FMergeState* SubresourceMerges = nullptr;
			uint32 ReferenceCount = 0;
			bool bDirectAccess = false;
		};

		struct FBufferState
		{
			FRDGBufferRef Buffer;
			FSubresourceState State;
			mutable FMergeState MergeState;
			uint32 ReferenceCount = 0;
			bool bDirectAccess = false;
		};

		explicit FPassDeclaredResources(FRDGArrayAllocator Allocator);

		uint32 AccessCount = 0;

		TRDGArray<FTextureState> TextureStates;
		TRDGArray<FBufferState> BufferStates;
		TRDGArray<FSubresourceState> Tokens;
		TRDGArray<const FRDGTextureView*> TextureViews;
		TRDGArray<const FRDGBufferView*> BufferViews;
		TRDGArray<FGraphUniformBuffer*> UniformBuffers;
		std::array<FGraphUniformBuffer*, static_cast<size_t>(ERHIUniformBufferStaticSlot::Count)> StaticUniformBuffers{};

		template<typename F>
		void EnumerateResources(F&& Visit) const
		{
			for (const auto& State : TextureStates)
				Visit(State.Texture->Index, ERDGResourceKind::Texture, State.ReferenceCount);
			for (const auto& State : BufferStates)
				Visit(State.Buffer->Index, ERDGResourceKind::Buffer, State.ReferenceCount);
			for (const auto& Token : Tokens)
				Visit(Token.ResourceIndex, ERDGResourceKind::Token, 0u);
		}

		auto AddAccess(uint32 PassIndex, const FLoweredParameter& Use, FGraphResource& Resource, uint32& Allocations) -> uint32;
	};

}

namespace Durin
{
	class FRDGPass
	{
	public:
		enum class EMode : uint8 { Immediate, Owned, ParallelRaster, Sentinel };
		struct FInitializer
		{
			std::string_view Name;
			ERDGPassType Type;
			RDGPrivate::FRDGArrayAllocator Allocator;
			const FRDGParameterStruct* Parameters;
			std::byte* Storage = nullptr;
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

		const std::string_view Name;
		const ERDGPassType Type;
		const EMode Mode;
#if DO_CHECK
		size_t ParameterHash = 0;
#endif
		bool bAsyncComputeEligible = false;
		std::optional<FRDGRasterPassOptions> Raster;
		bool bRenderPassOnlyWrites = true;
		// Indices into the immutable parameter layout, in native color-slot order followed by the optional depth slot.
		std::array<uint32, MaxSimultaneousRenderTargets + 1> RasterAttachmentIndices{};
		uint32 RasterAttachmentCount = 0;
		RDGPrivate::FPassDeclaredResources DeclaredResources;
		RDGPrivate::TRDGArray<uint32> Prerequisites;
		// Nonzero only for owned upload helpers; declarations stay independently addressable.
		uint64 BufferUploadBytes = 0;
		bool bRoot = false;
		bool bDispatchAfter = false;
		std::string RootReason;

	protected:
		RENDERCORE_API FRDGPass(const FInitializer& Init, EMode InMode);

	private:
		friend class FRDGBuilder;
		const FRDGParameterStruct* const Parameters;
		virtual void Execute(FRHICommandList& Commands,
			std::shared_ptr<const FRHIParallelRenderPassInfo> Info = {}) const = 0;
	};

	template<typename ParameterStruct, typename ExecuteLambdaType, FRDGPass::EMode TaskMode>
	class TRDGLambdaPass final : public FRDGPass
	{
	public:
		template<typename F>
		TRDGLambdaPass(const FInitializer& Init, F&& Callback)
			: FRDGPass(Init, TaskMode), ExecuteLambda(std::forward<F>(Callback)) {}

	private:
		void Execute(FRHICommandList& Commands,
			std::shared_ptr<const FRHIParallelRenderPassInfo> Info) const override
		{
			using FList = std::conditional_t<TaskMode == EMode::Owned, FRHICommandList, FRHICommandListImmediate>;
			auto& List = static_cast<FList&>(Commands);
			const auto& Values = *static_cast<const ParameterStruct*>(GetParameters().GetContents());
			if constexpr (TaskMode == EMode::ParallelRaster)
				std::invoke(ExecuteLambda, List, Values, std::move(Info));
			else if constexpr (std::invocable<ExecuteLambdaType&, FList&, const ParameterStruct&>)
				std::invoke(ExecuteLambda, List, Values);
			else
				std::invoke(ExecuteLambda, List);
		}

		mutable ExecuteLambdaType ExecuteLambda;
	};
}
