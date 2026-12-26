// Deliberately isolated from all runtime products.
extern "C" [[gnu::visibility("default"), gnu::noinline]] void FaultInTestLibrary(volatile char* Page)
{
	*Page = 1;
}
