#pragma once
// Persistent-session coroutine lifecycle: one scheduler across interactive
// inputs, its parked tasks, and the final drain/teardown.
#include "rt/vm.h"
