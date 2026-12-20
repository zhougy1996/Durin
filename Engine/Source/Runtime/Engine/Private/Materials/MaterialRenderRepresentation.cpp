#include "Materials/MaterialRenderTypes.h"
#include "RHITextureReference.h"
#include "RenderResource.h"
#include "Texture/Texture.h"
#include "Threading/RunnableThread.h"
#include "Materials/MaterialParameterValues.h"
#include "Materials/MaterialShaderMap.h"
#include "MaterialParameterValidation.h"

namespace Durin
{
	struct FMaterialRenderRepresentation::FStorage
	{
		std::shared_ptr<const FMaterialRenderLayout> Layout;
		FByteBuffer UniformPayload;
		std::vector<FMaterialRenderTexture> Resources;
		uint64 RecordId = 0;
		auto Write(uint32 FieldIndex, const FMaterialParameterValue& Value) -> bool;
	};

	auto FMaterialRenderRepresentation::FStorage::Write(uint32 FieldIndex, const FMaterialParameterValue& Value) -> bool
	{
		if (FieldIndex >= Layout->Fields.size()) return false;
		const auto& Field = Layout->Fields[FieldIndex];
		if (Value.GetType() == EMaterialParameterType::Texture)
		{
			const auto& Texture = Value.GetTexture();
			if (!IsValidMaterialSampling(Texture.SamplerSource, Texture.TextureFallback)
				|| Texture.Dimension > EMaterialTextureDimension::TextureCube
				|| (Texture.Dimension == EMaterialTextureDimension::TextureCube && Texture.TextureFallback == EMaterialTextureFallback::FlatRGNormal)
				|| Field.Storage != EMaterialRenderFieldStorage::Resource
				|| Field.Type != (Texture.Dimension == EMaterialTextureDimension::TextureCube ? EMaterialRenderValueType::TextureCube : EMaterialRenderValueType::Texture2D)
				|| Field.CompactIndex >= Resources.size()) return false;
			auto& Binding = Resources[Field.CompactIndex];
			Binding = {Texture.TextureReference, {}, Texture.Dimension, Texture.TextureFallback};
			if (const auto* Asset = Texture.Texture.Get())
			{
				CheckRenderingThread();
				if (const auto* Resource = Asset->GetResource())
				{
					Binding.Reference = Asset->GetTextureReferenceRHI();
					if (Texture.SamplerSource == ESamplerSourceMode::FromTextureAsset)
						Binding.Sampler = Resource->GetSamplerStateRHI();
				}
			}
			// An external reference has no asset sampler. Its implicit source is shared wrap.
			if (Binding.Reference && !Binding.Sampler)
				Binding.Sampler = FTextureResource::GetOrCreateSamplerState(Texture.SamplerSource == ESamplerSourceMode::SharedClamp
					? FRHISamplerDesc::LinearClamp() : FRHISamplerDesc::LinearRepeat());
			return true;
		}
		std::array<float, 4> Packed;
		const auto Bytes = Private::PackMaterialUniform(Field, Value, Packed) * sizeof(float);
		if (!Bytes || Field.Offset > UniformPayload.size() || Bytes > UniformPayload.size() - Field.Offset) return false;
		std::memcpy(UniformPayload.data() + Field.Offset, Packed.data(), Bytes);
		return true;
	}

	FMaterialRenderRepresentation::FMaterialRenderRepresentation()
	{
		// Record zero denotes an unevaluated cache or failed validation, never a publication.
		static const auto Empty = std::make_shared<const FStorage>(FStorage{
			std::make_shared<const FMaterialRenderLayout>(MakeErrorMaterialRenderLayout()),
			FByteBuffer(MaterialUniformHeaderBytes, std::byte{0})});
		Storage = Empty;
	}

	auto FUniformExpressionSet::Evaluate(std::shared_ptr<const FUniformExpressionSet> Expressions,
		const FMaterialInstanceParameterSet& Parameters, FMaterialRenderRepresentation& Out) -> bool
	{
		if (!Expressions)
		{
			Out = {};
			return false;
		}
		const auto& Layout = Expressions->Layout;
		auto Data = std::make_shared<FMaterialRenderRepresentation::FStorage>();
		Data->Layout = std::shared_ptr<const FMaterialRenderLayout>(std::move(Expressions), &Layout);
		Data->UniformPayload.resize(Layout.UniformPayloadSize);
		Data->Resources.resize(Layout.ResourceFieldCount);
		// Sparse parameter sets still need the correct fallback for unbound cube slots.
		if (Parameters.GetParameterCount() < Layout.Fields.size())
			for (const auto& Field : Layout.Fields)
				if (Field.Type == EMaterialRenderValueType::TextureCube && Field.CompactIndex < Data->Resources.size())
					Data->Resources[Field.CompactIndex].Dimension = EMaterialTextureDimension::TextureCube;
		for (const auto& Field : Parameters.GetFields())
		{
			if (!Data->Write(Field.FieldIndex, Field.Value))
			{
				Out = {};
				return false;
			}
		}
		static std::atomic<uint64> NextRecordId{1};
		Data->RecordId = NextRecordId.fetch_add(1, std::memory_order_relaxed);
		check(Data->RecordId != 0);
		Out.Storage = std::move(Data);
		return true;
	}

	auto FMaterialRenderRepresentation::GetLayout() const
		-> const FMaterialRenderLayout&
	{
		return *Storage->Layout;
	}

	auto FMaterialRenderRepresentation::GetUniformPayload() const
		-> FByteView
	{
		return Storage->UniformPayload;
	}

	auto FMaterialRenderRepresentation::GetResources() const
		-> std::span<const FMaterialRenderTexture>
	{
		return Storage->Resources;
	}

	auto FMaterialRenderRepresentation::GetRecordId() const -> uint64
	{ return Storage->RecordId; }
}
