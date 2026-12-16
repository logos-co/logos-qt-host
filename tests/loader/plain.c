/* An ordinary library built by the toolchain, unsigned, as a third-party backend would be: the
 * comparison for every case of W1 (plan §2.2). */
#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

EXPORT int plain_answer(void) { return 42; }
