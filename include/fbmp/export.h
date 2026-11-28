// Author: Ioannis Brant-Ioannidis

// Symbol export control for the static and the shared library.

#ifndef FBMP_INCLUDE_FBMP_EXPORT_H_
#define FBMP_INCLUDE_FBMP_EXPORT_H_

#if defined(_WIN32)
#if defined(FBMP_BUILDING_LIBRARY)
#define FBMP_API __declspec(dllexport)
#elif defined(FBMP_SHARED)
#define FBMP_API __declspec(dllimport)
#else
#define FBMP_API
#endif
#else
#define FBMP_API __attribute__((visibility("default")))
#endif

#endif  // FBMP_INCLUDE_FBMP_EXPORT_H_
