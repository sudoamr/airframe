// Like chrome/app/chrome_exe_main_mac.c, keep the helper in C and let
// Apéritif register the malloc zone and engage the sandbox before Airframe.
#include <stdlib.h>

#include "airside/public/airframe.h"
#include "content/public/app/aperitif_mac.h"

__attribute__((constructor)) static void CheckAperitif(void) {
  AperitifCheckInitialized();
}

__attribute__((visibility("default"))) int main(int argc, char* argv[]) {
  exit(airframe_main(argc, (const char**)argv, NULL, NULL));
}
