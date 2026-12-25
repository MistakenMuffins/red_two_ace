// This build's version: see update.h.
#include "update.h"

#ifndef R2_VERSION
#define R2_VERSION "0.0"
#endif

namespace rt::update {

const char* version() { return R2_VERSION; }

}  // namespace rt::update
