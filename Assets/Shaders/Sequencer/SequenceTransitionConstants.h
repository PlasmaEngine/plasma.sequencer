#pragma once

#include <Shaders/Common/GlobalConstants.h>

// Modes: 0 dissolve, 1 wipe, 2 push. Directions: 0 left, 1 right, 2 up, 3 down (plSequenceTransitionDirection).
CONSTANT_BUFFER(plSequenceTransitionConstants, 4)
{
  FLOAT1(Progress);
  FLOAT1(Softness);
  UINT1(Mode);
  UINT1(Direction);
};
