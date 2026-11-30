#include "InnerPointer.h"

std::optional<size_t> FindInnerPointer(std::span<const uintptr_t> fields, const std::function<bool(uintptr_t)>& isReal)
{
    for (size_t i = 0; i < fields.size(); ++i)
    {
        const uintptr_t field = fields[i];
        if (field == 0 || field % 8 != 0)
        {
            continue;
        }
        if (isReal(field))
        {
            return i;
        }
    }
    return std::nullopt;
}
