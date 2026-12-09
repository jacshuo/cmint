#pragma once

#if defined(_WIN32)
#  if defined(SHARED_MATH_BUILDING)
#    define SHARED_MATH_API __declspec(dllexport)
#  else
#    define SHARED_MATH_API __declspec(dllimport)
#  endif
#else
#  define SHARED_MATH_API __attribute__((visibility("default")))
#endif

namespace vendor_math {
SHARED_MATH_API int add_scaled(int a, int b) noexcept;
}
