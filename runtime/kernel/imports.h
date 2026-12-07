#pragma once
#include <cstdint>

namespace Imports
{
    // Point every variable-import record at a zeroed placeholder block (logged).
    void InstallVariableImports();

    // Name and caller lr of the last import called on this thread (nullptr if none).
    const char* LastImport(uint32_t* lr);

    // Number of distinct imports called at least once.
    uint32_t UniqueImportsHit();
}
