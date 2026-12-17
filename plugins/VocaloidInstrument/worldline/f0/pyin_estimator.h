#pragma once
// LMMS patch: libpyin is not vendored; fall back to the DIO estimator
// (same F0Estimator interface) when no .frq pitch data is available.
#include "worldline/f0/dio_estimator.h"

namespace worldline {
using PyinEstimator = DioEstimator;
}  // namespace worldline
