// SPDX-License-Identifier: MIT
#pragma once

#include <AzCore/Module/Module.h>

namespace Libs2Adapter
{
    //! Minimal O3DE module for the libs2 gem. Registers no components yet;
    //! the spike proves the translation layer compiles and links inside an
    //! O3DE build. Asset handlers/components are the follow-up work.
    class Libs2Module final : public AZ::Module
    {
    public:
        AZ_RTTI(Libs2Module, "{3E5B7A90-6C2D-4F1A-9B3E-7D5C2A8F4B61}", AZ::Module);

        Libs2Module();
        ~Libs2Module() override = default;
    };
} // namespace Libs2Adapter
