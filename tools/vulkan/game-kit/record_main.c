/* Trusted Mac recorder. Game data is irrelevant: commands never depend on it. */
#include "vg_vulkan.h"
int main(void) { return vg_open() || vg_capture(); }
