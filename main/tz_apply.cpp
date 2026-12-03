// SPDX-License-Identifier: MIT
#include "tz_apply.h"

#include <stdlib.h>
#include <time.h>

namespace om {
namespace tzapply {

void apply(const char* posix) {
  if (posix == nullptr) return;
  setenv("TZ", posix, 1);
  tzset();
}

}  // namespace tzapply
}  // namespace om
