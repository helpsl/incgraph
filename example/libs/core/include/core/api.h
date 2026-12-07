#ifndef CORE_API_H
#define CORE_API_H
#include "config.h"     // which one? util's or net's?
#include "detail.h"     // sits next to this file AND in util/include
#include <common.h>
#include <time.h>       // compat shadows the system header in some targets
#ifdef CORE_EXTRA
#include <core/extra.h>
#endif
#include <vector>
#endif
