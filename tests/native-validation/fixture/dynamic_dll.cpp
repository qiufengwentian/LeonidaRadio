#define NATIVE_VALIDATION_EXPORT extern "C" __declspec(dllexport)

NATIVE_VALIDATION_EXPORT void LeonidaHudTestReset() {}
NATIVE_VALIDATION_EXPORT int LeonidaHudTestStart(const wchar_t*, int) { return 0; }
NATIVE_VALIDATION_EXPORT void LeonidaHudTestStopAndRelease() {}
NATIVE_VALIDATION_EXPORT void LeonidaHudTestRelease() {}
NATIVE_VALIDATION_EXPORT unsigned long long LeonidaHudTestExitCount() { return 0; }
NATIVE_VALIDATION_EXPORT void LeonidaHudTestDropOwner() {}
NATIVE_VALIDATION_EXPORT unsigned long long LeonidaHudTestDrawCount() { return 0; }
NATIVE_VALIDATION_EXPORT unsigned long long LeonidaHudTestCommitCount() { return 0; }
NATIVE_VALIDATION_EXPORT unsigned long long LeonidaHudTestLineLayoutBuilds() { return 0; }
NATIVE_VALIDATION_EXPORT bool LeonidaHudTestUseLargerText() { return false; }
