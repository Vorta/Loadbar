// The authoritative target check of the Linux build. A configure check cannot see every flag of
// every configuration, so loadbar_model compiles this file with its real flags. It includes no
// header, so the message appears even where 32-bit headers are missing. It lives outside src/
// and tests/ because the Windows clang-tidy target scans those folders with Windows flags.
#if !defined(__linux__)
#error "The Loadbar Linux build requires a Linux target"
#endif
#if !defined(__x86_64__)
#error "The Loadbar Linux build requires x86-64 code; remove flags such as -m32"
#endif
static_assert(sizeof(void *) == 8, "The Loadbar Linux build requires 64-bit pointers (no -mx32)");
