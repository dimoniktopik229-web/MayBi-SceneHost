#pragma once

#include "vvk/macros.hpp"

// vvk's own VVK_CHECK_ACT ends the program in the assertion before it gets to its action. A refused
// image or buffer is often one layer's trouble, or a moment of full video memory: log it and let the
// caller take the action. VVK_CHECK, which has no action to fall back on, stays as it was.
#undef VVK_CHECK
#define VVK_CHECK(f)                                                          \
    {                                                                         \
        VkResult _res = (f);                                                  \
        if (_res != VK_SUCCESS && _res != VK_SUBOPTIMAL_KHR) {                \
            rstd_error("VkResult is \"{}\"", vvk::ToString(_res));            \
            rstd_assert(_res == VK_SUCCESS);                                  \
        }                                                                     \
    }
#undef VVK_CHECK_ACT
#define VVK_CHECK_ACT(act, f)                                                 \
    {                                                                         \
        VkResult _res = (f);                                                  \
        if (_res != VK_SUCCESS && _res != VK_SUBOPTIMAL_KHR) {                \
            rstd_error("VkResult is \"{}\" in {}", vvk::ToString(_res), #f);  \
            act;                                                              \
        }                                                                     \
    }
