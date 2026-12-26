/* Memory for the script: it makes and drops thousands of small things a frame,
 * and malloc() is slow at that. Freed small blocks are kept for the next of
 * their size. One thread only. */
#pragma once
#include "quickjs.h"
extern const JSMallocFunctions script_heap;
