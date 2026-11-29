#include "DObject/TransactionObjectAnnotation.h"
#include "DObject/Object.h"

namespace Durin
{
	auto ITransactionObjectAnnotation::CreateSnapshot(const DObject& Object) const -> std::shared_ptr<ITransactionObjectAnnotation>
	{
		return Object.FindOrCreateTransactionAnnotation();
	}
}
