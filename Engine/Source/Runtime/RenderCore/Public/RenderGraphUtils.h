#pragma once

#include "CoreMinimal.h"
#include "ComputeShaderUtils.h"
#include "PipelineStateCache.h"
#include "RDG/RDG.h"
#include "RDG/RDGShaderParameters.h"
#include "DynamicRHI.h"
#include "RHICapabilities.h"
#include "RHICommandList.h"

namespace Durin::FComputeShaderUtils
{
	// Retain the concrete reference. A derived shader reference can own its shader map.
	template<typename Ref>
	class TReadyKernel
	{
	public:
		static auto TryPrepare(const Ref& Shader, FName Name) -> std::optional<TReadyKernel>
		{
			auto* Native = Shader.GetRHIShader(false);
			if (!Native) return {};
			auto State = PipelineStateCache::TryGetOrCreateComputePipelineState({Native}, Name);
			if (!State || State->GetState() != ERHIPipelineState::Ready) return {};
			return TReadyKernel(Shader, std::move(State));
		}

		auto GetShaderRef() const -> const Ref& { return Shader; }
		void Bind(FRHIComputeCommandList& Commands) const { Commands.SetComputePipelineState(Pipeline); }

	private:
		TReadyKernel(const Ref& InShader, FComputePipelineStateRef State)
			: Shader(InShader), Pipeline(std::move(State)) {}
		Ref Shader;
		FComputePipelineStateRef Pipeline;
	};

	template<typename Ref>
	auto TryPrepare(const Ref& Shader, FName Name)
	{
		return TReadyKernel<Ref>::TryPrepare(Shader, Name);
	}

	namespace Private
	{
		template<typename Ref>
		auto ShaderOf(const Ref& Shader) -> const Ref& { return Shader; }
		template<typename Ref>
		auto ShaderOf(const TReadyKernel<Ref>& Kernel) -> const Ref& { return Kernel.GetShaderRef(); }

		template<typename Kernel>
		using TParameters = typename std::remove_pointer_t<decltype(ShaderOf(std::declval<const Kernel&>()).GetShader())>::FParameters;

		struct FIndirect { uint64 Offset; };

		template<typename Ref>
		void BindPipeline(FRHIComputeCommandList& Commands, const Ref& Shader)
		{
			SetComputePipelineState(Commands, {Shader.GetRHIShader()});
		}

		template<typename Ref>
		void BindPipeline(FRHIComputeCommandList& Commands, const TReadyKernel<Ref>& Kernel)
		{
			Kernel.Bind(Commands);
		}

		inline void ValidateGroupCount(FGroupCount Count)
		{
			const auto* Caps = GDynamicRHI ? GDynamicRHI->RHIGetCapabilities() : nullptr;
			for (size_t Axis = 0; Axis < Count.size(); ++Axis)
				requiref(Caps && Count[Axis] <= Caps->MaxComputeWorkGroupCount[Axis],
					"Dispatch group count exceeds the published device limit.");
		}
	}

	template<typename Kernel, typename Work = FGroupCount>
	auto AddPass(FRDGBuilder& Graph, FRHIEventNameView Name, ERDGPassFlags Flags,
		const Kernel& Program, Private::TParameters<Kernel>* Parameters, Work Groups) -> FRDGPassHandle
	{
		static_assert(Private::TParameters<Kernel>::PassDomain == ERDGAccessDomain::Compute);
		require(EnumHasAnyFlags(Flags, ERDGPassFlags::Compute | ERDGPassFlags::AsyncCompute));
		ClearUnusedGraphResources(Private::ShaderOf(Program), Parameters);
		return Graph.AddPass(Name, Parameters, Flags,
			[Program, Groups = std::move(Groups)](FRHIComputeCommandList& Commands, const Private::TParameters<Kernel>& P) mutable {
				FGroupCount Count{};
				if constexpr (!std::same_as<Work, Private::FIndirect>)
				{
					if constexpr (std::same_as<Work, FGroupCount>) Count = Groups;
					else Count = Groups();
					if (std::ranges::contains(Count, 0u)) return;
					Private::ValidateGroupCount(Count);
				}
				Private::BindPipeline(Commands, Program);
				SetShaderParameters(Commands, Private::ShaderOf(Program), P);
				if constexpr (std::same_as<Work, Private::FIndirect>)
					Commands.DispatchIndirect(P.IndirectArgs->GetRHI(), Groups.Offset);
				else Commands.Dispatch(Count[0], Count[1], Count[2]);
			});
	}

	template<typename Kernel, typename Work = FGroupCount>
	auto AddPass(FRDGBuilder& Graph, FRHIEventNameView Name,
		const Kernel& Program, Private::TParameters<Kernel>* Parameters, Work Groups) -> FRDGPassHandle
	{
		return AddPass(Graph, Name, ERDGPassFlags::Compute, Program, Parameters, std::move(Groups));
	}

	template<typename Kernel>
	auto AddPass(FRDGBuilder& Graph, FRHIEventNameView Name, ERDGPassFlags Flags, const Kernel& Program,
		Private::TParameters<Kernel>* Parameters, FRDGBufferRef IndirectArgs, uint64 Offset) -> FRDGPassHandle
	{
		require(Parameters && IndirectArgs);
		Parameters->IndirectArgs = IndirectArgs;
		return AddPass(Graph, Name, Flags, Program, Parameters, Private::FIndirect{Offset});
	}

	template<typename Kernel>
	auto AddPass(FRDGBuilder& Graph, FRHIEventNameView Name, const Kernel& Program,
		Private::TParameters<Kernel>* Parameters, FRDGBufferRef IndirectArgs, uint64 Offset) -> FRDGPassHandle
	{
		return AddPass(Graph, Name, ERDGPassFlags::Compute, Program, Parameters, IndirectArgs, Offset);
	}
}
