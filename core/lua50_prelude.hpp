#pragma once

// C++ standard library headers: global namespace
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#ifdef _WIN64
typedef size_t lu_mem;
#define MAX_LUMEM ((lu_mem)(~(lu_mem)0))
#else
typedef unsigned long lu_mem;
#define MAX_LUMEM ULONG_MAX
#endif
// C runtime headers: global namespace
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
