#pragma once
// The product's names in one place. New code takes names from here instead of
// spelling them again. (The `cucu` namespace and the Cu*/CU_* identifier prefix
// are kept as the short code prefix; they are not the product name.)
namespace cucu::product {

inline constexpr const char* kId = "cubays";                 // owner of the loader's own objects; reserved mod id prefix
inline constexpr const char* kVendor = "Cubays";
inline constexpr const char* kServiceName = "Cubays Mod Loader";
inline constexpr const wchar_t* kVendorW = L"Cubays";
inline constexpr const wchar_t* kServiceNameW = L"Cubays Mod Loader";
inline constexpr const char* kUrl = "https://github.com/Cubays/cubays";
inline constexpr const char* kUiModuleId = "cubays.ui";      // built-in settings UI module (a hidden, hot-reloadable mod)
inline constexpr const wchar_t* kUiModuleDir = L"\\runtime\\ui";   // under dataDir()
inline constexpr const wchar_t* kUiModuleDll = L"ui.dll";

} // namespace cucu::product
