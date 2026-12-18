#include <pspkernel.h>
#include <pspsysmem.h>

PSP_MODULE_INFO("native_vector", PSP_MODULE_USER, 1, 0);
PSP_MAIN_THREAD_ATTR(THREAD_ATTR_USER | THREAD_ATTR_VFPU);

extern int recomp_test(void);
int main(void) {
  sceKernelPrintf("PSPRISM_VECTOR_RESULT=%d\n", recomp_test());
  sceKernelExitGame();
  return 0;
}
